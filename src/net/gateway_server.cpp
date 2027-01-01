#include "net/gateway_server.hpp"

#include "pipeline/json_inspector.hpp"
#include "pipeline/protocol_bridge.hpp"
#include "pipeline/tool_prompt_shim.hpp"

#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <limits>
#include <netdb.h>
#include <netinet/in.h>
#include <new>
#include <optional>
#include <poll.h>
#include <random>
#include <sys/socket.h>
#include <type_traits>
#include <unistd.h>

namespace lexweir::net {
namespace {

static_assert(std::is_trivially_copyable_v<RedactedTraceEvent>,
              "RedactedTraceEvent must remain fixed-size and trivially copyable");

// Compile-time enum parity between L1A (src/pipeline) and L1B (src/policy) DTOs.
static_assert(static_cast<std::uint8_t>(pipeline::SecretDetectorKind::kProviderApiKey) ==
              static_cast<std::uint8_t>(policy::VaultDetectorKind::kProviderApiKey));
static_assert(static_cast<std::uint8_t>(pipeline::SecretDetectorKind::kJwtToken) ==
              static_cast<std::uint8_t>(policy::VaultDetectorKind::kJwtToken));
static_assert(static_cast<std::uint8_t>(pipeline::SecretDetectorKind::kPemPrivateKey) ==
              static_cast<std::uint8_t>(policy::VaultDetectorKind::kPemPrivateKey));
static_assert(
    static_cast<std::uint8_t>(pipeline::SecretDetectorKind::kConnectionStringCredential) ==
    static_cast<std::uint8_t>(policy::VaultDetectorKind::kConnectionStringCredential));
static_assert(static_cast<std::uint8_t>(pipeline::SecretDetectorKind::kBearerToken) ==
              static_cast<std::uint8_t>(policy::VaultDetectorKind::kBearerToken));
static_assert(static_cast<std::uint8_t>(pipeline::SecretDetectorKind::kGenericAssignment) ==
              static_cast<std::uint8_t>(policy::VaultDetectorKind::kGenericAssignment));
static_assert(static_cast<std::uint8_t>(pipeline::SecretDetectorKind::kManualRegistration) ==
              static_cast<std::uint8_t>(policy::VaultDetectorKind::kManualRegistration));

static_assert(static_cast<std::uint8_t>(pipeline::CharsetClass::kHex) ==
              static_cast<std::uint8_t>(policy::VaultCharsetClass::kHex));
static_assert(static_cast<std::uint8_t>(pipeline::CharsetClass::kBase64) ==
              static_cast<std::uint8_t>(policy::VaultCharsetClass::kBase64));
static_assert(static_cast<std::uint8_t>(pipeline::CharsetClass::kMixed) ==
              static_cast<std::uint8_t>(policy::VaultCharsetClass::kMixed));

static_assert(static_cast<std::uint8_t>(pipeline::SlimmingFallbackReason::kNone) ==
              static_cast<std::uint8_t>(policy::SlimmingFallbackCode::kNone));
static_assert(static_cast<std::uint8_t>(pipeline::SlimmingFallbackReason::kParseError) ==
              static_cast<std::uint8_t>(policy::SlimmingFallbackCode::kParseError));
static_assert(static_cast<std::uint8_t>(pipeline::SlimmingFallbackReason::kTimeout) ==
              static_cast<std::uint8_t>(policy::SlimmingFallbackCode::kTimeout));
static_assert(
    static_cast<std::uint8_t>(pipeline::SlimmingFallbackReason::kBudgetExceeded) ==
    static_cast<std::uint8_t>(policy::SlimmingFallbackCode::kBudgetExceeded));
static_assert(
    static_cast<std::uint8_t>(pipeline::SlimmingFallbackReason::kOutputNotSmaller) ==
    static_cast<std::uint8_t>(policy::SlimmingFallbackCode::kOutputNotSmaller));
static_assert(static_cast<std::uint8_t>(pipeline::SlimmingFallbackReason::kDisabled) ==
              static_cast<std::uint8_t>(policy::SlimmingFallbackCode::kDisabled));

inline constexpr std::uint8_t kRedactionFlagSecretVault = 1u << 0;
inline constexpr std::uint8_t kRedactionFlagLogCompactor = 1u << 1;
inline constexpr std::uint8_t kRedactionFlagAstFolding = 1u << 2;

[[nodiscard]] constexpr bool is_json_ws_ch(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

[[nodiscard]] char ascii_lower_ch(char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] bool ascii_ieq(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (ascii_lower_ch(a[i]) != ascii_lower_ch(b[i])) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] bool ascii_icontains(std::string_view hay,
                                   std::string_view needle) noexcept {
  if (needle.empty()) {
    return true;
  }
  if (hay.size() < needle.size()) {
    return false;
  }
  for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
    if (ascii_ieq(hay.substr(i, needle.size()), needle)) {
      return true;
    }
  }
  return false;
}

template <std::size_t N>
void copy_fixed_sv(std::array<char, N>& dst, std::string_view src) noexcept {
  dst.fill('\0');
  const std::size_t n = std::min(src.size(), N - 1);
  if (n > 0) {
    std::memcpy(dst.data(), src.data(), n);
  }
}

[[nodiscard]] bool is_sensitive_query_key(std::string_view key) noexcept {
  static constexpr std::array<std::string_view, 8> kSensitiveKeys = {
      "key", "token", "secret", "auth", "sig", "cookie", "pass", "pwd",
  };
  for (std::string_view pat : kSensitiveKeys) {
    if (ascii_icontains(key, pat)) {
      return true;
    }
  }
  return false;
}

template <std::size_t N>
void copy_sanitized_target(std::array<char, N>& dst,
                           std::string_view raw_target) noexcept {
  dst.fill('\0');
  const std::size_t qpos = raw_target.find('?');
  if (qpos == std::string_view::npos) {
    copy_fixed_sv(dst, raw_target);
    return;
  }
  std::size_t out_len = 0;
  auto append_sv = [&](std::string_view s) noexcept {
    const std::size_t avail = (out_len < N - 1) ? ((N - 1) - out_len) : 0;
    const std::size_t take = std::min(avail, s.size());
    if (take > 0) {
      std::memcpy(dst.data() + out_len, s.data(), take);
      out_len += take;
    }
  };

  append_sv(raw_target.substr(0, qpos + 1));
  std::string_view query = raw_target.substr(qpos + 1);
  bool first = true;
  while (!query.empty()) {
    const std::size_t amp = query.find('&');
    const std::string_view param =
        (amp == std::string_view::npos) ? query : query.substr(0, amp);
    if (!first) {
      append_sv("&");
    }
    first = false;
    const std::size_t eq = param.find('=');
    if (eq == std::string_view::npos) {
      append_sv(param);
    } else {
      const std::string_view k = param.substr(0, eq);
      append_sv(k);
      append_sv("=");
      if (is_sensitive_query_key(k)) {
        append_sv("[REDACTED]");
      } else {
        append_sv(param.substr(eq + 1));
      }
    }
    if (amp == std::string_view::npos) {
      break;
    }
    query.remove_prefix(amp + 1);
  }
}

[[nodiscard]] std::uint8_t stripped_header_bit(std::string_view name) noexcept {
  if (ascii_ieq(name, "authorization")) {
    return kStrippedHeaderAuthorization;
  }
  if (ascii_ieq(name, "x-api-key")) {
    return kStrippedHeaderXApiKey;
  }
  if (ascii_ieq(name, "x-goog-api-key")) {
    return kStrippedHeaderXGoogApiKey;
  }
  if (ascii_ieq(name, "anthropic-beta")) {
    return kStrippedHeaderAnthropicBeta;
  }
  if (ascii_ieq(name, "anthropic-version")) {
    return kStrippedHeaderAnthropicVersion;
  }
  return 0u;
}

[[nodiscard]] bool is_synthetic_self_test_request(
    std::span<const policy::IncomingHeaderView> headers) noexcept {
  for (const auto& h : headers) {
    if (ascii_ieq(h.name, "x-lexweir-synthetic") ||
        ascii_ieq(h.name, "x-lexweir-self-test")) {
      std::string_view v = h.value;
      while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) {
        v.remove_prefix(1);
      }
      while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) {
        v.remove_suffix(1);
      }
      if (v == "1" || ascii_ieq(v, "true") || ascii_ieq(v, "yes")) {
        return true;
      }
    } else if (ascii_ieq(h.name, "user-agent")) {
      if (ascii_icontains(h.value, "lexweir-self-test") ||
          ascii_icontains(h.value, "lexweir-synthetic") ||
          ascii_icontains(h.value, "lexweird-probe")) {
        return true;
      }
    }
  }
  return false;
}

void skip_json_ws_local(std::string_view sv, std::size_t& pos) noexcept {
  while (pos < sv.size() && is_json_ws_ch(sv[pos])) {
    ++pos;
  }
}

[[nodiscard]] bool read_json_str_local(std::string_view sv,
                                       std::size_t& pos,
                                       std::string_view& out) noexcept {
  if (pos >= sv.size() || sv[pos] != '"') {
    return false;
  }
  const std::size_t start = pos + 1;
  ++pos;
  while (pos < sv.size()) {
    const char c = sv[pos++];
    if (c == '\\') {
      if (pos >= sv.size()) {
        return false;
      }
      ++pos;
    } else if (c == '"') {
      out = sv.substr(start, (pos - 1) - start);
      return true;
    }
  }
  return false;
}

[[nodiscard]] bool skip_json_val_local(std::string_view sv,
                                       std::size_t& pos) noexcept {
  skip_json_ws_local(sv, pos);
  if (pos >= sv.size()) {
    return false;
  }
  const char c0 = sv[pos];
  if (c0 == '"') {
    std::string_view unused;
    return read_json_str_local(sv, pos, unused);
  }
  if (c0 == '{' || c0 == '[') {
    std::size_t depth = 0;
    bool in_str = false;
    while (pos < sv.size()) {
      const char c = sv[pos++];
      if (in_str) {
        if (c == '\\') {
          if (pos >= sv.size()) {
            return false;
          }
          ++pos;
        } else if (c == '"') {
          in_str = false;
        }
        continue;
      }
      if (c == '"') {
        in_str = true;
      } else if (c == '{' || c == '[') {
        ++depth;
      } else if (c == '}' || c == ']') {
        if (depth == 0) {
          return false;
        }
        --depth;
        if (depth == 0) {
          return true;
        }
      }
    }
    return false;
  }
  while (pos < sv.size()) {
    const char c = sv[pos];
    if (is_json_ws_ch(c) || c == ',' || c == '}' || c == ']') {
      return true;
    }
    ++pos;
  }
  return true;
}

[[nodiscard]] std::string_view extract_object_role_zero_heap(
    std::string_view obj) noexcept {
  std::size_t pos = 0;
  skip_json_ws_local(obj, pos);
  if (pos >= obj.size() || obj[pos] != '{') {
    return {};
  }
  ++pos;
  while (pos < obj.size()) {
    skip_json_ws_local(obj, pos);
    if (pos >= obj.size() || obj[pos] == '}') {
      break;
    }
    std::string_view k;
    if (!read_json_str_local(obj, pos, k)) {
      break;
    }
    skip_json_ws_local(obj, pos);
    if (pos >= obj.size() || obj[pos] != ':') {
      break;
    }
    ++pos;
    skip_json_ws_local(obj, pos);
    if (k == "role" && pos < obj.size() && obj[pos] == '"') {
      std::string_view role;
      if (read_json_str_local(obj, pos, role)) {
        return role;
      }
      return {};
    }
    if (!skip_json_val_local(obj, pos)) {
      break;
    }
    skip_json_ws_local(obj, pos);
    if (pos < obj.size() && obj[pos] == ',') {
      ++pos;
    }
  }
  return {};
}

struct RequestBodyShapeMeta {
  std::array<char, 96> model{};
  std::array<char, 24> effort{};
  std::uint64_t system_bytes{0};
  std::uint64_t tools_bytes{0};
  std::uint64_t history_bytes{0};
  std::uint64_t current_turn_bytes{0};
};

// Pure zero-heap O(N) inspector extracting model, reasoning effort, and
// structural block byte counts (system/tools/history/current_turn) without
// retaining any prompt text or source code.
[[nodiscard]] RequestBodyShapeMeta inspect_request_body_zero_heap(
    std::string_view body) noexcept {
  RequestBodyShapeMeta meta{};
  if (body.empty()) {
    return meta;
  }

  std::size_t pos = 0;
  skip_json_ws_local(body, pos);
  if (pos >= body.size() || body[pos] != '{') {
    return meta;
  }
  ++pos;

  auto scan_message_array = [&](std::string_view arr_sv) noexcept {
    std::size_t ap = 0;
    skip_json_ws_local(arr_sv, ap);
    if (ap >= arr_sv.size() || arr_sv[ap] != '[') {
      return;
    }
    ++ap;
    std::uint64_t non_system_total = 0;
    std::uint64_t last_non_system_bytes = 0;
    while (ap < arr_sv.size()) {
      skip_json_ws_local(arr_sv, ap);
      if (ap >= arr_sv.size() || arr_sv[ap] == ']') {
        break;
      }
      const std::size_t elem_start = ap;
      if (!skip_json_val_local(arr_sv, ap)) {
        break;
      }
      const std::size_t elem_len = ap - elem_start;
      const std::string_view elem_sv = arr_sv.substr(elem_start, elem_len);
      const std::string_view role = extract_object_role_zero_heap(elem_sv);
      if (role == "system" || role == "developer") {
        meta.system_bytes += elem_len;
      } else {
        non_system_total += elem_len;
        last_non_system_bytes = elem_len;
      }
      skip_json_ws_local(arr_sv, ap);
      if (ap < arr_sv.size() && arr_sv[ap] == ',') {
        ++ap;
      }
    }
    if (non_system_total >= last_non_system_bytes) {
      meta.history_bytes += (non_system_total - last_non_system_bytes);
      meta.current_turn_bytes += last_non_system_bytes;
    }
  };

  while (pos < body.size()) {
    skip_json_ws_local(body, pos);
    if (pos >= body.size() || body[pos] == '}') {
      break;
    }
    std::string_view key;
    if (!read_json_str_local(body, pos, key)) {
      break;
    }
    skip_json_ws_local(body, pos);
    if (pos >= body.size() || body[pos] != ':') {
      break;
    }
    ++pos;
    skip_json_ws_local(body, pos);
    const std::size_t val_start = pos;
    if (!skip_json_val_local(body, pos)) {
      break;
    }
    const std::string_view val_sv = body.substr(val_start, pos - val_start);

    if (key == "model" && val_sv.size() >= 2 && val_sv.front() == '"') {
      std::size_t sp = 0;
      std::string_view mv;
      if (read_json_str_local(val_sv, sp, mv)) {
        copy_fixed_sv(meta.model, mv);
      }
    } else if (key == "reasoning_effort" && val_sv.size() >= 2 &&
               val_sv.front() == '"') {
      std::size_t sp = 0;
      std::string_view ev;
      if (read_json_str_local(val_sv, sp, ev)) {
        copy_fixed_sv(meta.effort, ev);
      }
    } else if (key == "reasoning" && !val_sv.empty() && val_sv.front() == '{') {
      std::size_t sp = 1;
      while (sp < val_sv.size()) {
        skip_json_ws_local(val_sv, sp);
        if (sp >= val_sv.size() || val_sv[sp] == '}') {
          break;
        }
        std::string_view rk;
        if (!read_json_str_local(val_sv, sp, rk)) {
          break;
        }
        skip_json_ws_local(val_sv, sp);
        if (sp >= val_sv.size() || val_sv[sp] != ':') {
          break;
        }
        ++sp;
        skip_json_ws_local(val_sv, sp);
        if (rk == "effort" && sp < val_sv.size() && val_sv[sp] == '"') {
          std::string_view ev;
          if (read_json_str_local(val_sv, sp, ev)) {
            copy_fixed_sv(meta.effort, ev);
          }
        } else if (!skip_json_val_local(val_sv, sp)) {
          break;
        }
        skip_json_ws_local(val_sv, sp);
        if (sp < val_sv.size() && val_sv[sp] == ',') {
          ++sp;
        }
      }
    } else if (key == "thinking" && !val_sv.empty() && val_sv.front() == '{' &&
               meta.effort[0] == '\0') {
      std::size_t sp = 1;
      while (sp < val_sv.size()) {
        skip_json_ws_local(val_sv, sp);
        if (sp >= val_sv.size() || val_sv[sp] == '}') {
          break;
        }
        std::string_view tk;
        if (!read_json_str_local(val_sv, sp, tk)) {
          break;
        }
        skip_json_ws_local(val_sv, sp);
        if (sp >= val_sv.size() || val_sv[sp] != ':') {
          break;
        }
        ++sp;
        skip_json_ws_local(val_sv, sp);
        if (tk == "type" && sp < val_sv.size() && val_sv[sp] == '"') {
          std::string_view tv;
          if (read_json_str_local(val_sv, sp, tv) && !tv.empty() &&
              tv != "disabled") {
            copy_fixed_sv(meta.effort, tv);
          }
        } else if (!skip_json_val_local(val_sv, sp)) {
          break;
        }
        skip_json_ws_local(val_sv, sp);
        if (sp < val_sv.size() && val_sv[sp] == ',') {
          ++sp;
        }
      }
    } else if (key == "system" || key == "instructions" ||
               key == "systemInstruction" || key == "system_instruction") {
      meta.system_bytes += val_sv.size();
    } else if (key == "tools" || key == "functions") {
      meta.tools_bytes += val_sv.size();
    } else if (key == "messages" || key == "contents") {
      if (!val_sv.empty() && val_sv.front() == '[') {
        scan_message_array(val_sv);
      }
    } else if (key == "input") {
      if (!val_sv.empty() && val_sv.front() == '[') {
        scan_message_array(val_sv);
      } else if (!val_sv.empty() && val_sv.front() == '"') {
        meta.current_turn_bytes += val_sv.size();
      }
    }

    skip_json_ws_local(body, pos);
    if (pos < body.size() && body[pos] == ',') {
      ++pos;
    }
  }
  return meta;
}

[[nodiscard]] std::int64_t wall_now_unix_ms() noexcept {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

[[nodiscard]] pipeline::IngressProto to_ingress_proto(policy::WireProto wp) noexcept {
  switch (wp) {
    case policy::WireProto::kAnthropicMessages:
      return pipeline::IngressProto::kAnthropicMessages;
    case policy::WireProto::kOpenAiChat:
      return pipeline::IngressProto::kOpenAiChat;
    case policy::WireProto::kOpenAiResponses:
      return pipeline::IngressProto::kOpenAiResponses;
    case policy::WireProto::kGeminiGenerate:
      return pipeline::IngressProto::kGeminiGenerate;
  }
  return pipeline::IngressProto::kOpenAiChat;
}

[[nodiscard]] pipeline::EgressProto to_egress_proto(policy::WireProto wp) noexcept {
  switch (wp) {
    case policy::WireProto::kAnthropicMessages:
      return pipeline::EgressProto::kAnthropicMessages;
    case policy::WireProto::kOpenAiChat:
      return pipeline::EgressProto::kOpenAiChat;
    case policy::WireProto::kOpenAiResponses:
      return pipeline::EgressProto::kOpenAiResponses;
    case policy::WireProto::kGeminiGenerate:
      return pipeline::EgressProto::kGeminiGenerate;
  }
  return pipeline::EgressProto::kOpenAiChat;
}

[[nodiscard]] bool has_failover_peer_for(
    const policy::RuntimeGatewayPolicy& pol,
    const policy::UpstreamEndpointPolicy& target,
    const policy::AgentRouteBinding* route) noexcept {
  const std::uint8_t allowed_mask =
      (route != nullptr) ? route->allowed_tiers_mask : policy::kAllTrustTiersMask;
  for (const auto& u : pol.upstreams) {
    if (u.id == target.id || u.protocol != target.protocol) {
      continue;
    }
    if (u.trust_tier == target.trust_tier) {
      return true;
    }
    if (!pol.no_cross_tier_failover &&
        policy::trust_tier_in_mask(u.trust_tier, allowed_mask)) {
      return true;
    }
  }
  return false;
}

constexpr std::int64_t kCooldownSlotReclaiming =
    std::numeric_limits<std::int64_t>::min();

void init_process_nonce_key(std::uint64_t& k0, std::uint64_t& k1) noexcept {
  unsigned char key_bytes[16]{};
  if (RAND_bytes(key_bytes, sizeof(key_bytes)) == 1) {
    std::memcpy(&k0, key_bytes, sizeof(k0));
    std::memcpy(&k1, key_bytes + sizeof(k0), sizeof(k1));
    return;
  }
  try {
    std::random_device rd;
    k0 = (static_cast<std::uint64_t>(rd()) << 32) |
         static_cast<std::uint64_t>(rd());
    k1 = (static_cast<std::uint64_t>(rd()) << 32) |
         static_cast<std::uint64_t>(rd());
  } catch (...) {
    const auto ticks = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    k0 = ticks ^ 0x736f6d6570736575ULL;
    k1 = (ticks * 0x9e3779b97f4a7c15ULL) ^ 0x646f72616e646f6dULL;
  }
}

// Composite PipelineHook chaining ProtocolBridgeHook <-> PromptToolShimHook when a
// non-OpenAI downstream Agent (e.g. Claude Code speaking Anthropic /v1/messages)
// targets a text-only Web LLM sidecar (e.g. Gemini Web speaking OpenAI text + XML shim).
class ChainedBridgeAndShimHook final : public pipeline::PipelineHook {
 public:
  ChainedBridgeAndShimHook(pipeline::ProtocolBridgeHook& bridge,
                           pipeline::PromptToolShimHook& shim) noexcept
      : bridge_(bridge), shim_(shim) {}

  [[nodiscard]] pipeline::TransformResult on_request_body(
      std::span<const std::byte> request_body,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override {
    const auto step1 = bridge_.on_request_body(request_body, session_arena, chunk_arena);
    if (!step1.ok) {
      return step1;
    }
    const auto in2 = step1.modified ? step1.output_bytes : request_body;
    return shim_.on_request_body(in2, session_arena, chunk_arena);
  }

  [[nodiscard]] pipeline::TransformResult on_response_chunk(
      std::span<const std::byte> upstream_chunk,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override {
    const auto step1 = shim_.on_response_chunk(upstream_chunk, session_arena, chunk_arena);
    if (!step1.ok || step1.output_bytes.empty()) {
      return step1;
    }
    return bridge_.on_response_chunk(step1.output_bytes, session_arena, chunk_arena);
  }

  [[nodiscard]] pipeline::TransformResult on_response_end(
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override {
    try {
      const auto tail1 = shim_.on_response_end(session_arena, chunk_arena);
      if (!tail1.ok) {
        return tail1;
      }
      std::span<const std::byte> mid_bytes{};
      if (!tail1.output_bytes.empty()) {
        const auto mid =
            bridge_.on_response_chunk(tail1.output_bytes, session_arena, chunk_arena);
        if (!mid.ok) {
          return mid;
        }
        if (!mid.output_bytes.empty()) {
          auto* mid_copy = static_cast<std::byte*>(
              chunk_arena.resource()->allocate(mid.output_bytes.size(), 8));
          std::memcpy(mid_copy, mid.output_bytes.data(), mid.output_bytes.size());
          mid_bytes = std::span<const std::byte>(mid_copy, mid.output_bytes.size());
        }
      }
      const auto tail2 = bridge_.on_response_end(session_arena, chunk_arena);
      if (!tail2.ok) {
        return tail2;
      }
      if (mid_bytes.empty()) {
        return tail2;
      }
      if (tail2.output_bytes.empty()) {
        return pipeline::TransformResult{mid_bytes, true, true, {}};
      }
      const std::size_t total = mid_bytes.size() + tail2.output_bytes.size();
      auto* combined =
          static_cast<std::byte*>(chunk_arena.resource()->allocate(total, 8));
      std::memcpy(combined, mid_bytes.data(), mid_bytes.size());
      std::memcpy(combined + mid_bytes.size(),
                  tail2.output_bytes.data(),
                  tail2.output_bytes.size());
      return pipeline::TransformResult{
          std::span<const std::byte>(combined, total), true, true, {}};
    } catch (const std::bad_alloc&) {
      return pipeline::TransformResult{{}, false, false, "chunk_arena_bad_alloc"};
    }
  }

 private:
  pipeline::ProtocolBridgeHook& bridge_;
  pipeline::PromptToolShimHook& shim_;
};

// Composite PipelineHook wrapping JsonInspector (ContextSlimmer + SecretVault) on
// request ingress and HoldBackRestorer on response SSE egress around an inner hook.
class RedactionAndSlimmingBridgeHook final : public pipeline::PipelineHook {
 public:
  RedactionAndSlimmingBridgeHook(pipeline::PipelineHook& inner_hook,
                                 pipeline::SecretVault* vault,
                                 const pipeline::ContextSlimmer* slimmer,
                                 std::size_t max_json_doc_bytes)
      : inner_hook_(inner_hook),
        vault_(vault),
        slimmer_(slimmer),
        max_json_doc_bytes_(max_json_doc_bytes) {}

  [[nodiscard]] pipeline::TransformResult on_request_body(
      std::span<const std::byte> request_body,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override {
    std::span<const std::byte> current = request_body;
    bool redaction_modified = false;
    if (vault_ != nullptr || slimmer_ != nullptr) {
      const auto insp = pipeline::JsonInspector::inspect_and_transform(
          request_body,
          chunk_arena,
          vault_,
          slimmer_,
          {},
          &pipeline_metrics_,
          &slimming_report_);
      if (insp.ok && insp.modified) {
        current = insp.output_bytes;
        redaction_modified = true;
      }
      if (vault_ != nullptr && vault_->slot_count() > 0 && !restorer_.has_value()) {
        restorer_.emplace(*vault_, max_json_doc_bytes_);
      }
    }
    const auto inner_res =
        inner_hook_.on_request_body(current, session_arena, chunk_arena);
    if (!inner_res.ok) {
      return inner_res;
    }
    if (inner_res.modified) {
      return inner_res;
    }
    if (redaction_modified) {
      return pipeline::TransformResult{current, true, true, {}};
    }
    return inner_res;
  }

  [[nodiscard]] pipeline::TransformResult on_response_chunk(
      std::span<const std::byte> upstream_chunk,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override {
    const auto step1 =
        inner_hook_.on_response_chunk(upstream_chunk, session_arena, chunk_arena);
    if (!step1.ok || step1.output_bytes.empty()) {
      return step1;
    }
    if (!restorer_.has_value()) {
      return step1;
    }
    const auto step2 =
        restorer_->on_response_chunk(step1.output_bytes, session_arena, chunk_arena);
    if (!step2.ok) {
      return step2;
    }
    return pipeline::TransformResult{
        step2.output_bytes, step1.modified || step2.modified, true, {}};
  }

  [[nodiscard]] pipeline::TransformResult on_response_end(
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override {
    try {
      const auto tail1 = inner_hook_.on_response_end(session_arena, chunk_arena);
      if (!tail1.ok) {
        return tail1;
      }
      if (!restorer_.has_value()) {
        return tail1;
      }
      std::span<const std::byte> mid_bytes{};
      if (!tail1.output_bytes.empty()) {
        const auto mid = restorer_->on_response_chunk(
            tail1.output_bytes, session_arena, chunk_arena);
        if (!mid.ok) {
          return mid;
        }
        if (!mid.output_bytes.empty()) {
          auto* mid_copy = static_cast<std::byte*>(
              chunk_arena.resource()->allocate(mid.output_bytes.size(), 8));
          std::memcpy(mid_copy, mid.output_bytes.data(), mid.output_bytes.size());
          mid_bytes = std::span<const std::byte>(mid_copy, mid.output_bytes.size());
        }
      }
      const auto tail2 = restorer_->on_response_end(session_arena, chunk_arena);
      if (!tail2.ok) {
        return tail2;
      }
      if (mid_bytes.empty()) {
        return tail2;
      }
      if (tail2.output_bytes.empty()) {
        return pipeline::TransformResult{mid_bytes, true, true, {}};
      }
      const std::size_t total = mid_bytes.size() + tail2.output_bytes.size();
      auto* combined =
          static_cast<std::byte*>(chunk_arena.resource()->allocate(total, 8));
      std::memcpy(combined, mid_bytes.data(), mid_bytes.size());
      std::memcpy(combined + mid_bytes.size(),
                  tail2.output_bytes.data(),
                  tail2.output_bytes.size());
      return pipeline::TransformResult{
          std::span<const std::byte>(combined, total), true, true, {}};
    } catch (const std::bad_alloc&) {
      return pipeline::TransformResult{{}, false, false, "chunk_arena_bad_alloc"};
    }
  }

  [[nodiscard]] const pipeline::ContextSlimmingReport& slimming_report() const noexcept {
    return slimming_report_;
  }

  [[nodiscard]] pipeline::RestorerChannelTelemetry restorer_telemetry() const noexcept {
    if (!restorer_.has_value()) {
      return pipeline::RestorerChannelTelemetry{};
    }
    return restorer_->telemetry();
  }

 private:
  pipeline::PipelineHook& inner_hook_;
  pipeline::SecretVault* vault_{nullptr};
  const pipeline::ContextSlimmer* slimmer_{nullptr};
  std::size_t max_json_doc_bytes_{16 * 1024};
  pipeline::PipelineMetrics pipeline_metrics_{};
  pipeline::ContextSlimmingReport slimming_report_{};
  std::optional<pipeline::HoldBackRestorer> restorer_;
};

[[nodiscard]] policy::AgentId preclassify_agent_from_target(
    std::string_view raw_target,
    std::span<const policy::IncomingHeaderView> headers) noexcept {
  policy::UpstreamEndpointPolicy dummy;
  dummy.id = "probe";
  dummy.host = "127.0.0.1";
  const auto probe = policy::evaluate_agent_route("preclassify-probe", raw_target, headers, {}, dummy);
  return probe.agent;
}

[[nodiscard]] std::uint64_t fnv1a_64_nonzero(std::string_view s) noexcept {
  std::uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : s) {
    h ^= static_cast<std::uint64_t>(c);
    h *= 1099511628211ULL;
  }
  return (h == 0) ? 1ULL : h;
}

[[nodiscard]] std::int64_t steady_now_ms() noexcept {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

[[nodiscard]] std::string_view http_status_phrase(std::uint16_t code) noexcept {
  switch (code) {
    case 400:
      return "Bad Request";
    case 403:
      return "Forbidden";
    case 404:
      return "Not Found";
    case 429:
      return "Too Many Requests";
    case 503:
      return "Service Unavailable";
    default:
      return "Forbidden";
  }
}

void write_http_json_response(int fd,
                              std::uint16_t status_code,
                              std::string_view status_text,
                              std::string_view json_body,
                              int timeout_ms) noexcept {
  std::string resp;
  resp.reserve(160 + json_body.size());
  resp.append("HTTP/1.1 ");
  resp.append(std::to_string(status_code));
  resp.push_back(' ');
  resp.append(status_text);
  resp.append("\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: ");
  resp.append(std::to_string(json_body.size()));
  resp.append("\r\n\r\n");
  resp.append(json_body);

  (void)write_all_raw_fd(
      fd,
      std::span<const std::byte>(
          reinterpret_cast<const std::byte*>(resp.data()), resp.size()),
      timeout_ms);
}

}  // namespace

void populate_trace_redaction_summary_zero_heap(
    RedactedTraceEvent& ev,
    std::span<const pipeline::SecretSlotSummary> vault_slots,
    const pipeline::RestorerChannelTelemetry& restorer_telemetry,
    const pipeline::SecretWipeReceipt& wipe_receipt,
    const pipeline::ContextSlimmingReport& slimming_report,
    std::int64_t wiped_at_unix_ms) noexcept {
  const std::size_t total = vault_slots.size();
  const std::size_t take = std::min(total, kMaxInlineVaultSlotsPerTrace);
  ev.vault_slots_count = static_cast<std::uint32_t>(take);
  ev.vault_slots_total = static_cast<std::uint32_t>(total);
  ev.vault_slots_truncated = static_cast<std::uint32_t>(total - take);

  for (std::size_t i = 0; i < take; ++i) {
    const auto& src = vault_slots[i];
    auto& dst = ev.vault_slots[i];
    dst = FixedVaultSlotSummary{};

    const std::string_view slot_id = src.slot_id_view();
    const std::size_t sid_len = std::min(slot_id.size(), dst.slot_id.size());
    if (sid_len > 0) {
      std::memcpy(dst.slot_id.data(), slot_id.data(), sid_len);
    }
    dst.slot_id_len = static_cast<std::uint8_t>(sid_len);
    dst.detector_kind = static_cast<policy::VaultDetectorKind>(
        static_cast<std::uint8_t>(src.detector_kind));
    dst.charset_class = static_cast<policy::VaultCharsetClass>(
        static_cast<std::uint8_t>(src.charset_class));
    dst.shannon_entropy = src.shannon_entropy;
    dst.original_byte_len = static_cast<std::uint32_t>(src.original_byte_len);
    dst.occurrences = src.occurrences;

    // Defense-in-depth zero-plaintext clamp: enforce <=8B -> "****" and >8B -> "****XXXX".
    const std::string_view raw_mask = src.masked_preview_view();
    if (policy::is_valid_masked_preview(raw_mask, dst.original_byte_len)) {
      const std::size_t mlen = std::min(raw_mask.size(), dst.masked_preview.size());
      std::memcpy(dst.masked_preview.data(), raw_mask.data(), mlen);
      dst.masked_preview_len = static_cast<std::uint8_t>(mlen);
    } else {
      std::memcpy(dst.masked_preview.data(), "****", 4);
      dst.masked_preview_len = 4;
    }
  }

  ev.restorer_stats.total_restored = restorer_telemetry.total_restored;
  ev.restorer_stats.anthropic_text_delta_restored =
      restorer_telemetry.per_channel_restored[static_cast<std::size_t>(
          pipeline::RestoreChannel::kAnthropicTextDelta)];
  ev.restorer_stats.anthropic_input_json_delta_restored =
      restorer_telemetry.per_channel_restored[static_cast<std::size_t>(
          pipeline::RestoreChannel::kAnthropicInputJsonDelta)];
  ev.restorer_stats.openai_delta_content_restored =
      restorer_telemetry.per_channel_restored[static_cast<std::size_t>(
          pipeline::RestoreChannel::kOpenAiDeltaContent)];
  ev.restorer_stats.openai_function_arguments_restored =
      restorer_telemetry.per_channel_restored[static_cast<std::size_t>(
          pipeline::RestoreChannel::kOpenAiFunctionArguments)];
  ev.restorer_stats.unknown_placeholders_passthrough =
      restorer_telemetry.unknown_placeholders_passthrough;
  ev.restorer_stats.holdback_flushes = restorer_telemetry.holdback_flushes;
  ev.restorer_stats.max_hold_bytes_observed = restorer_telemetry.max_hold_bytes_observed;

  ev.wipe_receipt.wiped = wipe_receipt.wiped;
  ev.wipe_receipt.slots_wiped = wipe_receipt.slots_wiped;
  ev.wipe_receipt.plaintext_bytes_wiped = wipe_receipt.plaintext_bytes_wiped;
  ev.wipe_receipt.arena_inline_bytes_wiped = wipe_receipt.arena_inline_bytes_wiped;
  ev.wipe_receipt.spillover_blocks_wiped = wipe_receipt.spillover_blocks_wiped;
  ev.wipe_receipt.wiped_at_unix_ms =
      (wiped_at_unix_ms > 0) ? wiped_at_unix_ms
                             : (wipe_receipt.wiped ? wall_now_unix_ms() : 0LL);

  ev.slimming_summary.tokens_before_estimate = slimming_report.tokens_before_estimate;
  ev.slimming_summary.tokens_after_estimate = slimming_report.tokens_after_estimate;
  ev.slimming_summary.tokens_saved_log_compactor =
      slimming_report.tokens_saved_log_compactor;
  ev.slimming_summary.tokens_saved_ast_folding = slimming_report.tokens_saved_ast_folding;
  ev.slimming_summary.log_lines_compacted = slimming_report.log_lines_compacted;
  ev.slimming_summary.ast_functions_folded = slimming_report.ast_functions_folded;
  ev.slimming_summary.log_compactor_applied = slimming_report.log_compactor_applied;
  ev.slimming_summary.ast_folding_applied = slimming_report.ast_folding_applied;
  ev.slimming_summary.failed_open = slimming_report.failed_open;
  ev.slimming_summary.fallback_reason = static_cast<policy::SlimmingFallbackCode>(
      static_cast<std::uint8_t>(slimming_report.fallback_reason));
}

GatewayServer::GatewayServer(policy::RcuGatewayPolicyManager& policy_mgr,
                             UpstreamPool::DialCallback custom_dialer,
                             int io_timeout_ms,
                             int keepalive_idle_timeout_ms,
                             std::size_t trace_queue_capacity)
    : policy_mgr_(policy_mgr),
      custom_dialer_(std::move(custom_dialer)),
      io_timeout_ms_(io_timeout_ms),
      keepalive_idle_timeout_ms_(keepalive_idle_timeout_ms > 0
                                     ? keepalive_idle_timeout_ms
                                     : io_timeout_ms),
      trace_queue_capacity_(trace_queue_capacity > 0 ? trace_queue_capacity : 1024),
      primary_spsc_queue_(std::make_unique<core::SpscRingBuffer<RedactedTraceEvent>>(
          trace_queue_capacity_)),
      trace_queue_(std::make_unique<core::LockFreeRingBuffer<RedactedTraceEvent>>(
          trace_queue_capacity_)) {
  init_process_nonce_key(nonce_k0_, nonce_k1_);
}

void GatewayServer::set_redaction_bridge_config(RedactionBridgeConfig config) {
  if (config.enable_secret_vault && secret_detector_engine_ == nullptr) {
    secret_detector_engine_ = std::make_unique<pipeline::SecretDetectorEngine>();
  }
  std::uint8_t flags = 0u;
  if (config.enable_secret_vault) {
    flags |= kRedactionFlagSecretVault;
  }
  if (config.enable_log_compactor) {
    flags |= kRedactionFlagLogCompactor;
  }
  if (config.enable_ast_folding) {
    flags |= kRedactionFlagAstFolding;
  }
  redaction_bridge_flags_.store(flags, std::memory_order_release);
}

RedactionBridgeConfig GatewayServer::redaction_bridge_config() const noexcept {
  const std::uint8_t flags =
      redaction_bridge_flags_.load(std::memory_order_acquire);
  RedactionBridgeConfig cfg{};
  cfg.enable_secret_vault = (flags & kRedactionFlagSecretVault) != 0u;
  cfg.enable_log_compactor = (flags & kRedactionFlagLogCompactor) != 0u;
  cfg.enable_ast_folding = (flags & kRedactionFlagAstFolding) != 0u;
  return cfg;
}

GatewayServer::~GatewayServer() { stop(); }

bool GatewayServer::start_tcp_listener(std::string_view bind_host,
                                       std::uint16_t bind_port,
                                       std::uint32_t worker_count) {
  if (running_.load(std::memory_order_acquire)) {
    return false;
  }

  struct addrinfo hints {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;

  const std::string host_str(bind_host.empty() ? "127.0.0.1" : bind_host);
  const std::string port_str = std::to_string(bind_port);
  struct addrinfo* res = nullptr;
  if (::getaddrinfo(host_str.c_str(), port_str.c_str(), &hints, &res) != 0 ||
      res == nullptr) {
    return false;
  }

  int lfd = -1;
  for (struct addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
    const int fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) {
      continue;
    }
    const int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    configure_stream_fd_nonblocking_nosigpipe(fd);

    if (::bind(fd, ai->ai_addr, ai->ai_addrlen) == 0 && ::listen(fd, 128) == 0) {
      lfd = fd;
      break;
    }
    (void)::close(fd);
  }
  ::freeaddrinfo(res);

  if (lfd < 0) {
    return false;
  }

  struct sockaddr_storage bound_addr {};
  socklen_t addr_len = sizeof(bound_addr);
  if (::getsockname(lfd, reinterpret_cast<struct sockaddr*>(&bound_addr), &addr_len) == 0) {
    if (bound_addr.ss_family == AF_INET) {
      bound_port_ = ntohs(
          reinterpret_cast<const struct sockaddr_in*>(&bound_addr)->sin_port);
    } else if (bound_addr.ss_family == AF_INET6) {
      bound_port_ = ntohs(
          reinterpret_cast<const struct sockaddr_in6*>(&bound_addr)->sin6_port);
    }
  } else {
    bound_port_ = bind_port;
  }

  active_listen_host_ = host_str;
  listen_fd_.store(lfd, std::memory_order_release);
  stop_requested_.store(false, std::memory_order_release);
  running_.store(true, std::memory_order_release);

  const std::uint32_t n_workers = (worker_count == 0) ? 1 : worker_count;
  worker_spsc_rings_ready_.store(false, std::memory_order_release);
  worker_spsc_rings_.clear();
  worker_spsc_rings_.reserve(n_workers);
  for (std::uint32_t i = 0; i < n_workers; ++i) {
    worker_spsc_rings_.push_back(
        std::make_unique<core::SpscRingBuffer<RedactedTraceEvent>>(
            trace_queue_capacity_));
  }
  worker_spsc_rings_ready_.store(true, std::memory_order_release);

  workers_.reserve(n_workers);
  for (std::uint32_t i = 0; i < n_workers; ++i) {
    workers_.emplace_back(&GatewayServer::worker_accept_loop,
                          this,
                          static_cast<std::size_t>(i));
  }
  return true;
}

void GatewayServer::stop() noexcept {
  stop_requested_.store(true, std::memory_order_release);
  if (const int lfd = listen_fd_.load(std::memory_order_acquire); lfd >= 0) {
    (void)::shutdown(lfd, SHUT_RDWR);
  }
  for (auto& w : workers_) {
    if (w.joinable()) {
      w.join();
    }
  }
  workers_.clear();
  if (const int lfd = listen_fd_.exchange(-1, std::memory_order_acq_rel); lfd >= 0) {
    (void)::close(lfd);
  }
  running_.store(false, std::memory_order_release);
}

std::int64_t GatewayServer::current_steady_ms() noexcept {
  return steady_now_ms();
}

void GatewayServer::mark_upstream_cooldown(std::string_view upstream_id,
                                           std::uint32_t cooldown_sec,
                                           std::int64_t now_steady_ms) noexcept {
  if (upstream_id.empty() || cooldown_sec == 0) {
    return;
  }
  const std::uint64_t h = fnv1a_64_nonzero(upstream_id);
  const std::int64_t until_ms =
      now_steady_ms + static_cast<std::int64_t>(cooldown_sec) * 1000LL;
  const std::size_t start = static_cast<std::size_t>(h % kMaxCooldownSlots);
  for (std::size_t i = 0; i < kMaxCooldownSlots; ++i) {
    auto& slot = cooldown_slots_[(start + i) % kMaxCooldownSlots];
    const std::uint64_t cur_h = slot.id_hash.load(std::memory_order_acquire);
    if (cur_h == h) {
      std::int64_t cur_until = slot.until_steady_ms.load(std::memory_order_acquire);
      while (cur_until != kCooldownSlotReclaiming) {
        if (slot.until_steady_ms.compare_exchange_weak(
                cur_until, until_ms, std::memory_order_acq_rel)) {
          return;
        }
      }
      continue;
    }
    if (cur_h == 0) {
      std::uint64_t expected = 0;
      if (slot.id_hash.compare_exchange_strong(
              expected, h, std::memory_order_acq_rel)) {
        slot.until_steady_ms.store(until_ms, std::memory_order_release);
        return;
      }
      if (expected == h) {
        std::int64_t cur_until = slot.until_steady_ms.load(std::memory_order_acquire);
        while (cur_until != kCooldownSlotReclaiming) {
          if (slot.until_steady_ms.compare_exchange_weak(
                  cur_until, until_ms, std::memory_order_acq_rel)) {
            return;
          }
        }
      }
    }
  }
  // Fallback: atomically reclaim an expired slot via CAS sentinel if all 64 slots are occupied.
  for (std::size_t i = 0; i < kMaxCooldownSlots; ++i) {
    auto& slot = cooldown_slots_[(start + i) % kMaxCooldownSlots];
    std::int64_t cur_until = slot.until_steady_ms.load(std::memory_order_acquire);
    if (cur_until == kCooldownSlotReclaiming || cur_until > now_steady_ms) {
      continue;
    }
    if (slot.until_steady_ms.compare_exchange_strong(
            cur_until, kCooldownSlotReclaiming, std::memory_order_acq_rel)) {
      slot.id_hash.store(h, std::memory_order_release);
      slot.until_steady_ms.store(until_ms, std::memory_order_release);
      return;
    }
  }
}

std::int64_t GatewayServer::upstream_cooldown_until_ms(
    std::string_view upstream_id) const noexcept {
  if (upstream_id.empty()) {
    return 0;
  }
  const std::uint64_t h = fnv1a_64_nonzero(upstream_id);
  const std::size_t start = static_cast<std::size_t>(h % kMaxCooldownSlots);
  for (std::size_t i = 0; i < kMaxCooldownSlots; ++i) {
    const auto& slot = cooldown_slots_[(start + i) % kMaxCooldownSlots];
    const std::uint64_t cur_h = slot.id_hash.load(std::memory_order_acquire);
    if (cur_h == h) {
      const std::int64_t v = slot.until_steady_ms.load(std::memory_order_acquire);
      return (v > 0) ? v : 0;
    }
    if (cur_h == 0) {
      return 0;
    }
  }
  return 0;
}

void GatewayServer::clear_upstream_cooldowns() noexcept {
  for (auto& slot : cooldown_slots_) {
    slot.until_steady_ms.store(0, std::memory_order_release);
    slot.id_hash.store(0, std::memory_order_release);
  }
}

void GatewayServer::worker_accept_loop(std::size_t worker_idx) noexcept {
  UpstreamPool worker_pool(custom_dialer_);
  core::SessionArena session_arena;
  core::ChunkArena chunk_arena;

  while (!stop_requested_.load(std::memory_order_acquire)) {
    const int lfd = listen_fd_.load(std::memory_order_acquire);
    if (lfd < 0) {
      break;
    }
    struct pollfd pfd {};
    pfd.fd = lfd;
    pfd.events = POLLIN;
    const int rc = ::poll(&pfd, 1, 50);
    if (rc <= 0 || stop_requested_.load(std::memory_order_acquire)) {
      continue;
    }
    if ((pfd.revents & POLLIN) == 0) {
      continue;
    }

    for (;;) {
      const int cfd = ::accept(lfd, nullptr, nullptr);
      if (cfd < 0) {
        if (errno == EINTR) {
          continue;
        }
        if (errno == EMFILE || errno == ENFILE) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        break;
      }
      configure_stream_fd_nonblocking_nosigpipe(cfd);
      serve_client_connection_impl(
          cfd, worker_pool, session_arena, chunk_arena, worker_idx, false);
      (void)::close(cfd);
    }
  }
}

void GatewayServer::serve_client_connection(
    int client_fd,
    UpstreamPool& worker_pool,
    core::SessionArena& session_arena,
    core::ChunkArena& chunk_arena) noexcept {
  serve_client_connection_impl(
      client_fd, worker_pool, session_arena, chunk_arena, std::nullopt, false);
}

void GatewayServer::serve_client_connection_spsc(
    int client_fd,
    UpstreamPool& worker_pool,
    core::SessionArena& session_arena,
    core::ChunkArena& chunk_arena) noexcept {
  serve_client_connection_impl(
      client_fd, worker_pool, session_arena, chunk_arena, std::nullopt, true);
}

void GatewayServer::serve_client_connection_impl(
    int client_fd,
    UpstreamPool& worker_pool,
    core::SessionArena& session_arena,
    core::ChunkArena& chunk_arena,
    std::optional<std::size_t> spsc_worker_idx,
    bool use_primary_spsc) noexcept {
  configure_stream_fd_nonblocking_nosigpipe(client_fd);

  for (;;) {
    HttpRequestParser req_parser;
    std::array<std::byte, 8192> io_buf{};
    while (!req_parser.message_complete()) {
      const auto rd = read_some_raw_fd(client_fd, io_buf, keepalive_idle_timeout_ms_);
      if (rd.status != StreamIoStatus::kOk) {
        return;
      }
      if (!req_parser.feed(
              std::span<const std::byte>(io_buf.data(), rd.bytes_transferred))) {
        write_http_json_response(
            client_fd,
            400,
            "Bad Request",
            "{\"error\":{\"message\":\"malformed_http_request\",\"type\":\"invalid_request_error\"}}",
            io_timeout_ms_);
        return;
      }
    }

    ParsedHttpRequest req = req_parser.request();
    const auto t_req_start = std::chrono::steady_clock::now();
    const auto policy_snap = policy_mgr_.active();
    if (!policy_snap) {
      write_http_json_response(
          client_fd,
          503,
          "Service Unavailable",
          "{\"error\":{\"message\":\"policy_uninitialized\",\"type\":\"server_error\"}}",
          io_timeout_ms_);
      return;
    }

    std::vector<policy::IncomingHeaderView> hdr_views;
    hdr_views.reserve(req.headers.size());
    for (const auto& h : req.headers) {
      hdr_views.push_back(policy::IncomingHeaderView{h.name, h.value});
    }

    const std::string_view effective_listen_host =
        running_.load(std::memory_order_acquire)
            ? std::string_view(active_listen_host_)
            : std::string_view(policy_snap->listen_host);

    // Enforce loopback DNS-rebinding & Origin check BEFORE /healthz or any route!
    if (!policy::is_loopback_request_allowed(effective_listen_host, hdr_views)) {
      blocked_requests_.fetch_add(1, std::memory_order_relaxed);
      write_http_json_response(
          client_fd,
          403,
          "Forbidden",
          "{\"error\":{\"message\":\"lexweir fail_closed: dns_rebinding_blocked\",\"type\":\"policy_blocked\"}}",
          io_timeout_ms_);
      return;
    }

    // Health endpoint (now strictly protected by loopback DNS-rebinding fence!)
    if (req.method == "GET" &&
        (req.target == "/healthz" || req.target == "/agent/healthz")) {
      const auto m = metrics_snapshot();
      const bool killed = kill_switch_active_.load(std::memory_order_acquire);
      const std::string body =
          "{\"status\":\"" + std::string(killed ? "killed" : "ok") +
          "\",\"service\":\"lexweir\",\"policy_generation\":" +
          std::to_string(policy_snap->generation) +
          ",\"policy_rev\":" + std::to_string(policy_mgr_.rev()) +
          ",\"kill_switch\":" + std::string(killed ? "true" : "false") +
          ",\"total_requests\":" + std::to_string(m.total_requests) +
          ",\"xml_shimmed_tool_calls\":" + std::to_string(m.xml_shimmed_tool_calls) +
          ",\"policy_audited_requests\":" + std::to_string(m.policy_audited_requests) +
          ",\"kill_switch_rejected_requests\":" +
          std::to_string(m.kill_switch_rejected_requests) +
          ",\"gateway_overhead_p99_us\":" + std::to_string(m.gateway_overhead_p99_us) +
          ",\"dropped_trace_count\":" + std::to_string(m.dropped_trace_count) + "}";
      write_http_json_response(client_fd, 200, "OK", body, io_timeout_ms_);
      return;
    }

    total_requests_.fetch_add(1, std::memory_order_relaxed);

    const bool synthetic_flag = is_synthetic_self_test_request(hdr_views);
    const RequestBodyShapeMeta body_meta =
        (req.method == "POST" && !req.body.empty())
            ? inspect_request_body_zero_heap(req.body)
            : RequestBodyShapeMeta{};

    auto make_base_trace = [&]() noexcept -> RedactedTraceEvent {
      RedactedTraceEvent ev{};
      ev.policy_rev = policy_snap->rev();
      ev.synthetic_self_test = synthetic_flag;
      ev.model_in = body_meta.model;
      ev.model_out = body_meta.model;
      ev.effort_in = body_meta.effort;
      ev.effort_out = body_meta.effort;
      ev.system_bytes = body_meta.system_bytes;
      ev.tools_bytes = body_meta.tools_bytes;
      ev.history_bytes = body_meta.history_bytes;
      ev.current_turn_bytes = body_meta.current_turn_bytes;
      return ev;
    };

    // Lock-free atomic emergency Kill Switch: fail_closed 503 gateway_killed
    // immediately with zero upstream dials.
    if (kill_switch_active_.load(std::memory_order_acquire)) {
      blocked_requests_.fetch_add(1, std::memory_order_relaxed);
      kill_switch_rejected_requests_.fetch_add(1, std::memory_order_relaxed);
      const policy::AgentId killed_agent =
          preclassify_agent_from_target(req.target, hdr_views);
      const bool is_anthropic =
          (killed_agent == policy::AgentId::kClaudeCode) ||
          (req.target.find("/messages") != std::string::npos);
      const std::string_view err_json =
          is_anthropic
              ? std::string_view(
                    "{\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"message\":\"lexweir fail_closed: gateway_killed\"}}")
              : std::string_view(
                    "{\"error\":{\"message\":\"lexweir fail_closed: gateway_killed\",\"type\":\"gateway_killed\"}}");
      write_http_json_response(
          client_fd, 503, "Service Unavailable", err_json, io_timeout_ms_);

      RedactedTraceEvent ev = make_base_trace();
      ev.allowed = false;
      ev.reject_http_status = 503;
      ev.http_status = 503;
      copy_fixed_sv(ev.reject_code, "gateway_killed");
      ev.agent = killed_agent;
      ev.ingress_proto = is_anthropic ? policy::WireProto::kAnthropicMessages
                                      : policy::WireProto::kOpenAiChat;
      ev.egress_proto = ev.ingress_proto;
      copy_sanitized_target(ev.stripped_subpath, req.target);
      const auto elapsed_us = static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now() - t_req_start)
              .count());
      ev.gateway_overhead_us = elapsed_us;
      ev.total_ms = elapsed_us / 1000ULL;
      (void)emit_trace_event(ev, spsc_worker_idx, use_primary_spsc);
      return;
    }

    const policy::AgentId prelim_agent =
        preclassify_agent_from_target(req.target, hdr_views);

    std::array<policy::UpstreamCooldownView, kMaxCooldownSlots> cooldown_views{};
    const std::size_t n_up =
        std::min(policy_snap->upstreams.size(), kMaxCooldownSlots);
    for (std::size_t i = 0; i < n_up; ++i) {
      cooldown_views[i].upstream_id = policy_snap->upstreams[i].id;
      cooldown_views[i].cooldown_until_ms =
          upstream_cooldown_until_ms(policy_snap->upstreams[i].id);
    }

    const std::int64_t now_ms = steady_now_ms();
    const std::uint64_t rr_hint =
        failover_rr_counter_.fetch_add(1, std::memory_order_relaxed);
    const policy::FailoverSelectionResult sel =
        policy_snap->select_upstream_with_failover(
            prelim_agent,
            req.body,
            std::span<const policy::UpstreamCooldownView>(cooldown_views.data(), n_up),
            now_ms,
            rr_hint);

    const policy::UpstreamEndpointPolicy* target_up = sel.selected;
    if (target_up == nullptr) {
      blocked_requests_.fetch_add(1, std::memory_order_relaxed);
      const std::uint16_t code =
          (sel.reject_http_status != 0) ? sel.reject_http_status : 403;
      const std::string_view reject_code =
          sel.reject_code.empty() ? std::string_view("no_upstream_configured_for_agent")
                                  : sel.reject_code;
      const bool is_anthropic =
          (prelim_agent == policy::AgentId::kClaudeCode) ||
          (req.target.find("/messages") != std::string::npos);
      std::string err_json;
      if (is_anthropic) {
        err_json =
            "{\"type\":\"error\",\"error\":{\"type\":\"permission_error\",\"message\":\"lexweir fail_closed: " +
            std::string(reject_code) + "\"}}";
      } else {
        err_json =
            "{\"error\":{\"message\":\"lexweir fail_closed: " +
            std::string(reject_code) + "\",\"type\":\"policy_blocked\"}}";
      }
      write_http_json_response(
          client_fd, code, http_status_phrase(code), err_json, io_timeout_ms_);

      RedactedTraceEvent ev = make_base_trace();
      ev.allowed = false;
      ev.reject_http_status = code;
      ev.http_status = code;
      copy_fixed_sv(ev.reject_code, reject_code);
      ev.agent = prelim_agent;
      ev.ingress_proto = is_anthropic ? policy::WireProto::kAnthropicMessages
                                      : policy::WireProto::kOpenAiChat;
      ev.egress_proto = ev.ingress_proto;
      ev.blocked_cross_tier = sel.blocked_cross_tier;
      ev.confidential_rule_kind = sel.confidential_rule_kind;
      if (const auto* primary_up =
              policy_snap->resolve_upstream_for_agent(prelim_agent);
          primary_up != nullptr) {
        copy_fixed_sv(ev.upstream_id, primary_up->id);
        ev.trust_tier = primary_up->trust_tier;
        ev.egress_proto = primary_up->protocol;
        ev.tool_mode = primary_up->tool_mode;
        ev.effective_auth_mode = primary_up->auth_mode;
      }
      copy_sanitized_target(ev.stripped_subpath, req.target);
      const auto elapsed_us = static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now() - t_req_start)
              .count());
      ev.gateway_overhead_us = elapsed_us;
      ev.total_ms = elapsed_us / 1000ULL;
      (void)emit_trace_event(ev, spsc_worker_idx, use_primary_spsc);
      return;
    }

    if (sel.failed_over) {
      failover_requests_.fetch_add(1, std::memory_order_relaxed);
    }

    const policy::AgentRouteBinding* prelim_route_binding =
        policy_snap->resolve_route_for_agent(prelim_agent);
    policy::RouteTrustConstraints trust_constraints{};
    if (prelim_route_binding != nullptr) {
      trust_constraints.allowed_tiers_mask = prelim_route_binding->allowed_tiers_mask;
      trust_constraints.confidential_min_tier =
          prelim_route_binding->confidential_min_tier;
    }

    const policy::RouteDecision route_dec = policy::evaluate_agent_route(
        effective_listen_host,
        req.target,
        hdr_views,
        req.body,
        *target_up,
        policy_snap->audit_only,
        trust_constraints);

    if (route_dec.audit_logged_confidential) {
      policy_audited_requests_.fetch_add(1, std::memory_order_relaxed);
    }

    const policy::AgentRouteBinding* route_binding =
        policy_snap->resolve_route_for_agent(route_dec.agent);
    std::string override_model;
    pipeline::OpenAiRequestRewriteOptions rewrite_opts{};
    if (route_binding != nullptr) {
      override_model = route_binding->override_model;
      rewrite_opts.override_model = route_binding->override_model;
      rewrite_opts.reasoning_override_model = route_binding->reasoning_override_model;
      rewrite_opts.reasoning_model_suffix = route_binding->reasoning_model_suffix;
      rewrite_opts.reasoning_effort_max = route_binding->reasoning_effort_max;
    }

    if (!route_dec.allowed) {
      blocked_requests_.fetch_add(1, std::memory_order_relaxed);
      const std::uint16_t code =
          (route_dec.reject_http_status != 0) ? route_dec.reject_http_status : 403;
      const std::string_view phrase = http_status_phrase(code);
      std::string err_json;
      if (route_dec.ingress_proto == policy::WireProto::kAnthropicMessages) {
        err_json =
            "{\"type\":\"error\",\"error\":{\"type\":\"permission_error\",\"message\":\"lexweir fail_closed: " +
            std::string(route_dec.reject_code) + "\"}}";
      } else {
        err_json =
            "{\"error\":{\"message\":\"lexweir fail_closed: " +
            std::string(route_dec.reject_code) +
            "\",\"type\":\"policy_blocked\"}}";
      }
      write_http_json_response(client_fd, code, phrase, err_json, io_timeout_ms_);

      RedactedTraceEvent ev = make_base_trace();
      ev.allowed = false;
      ev.reject_http_status = code;
      ev.http_status = code;
      copy_fixed_sv(ev.reject_code, route_dec.reject_code);
      ev.audit_logged_confidential = route_dec.audit_logged_confidential;
      ev.agent = route_dec.agent;
      ev.ingress_proto = route_dec.ingress_proto;
      ev.egress_proto = route_dec.egress_proto;
      ev.tool_mode = route_dec.tool_mode;
      ev.effective_auth_mode = route_dec.effective_auth_mode;
      ev.strip_client_credentials = route_dec.strip_client_credentials;
      copy_sanitized_target(ev.stripped_subpath, route_dec.stripped_subpath);
      copy_sanitized_target(ev.forwarded_target, route_dec.forwarded_target);
      copy_fixed_sv(ev.upstream_id, target_up->id);
      ev.trust_tier = target_up->trust_tier;
      ev.failed_over = sel.failed_over;
      ev.same_tier_failover = sel.same_tier_failover;
      copy_fixed_sv(ev.failover_from_upstream, sel.failover_from_upstream_id);
      ev.blocked_cross_tier = sel.blocked_cross_tier;
      ev.confidential_rule_kind = route_dec.confidential_rule_kind;
      const auto elapsed_us = static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now() - t_req_start)
              .count());
      ev.gateway_overhead_us = elapsed_us;
      ev.total_ms = elapsed_us / 1000ULL;
      (void)emit_trace_event(ev, spsc_worker_idx, use_primary_spsc);
      return;
    }

    std::uint8_t stripped_mask = 0u;
    if (route_dec.strip_client_credentials) {
      std::vector<HttpHeader> filtered;
      filtered.reserve(req.headers.size() + 1);
      for (auto& h : req.headers) {
        if (!policy::should_strip_downstream_auth_header(h.name, route_dec)) {
          filtered.push_back(std::move(h));
        } else {
          stripped_mask |= stripped_header_bit(h.name);
        }
      }
      req.headers = std::move(filtered);
    }

    if (!target_up->upstream_bearer_token.empty()) {
      std::vector<HttpHeader> filtered;
      filtered.reserve(req.headers.size() + 1);
      for (auto& h : req.headers) {
        if (!ascii_ieq(h.name, "authorization")) {
          filtered.push_back(std::move(h));
        } else {
          stripped_mask |= kStrippedHeaderAuthorization;
        }
      }
      filtered.push_back(
          HttpHeader{"Authorization", "Bearer " + target_up->upstream_bearer_token});
      req.headers = std::move(filtered);
    }

    const pipeline::IngressProto ingress = to_ingress_proto(route_dec.ingress_proto);
    const pipeline::EgressProto egress = to_egress_proto(route_dec.egress_proto);
    const bool is_json_post = (req.method == "POST" && !req.body.empty());
    const bool needs_proto_bridge =
        is_json_post &&
        (static_cast<std::uint8_t>(ingress) != static_cast<std::uint8_t>(egress));
    const bool needs_xml_shim =
        is_json_post &&
        (route_dec.tool_mode == policy::UpstreamToolMode::kXmlShim);

    UpstreamTargetSpec up_spec;
    up_spec.host = target_up->host;
    up_spec.port = target_up->port;
    up_spec.use_tls = target_up->tls;
    up_spec.verify_peer_cert = target_up->tls;

    const std::size_t dynamic_doc_cap =
        std::max<std::size_t>(256 * 1024, req.body.size() * 2 + 64 * 1024);

    pipeline::PassThroughHook passthrough_hook;
    std::optional<pipeline::ProtocolBridgeHook> bridge_hook;
    std::optional<pipeline::PromptToolShimHook> shim_hook;
    std::optional<pipeline::OpenAiRequestRewriteHook> rewrite_hook;
    std::optional<ChainedBridgeAndShimHook> chained_hook;

    pipeline::PipelineHook* active_hook = &passthrough_hook;
    if (needs_proto_bridge && needs_xml_shim) {
      bridge_hook.emplace(ingress, egress, override_model, dynamic_doc_cap);
      shim_hook.emplace(
          pipeline::derive_session_tool_nonce(nonce_k0_, nonce_k1_, req.body),
          dynamic_doc_cap,
          /*emit_non_stream_as_sse=*/true,
          rewrite_opts);
      chained_hook.emplace(*bridge_hook, *shim_hook);
      active_hook = &(*chained_hook);
      bridged_requests_.fetch_add(1, std::memory_order_relaxed);
    } else if (needs_proto_bridge) {
      bridge_hook.emplace(ingress, egress, override_model, dynamic_doc_cap);
      active_hook = &(*bridge_hook);
      bridged_requests_.fetch_add(1, std::memory_order_relaxed);
    } else if (needs_xml_shim) {
      shim_hook.emplace(
          pipeline::derive_session_tool_nonce(nonce_k0_, nonce_k1_, req.body),
          dynamic_doc_cap,
          /*emit_non_stream_as_sse=*/false,
          rewrite_opts);
      active_hook = &(*shim_hook);
    } else if (is_json_post &&
               ingress == pipeline::IngressProto::kOpenAiChat &&
               egress == pipeline::EgressProto::kOpenAiChat &&
               rewrite_opts.has_any_rewrite()) {
      rewrite_hook.emplace(rewrite_opts, dynamic_doc_cap);
      active_hook = &(*rewrite_hook);
    }

    const RedactionBridgeConfig rb_cfg = redaction_bridge_config();
    const bool enable_redaction_bridge =
        is_json_post && (rb_cfg.enable_secret_vault || rb_cfg.enable_log_compactor ||
                         rb_cfg.enable_ast_folding);
    std::optional<pipeline::SecretVault> secret_vault;
    std::optional<pipeline::ContextSlimmer> context_slimmer;
    std::optional<RedactionAndSlimmingBridgeHook> redaction_bridge_hook;
    if (enable_redaction_bridge) {
      if (rb_cfg.enable_secret_vault) {
        secret_vault.emplace(session_arena,
                             pipeline::SecretVaultConfig{},
                             secret_detector_engine_.get());
      }
      if (rb_cfg.enable_log_compactor || rb_cfg.enable_ast_folding) {
        pipeline::ContextSlimmingConfig slim_cfg{};
        slim_cfg.enable_log_compactor = rb_cfg.enable_log_compactor;
        slim_cfg.enable_ast_folding = rb_cfg.enable_ast_folding;
        context_slimmer.emplace(slim_cfg);
      }
      redaction_bridge_hook.emplace(
          *active_hook,
          secret_vault.has_value() ? &(*secret_vault) : nullptr,
          context_slimmer.has_value() ? &(*context_slimmer) : nullptr,
          pipeline::HoldBackRestorer::kMaxSseLineBytes);
      active_hook = &(*redaction_bridge_hook);
    }

    const ProxyTransactionStats tx = forward_parsed_http_transaction(
        client_fd,
        req,
        up_spec,
        route_dec.forwarded_target,
        ingress,
        *active_hook,
        worker_pool,
        session_arena,
        chunk_arena,
        io_timeout_ms_);

    if (tx.status_code == 429) {
      if (has_failover_peer_for(*policy_snap, *target_up, prelim_route_binding)) {
        const std::uint32_t effective_cooldown_sec =
            tx.has_retry_after ? tx.retry_after_sec : target_up->cooldown_sec;
        mark_upstream_cooldown(
            target_up->id, effective_cooldown_sec, steady_now_ms());
      }
    }
    if (tx.fail_closed_502_emitted) {
      upstream_502_errors_.fetch_add(1, std::memory_order_relaxed);
    }
    std::uint32_t shimmed_cnt = 0;
    if (tx.ok && shim_hook.has_value() && shim_hook->shimmed_tool_call_count() > 0) {
      shimmed_cnt = shim_hook->shimmed_tool_call_count();
      shimmed_tool_calls_.fetch_add(shimmed_cnt, std::memory_order_relaxed);
    }
    total_ttft_us_.fetch_add(tx.ttft_us, std::memory_order_relaxed);
    total_streamed_bytes_.fetch_add(tx.downstream_body_bytes, std::memory_order_relaxed);

    {
      RedactedTraceEvent ev = make_base_trace();
      ev.allowed = true;
      ev.reject_http_status = 0;
      ev.audit_logged_confidential = route_dec.audit_logged_confidential;
      ev.agent = route_dec.agent;
      ev.ingress_proto = route_dec.ingress_proto;
      ev.egress_proto = route_dec.egress_proto;
      ev.tool_mode = route_dec.tool_mode;
      ev.effective_auth_mode = route_dec.effective_auth_mode;
      ev.strip_client_credentials = route_dec.strip_client_credentials;
      copy_sanitized_target(ev.stripped_subpath, route_dec.stripped_subpath);
      copy_sanitized_target(ev.forwarded_target, route_dec.forwarded_target);
      copy_fixed_sv(ev.upstream_id, target_up->id);
      ev.trust_tier = target_up->trust_tier;
      ev.failed_over = sel.failed_over;
      ev.same_tier_failover = sel.same_tier_failover;
      copy_fixed_sv(ev.failover_from_upstream, sel.failover_from_upstream_id);
      ev.blocked_cross_tier = sel.blocked_cross_tier;
      ev.http_status = tx.status_code;
      if (tx.request_body_modified) {
        if (tx.rewritten_model[0] != '\0') {
          ev.model_out = tx.rewritten_model;
        }
        if (tx.rewritten_effort[0] != '\0') {
          ev.effort_out = tx.rewritten_effort;
        }
      }
      ev.stripped_headers_mask = stripped_mask;
      ev.confidential_rule_kind = route_dec.confidential_rule_kind;
      const auto total_us = static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now() - t_req_start)
              .count());
      ev.gateway_overhead_us =
          (total_us > tx.upstream_wait_us) ? (total_us - tx.upstream_wait_us) : 0ULL;
      ev.ttft_ms = tx.ttft_us / 1000ULL;
      ev.total_ms = total_us / 1000ULL;
      ev.prompt_tokens = tx.prompt_tokens;
      ev.completion_tokens = tx.completion_tokens;
      ev.reasoning_tokens = tx.reasoning_tokens;
      ev.cache_read_tokens = tx.cache_read_tokens;
      ev.total_tokens = tx.total_tokens;
      ev.shimmed_tool_calls = shimmed_cnt;

      if (enable_redaction_bridge && redaction_bridge_hook.has_value()) {
        // Snapshot zero-plaintext slot summaries BEFORE wipe_session() scrubs SessionArena.
        const std::span<const pipeline::SecretSlotSummary> slots_before_wipe =
            secret_vault.has_value() ? secret_vault->slot_summaries()
                                     : std::span<const pipeline::SecretSlotSummary>{};
        const pipeline::RestorerChannelTelemetry restorer_tel =
            redaction_bridge_hook->restorer_telemetry();
        const pipeline::ContextSlimmingReport slim_rep =
            redaction_bridge_hook->slimming_report();

        populate_trace_redaction_summary_zero_heap(
            ev,
            slots_before_wipe,
            restorer_tel,
            pipeline::SecretWipeReceipt{},
            slim_rep,
            0);

        if (secret_vault.has_value()) {
          const pipeline::SecretWipeReceipt wipe_rcpt = secret_vault->wipe_session();
          ev.wipe_receipt.wiped = wipe_rcpt.wiped;
          ev.wipe_receipt.slots_wiped = wipe_rcpt.slots_wiped;
          ev.wipe_receipt.plaintext_bytes_wiped = wipe_rcpt.plaintext_bytes_wiped;
          ev.wipe_receipt.arena_inline_bytes_wiped = wipe_rcpt.arena_inline_bytes_wiped;
          ev.wipe_receipt.spillover_blocks_wiped = wipe_rcpt.spillover_blocks_wiped;
          ev.wipe_receipt.wiped_at_unix_ms =
              wipe_rcpt.wiped ? wall_now_unix_ms() : 0LL;
        }
      }

      (void)emit_trace_event(ev, spsc_worker_idx, use_primary_spsc);
    }

    chunk_arena.reset_chunk();
    session_arena.wipe_and_reset();

    if (!tx.ok || !req.keep_alive) {
      return;
    }
  }
}

bool GatewayServer::emit_spsc_trace_event(RedactedTraceEvent& ev) noexcept {
  return emit_trace_event(ev, std::nullopt, true);
}

bool GatewayServer::emit_trace_event(
    RedactedTraceEvent& ev,
    std::optional<std::size_t> spsc_worker_idx,
    bool use_primary_spsc) noexcept {
  const std::int64_t raw_now_ms = wall_now_unix_ms();
  ev.seq = trace_seq_.fetch_add(1, std::memory_order_relaxed) + 1;
  std::int64_t prev_ts = last_trace_ts_ms_.load(std::memory_order_relaxed);
  std::int64_t monotonic_ts = (raw_now_ms > prev_ts) ? raw_now_ms : prev_ts;
  while (prev_ts < monotonic_ts &&
         !last_trace_ts_ms_.compare_exchange_weak(
             prev_ts,
             monotonic_ts,
             std::memory_order_acq_rel,
             std::memory_order_relaxed)) {
    monotonic_ts = (raw_now_ms > prev_ts) ? raw_now_ms : prev_ts;
  }
  ev.timestamp_unix_ms = monotonic_ts;

  const std::uint64_t sample_idx =
      overhead_sample_seq_.fetch_add(1, std::memory_order_relaxed);
  overhead_samples_[sample_idx & (kOverheadSampleWindow - 1)].store(
      ev.gateway_overhead_us, std::memory_order_relaxed);

  if (!trace_emission_enabled_.load(std::memory_order_acquire)) {
    return false;
  }
  if (spsc_worker_idx.has_value() &&
      worker_spsc_rings_ready_.load(std::memory_order_acquire) &&
      *spsc_worker_idx < worker_spsc_rings_.size() &&
      worker_spsc_rings_[*spsc_worker_idx] != nullptr) {
    return worker_spsc_rings_[*spsc_worker_idx]->try_push(ev);
  }
  if (use_primary_spsc && primary_spsc_queue_ != nullptr) {
    return primary_spsc_queue_->try_push(ev);
  }
  if (trace_queue_ != nullptr) {
    return trace_queue_->try_push(ev);
  }
  return false;
}

bool GatewayServer::pop_trace_event(RedactedTraceEvent& out) noexcept {
  if (worker_spsc_rings_ready_.load(std::memory_order_acquire) &&
      !worker_spsc_rings_.empty()) {
    const std::size_t n = worker_spsc_rings_.size();
    for (std::size_t i = 0; i < n; ++i) {
      const std::size_t idx = (pop_spsc_cursor_ + i) % n;
      if (worker_spsc_rings_[idx] != nullptr &&
          worker_spsc_rings_[idx]->try_pop(out)) {
        pop_spsc_cursor_ = (idx + 1) % n;
        return true;
      }
    }
  }
  if (primary_spsc_queue_ != nullptr && primary_spsc_queue_->try_pop(out)) {
    return true;
  }
  if (trace_queue_ != nullptr && trace_queue_->try_pop(out)) {
    return true;
  }
  return false;
}

std::uint64_t GatewayServer::dropped_trace_count() const noexcept {
  std::uint64_t total = 0;
  if (worker_spsc_rings_ready_.load(std::memory_order_acquire)) {
    for (const auto& ring : worker_spsc_rings_) {
      if (ring != nullptr) {
        total += ring->dropped_count();
      }
    }
  }
  if (primary_spsc_queue_ != nullptr) {
    total += primary_spsc_queue_->dropped_count();
  }
  if (trace_queue_ != nullptr) {
    total += trace_queue_->dropped_count();
  }
  return total;
}

std::uint64_t GatewayServer::gateway_overhead_p99_us() const noexcept {
  const std::uint64_t seen = overhead_sample_seq_.load(std::memory_order_relaxed);
  const std::size_t count = static_cast<std::size_t>(
      std::min<std::uint64_t>(seen, kOverheadSampleWindow));
  if (count == 0) {
    return 0ULL;
  }
  std::array<std::uint64_t, kOverheadSampleWindow> samples{};
  for (std::size_t i = 0; i < count; ++i) {
    samples[i] = overhead_samples_[i].load(std::memory_order_relaxed);
  }
  std::sort(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(count));
  const std::size_t rank = (99u * count + 99u) / 100u;
  const std::size_t idx = (rank > 0) ? (rank - 1u) : 0u;
  return samples[idx];
}

GatewayMetricsSnapshot GatewayServer::metrics_snapshot() const noexcept {
  GatewayMetricsSnapshot s{};
  s.total_requests = total_requests_.load(std::memory_order_relaxed);
  s.protocol_bridged_requests = bridged_requests_.load(std::memory_order_relaxed);
  s.xml_shimmed_tool_calls = shimmed_tool_calls_.load(std::memory_order_relaxed);
  s.policy_blocked_requests = blocked_requests_.load(std::memory_order_relaxed);
  s.policy_audited_requests = policy_audited_requests_.load(std::memory_order_relaxed);
  s.kill_switch_rejected_requests =
      kill_switch_rejected_requests_.load(std::memory_order_relaxed);
  s.failover_requests = failover_requests_.load(std::memory_order_relaxed);
  s.upstream_502_errors = upstream_502_errors_.load(std::memory_order_relaxed);
  s.total_ttft_us = total_ttft_us_.load(std::memory_order_relaxed);
  s.total_streamed_bytes = total_streamed_bytes_.load(std::memory_order_relaxed);
  s.gateway_overhead_p99_us = gateway_overhead_p99_us();
  s.dropped_trace_count = dropped_trace_count();
  return s;
}

}  // namespace lexweir::net
