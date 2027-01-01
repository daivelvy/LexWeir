#include "cli/control_plane_ipc.hpp"

#include "audit/audit_chain.hpp"
#include "core/secure_zero.hpp"
#include "net/http_message.hpp"
#include "net/upstream_pool.hpp"

#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <simdjson.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace lexweir::cli {
namespace {

static constexpr std::size_t kMaxIpcFrameBytes = 2 * 1024 * 1024;
static constexpr std::size_t kIpcWorkerCount = 4;
static constexpr std::size_t kMaxPendingIpcConnections = 64;

// Compile-time enum parity between L2 audit::AuditVerifyFailure and L1B DTO.
static_assert(static_cast<std::uint8_t>(audit::AuditVerifyFailure::kOk) ==
              static_cast<std::uint8_t>(policy::AuditChainVerifyStatus::kOk));
static_assert(static_cast<std::uint8_t>(audit::AuditVerifyFailure::kInvalidKey) ==
              static_cast<std::uint8_t>(policy::AuditChainVerifyStatus::kInvalidKey));
static_assert(static_cast<std::uint8_t>(audit::AuditVerifyFailure::kMalformedJson) ==
              static_cast<std::uint8_t>(policy::AuditChainVerifyStatus::kMalformedJson));
static_assert(static_cast<std::uint8_t>(audit::AuditVerifyFailure::kInvalidField) ==
              static_cast<std::uint8_t>(policy::AuditChainVerifyStatus::kInvalidField));
static_assert(
    static_cast<std::uint8_t>(audit::AuditVerifyFailure::kNonCanonicalFormat) ==
    static_cast<std::uint8_t>(policy::AuditChainVerifyStatus::kNonCanonicalFormat));
static_assert(
    static_cast<std::uint8_t>(audit::AuditVerifyFailure::kPrevHmacMismatch) ==
    static_cast<std::uint8_t>(policy::AuditChainVerifyStatus::kPrevHmacMismatch));
static_assert(
    static_cast<std::uint8_t>(audit::AuditVerifyFailure::kSequenceMismatch) ==
    static_cast<std::uint8_t>(policy::AuditChainVerifyStatus::kSequenceMismatch));
static_assert(static_cast<std::uint8_t>(audit::AuditVerifyFailure::kHmacMismatch) ==
              static_cast<std::uint8_t>(policy::AuditChainVerifyStatus::kHmacMismatch));

template <std::size_t N>
struct ScopedArrayScrub {
  std::array<char, N>& arr;
  ~ScopedArrayScrub() noexcept { core::secure_zero(arr.data(), arr.size()); }
};

template <std::size_t N>
[[nodiscard]] std::string fixed_array_to_string(
    const std::array<char, N>& buf) {
  const std::size_t len = ::strnlen(buf.data(), buf.size());
  return std::string(buf.data(), len);
}

[[nodiscard]] policy::TrafficTraceSummary trace_event_to_summary(
    const net::RedactedTraceEvent& ev) {
  policy::TrafficTraceSummary s{};
  s.seq = ev.seq;
  s.timestamp_unix_ms = ev.timestamp_unix_ms;
  s.policy_rev = ev.policy_rev;
  s.allowed = ev.allowed;
  s.reject_http_status = ev.reject_http_status;
  s.reject_code = fixed_array_to_string(ev.reject_code);
  s.audit_logged_confidential = ev.audit_logged_confidential;
  s.agent = ev.agent;
  s.ingress_proto = ev.ingress_proto;
  s.egress_proto = ev.egress_proto;
  s.tool_mode = ev.tool_mode;
  s.effective_auth_mode = ev.effective_auth_mode;
  s.strip_client_credentials = ev.strip_client_credentials;
  s.stripped_subpath = fixed_array_to_string(ev.stripped_subpath);
  s.forwarded_target = fixed_array_to_string(ev.forwarded_target);
  s.upstream_id = fixed_array_to_string(ev.upstream_id);
  s.trust_tier = ev.trust_tier;
  s.failed_over = ev.failed_over;
  s.same_tier_failover = ev.same_tier_failover;
  s.failover_from_upstream = fixed_array_to_string(ev.failover_from_upstream);
  s.blocked_cross_tier = ev.blocked_cross_tier;
  s.http_status = ev.http_status;
  s.model_in = fixed_array_to_string(ev.model_in);
  s.model_out = fixed_array_to_string(ev.model_out);
  s.effort_in = fixed_array_to_string(ev.effort_in);
  s.effort_out = fixed_array_to_string(ev.effort_out);
  if ((ev.stripped_headers_mask & net::kStrippedHeaderAuthorization) != 0u) {
    s.stripped_headers.emplace_back("Authorization");
  }
  if ((ev.stripped_headers_mask & net::kStrippedHeaderXApiKey) != 0u) {
    s.stripped_headers.emplace_back("x-api-key");
  }
  if ((ev.stripped_headers_mask & net::kStrippedHeaderXGoogApiKey) != 0u) {
    s.stripped_headers.emplace_back("x-goog-api-key");
  }
  if ((ev.stripped_headers_mask & net::kStrippedHeaderAnthropicBeta) != 0u) {
    s.stripped_headers.emplace_back("anthropic-beta");
  }
  if ((ev.stripped_headers_mask & net::kStrippedHeaderAnthropicVersion) != 0u) {
    s.stripped_headers.emplace_back("anthropic-version");
  }
  s.confidential_rule_kind = ev.confidential_rule_kind;
  s.synthetic_self_test = ev.synthetic_self_test;
  s.gateway_overhead_us = ev.gateway_overhead_us;
  s.ttft_ms = ev.ttft_ms;
  s.total_ms = ev.total_ms;
  s.prompt_tokens = ev.prompt_tokens;
  s.completion_tokens = ev.completion_tokens;
  s.reasoning_tokens = ev.reasoning_tokens;
  s.cache_read_tokens = ev.cache_read_tokens;
  s.total_tokens = ev.total_tokens;
  s.system_bytes = ev.system_bytes;
  s.tools_bytes = ev.tools_bytes;
  s.history_bytes = ev.history_bytes;
  s.current_turn_bytes = ev.current_turn_bytes;
  s.shimmed_tool_calls = ev.shimmed_tool_calls;

  // Lossless MVP 1.2 zero-plaintext redaction, restoration, wipe & slimming summaries.
  const std::size_t slot_n = std::min<std::size_t>(
      ev.vault_slots_count, net::kMaxInlineVaultSlotsPerTrace);
  s.vault_slots.reserve(slot_n);
  for (std::size_t i = 0; i < slot_n; ++i) {
    const auto& src = ev.vault_slots[i];
    policy::VaultSlotSummary dst{};
    const std::size_t sid_len =
        std::min<std::size_t>(src.slot_id_len, src.slot_id.size());
    dst.slot_id.assign(src.slot_id.data(), sid_len);
    dst.detector_kind = src.detector_kind;
    dst.charset_class = src.charset_class;
    dst.shannon_entropy = src.shannon_entropy;
    const std::size_t mlen =
        std::min<std::size_t>(src.masked_preview_len, src.masked_preview.size());
    dst.masked_preview.assign(src.masked_preview.data(), mlen);
    dst.original_byte_len = src.original_byte_len;
    dst.occurrences = src.occurrences;
    s.vault_slots.push_back(std::move(dst));
  }
  s.vault_slots_total = ev.vault_slots_total;
  s.vault_slots_truncated = ev.vault_slots_truncated;

  s.restorer_stats.total_restored = ev.restorer_stats.total_restored;
  s.restorer_stats.anthropic_text_delta_restored =
      ev.restorer_stats.anthropic_text_delta_restored;
  s.restorer_stats.anthropic_input_json_delta_restored =
      ev.restorer_stats.anthropic_input_json_delta_restored;
  s.restorer_stats.openai_delta_content_restored =
      ev.restorer_stats.openai_delta_content_restored;
  s.restorer_stats.openai_function_arguments_restored =
      ev.restorer_stats.openai_function_arguments_restored;
  s.restorer_stats.unknown_placeholders_passthrough =
      ev.restorer_stats.unknown_placeholders_passthrough;
  s.restorer_stats.holdback_flushes = ev.restorer_stats.holdback_flushes;
  s.restorer_stats.max_hold_bytes_observed = ev.restorer_stats.max_hold_bytes_observed;

  s.wipe_receipt.wiped = ev.wipe_receipt.wiped;
  s.wipe_receipt.slots_wiped = ev.wipe_receipt.slots_wiped;
  s.wipe_receipt.plaintext_bytes_wiped = ev.wipe_receipt.plaintext_bytes_wiped;
  s.wipe_receipt.arena_inline_bytes_wiped = ev.wipe_receipt.arena_inline_bytes_wiped;
  s.wipe_receipt.spillover_blocks_wiped = ev.wipe_receipt.spillover_blocks_wiped;
  s.wipe_receipt.wiped_at_unix_ms = ev.wipe_receipt.wiped_at_unix_ms;

  s.slimming_summary.tokens_before_estimate = ev.slimming_summary.tokens_before_estimate;
  s.slimming_summary.tokens_after_estimate = ev.slimming_summary.tokens_after_estimate;
  s.slimming_summary.tokens_saved_log_compactor =
      ev.slimming_summary.tokens_saved_log_compactor;
  s.slimming_summary.tokens_saved_ast_folding =
      ev.slimming_summary.tokens_saved_ast_folding;
  s.slimming_summary.log_lines_compacted = ev.slimming_summary.log_lines_compacted;
  s.slimming_summary.ast_functions_folded = ev.slimming_summary.ast_functions_folded;
  s.slimming_summary.log_compactor_applied = ev.slimming_summary.log_compactor_applied;
  s.slimming_summary.ast_folding_applied = ev.slimming_summary.ast_folding_applied;
  s.slimming_summary.failed_open = ev.slimming_summary.failed_open;
  s.slimming_summary.fallback_reason = ev.slimming_summary.fallback_reason;
  return s;
}

void append_bps_as_pct_decimal(std::string& out, std::uint32_t bps) {
  char buf[24]{};
  std::snprintf(buf, sizeof(buf), "%u.%02u", bps / 100u, bps % 100u);
  out.append(buf);
}

void append_prompt_composition_json(
    std::string& out,
    const policy::PromptCompositionBreakdown& c) {
  out.append("{\"system_bytes\":");
  out.append(std::to_string(c.system_bytes));
  out.append(",\"tools_bytes\":");
  out.append(std::to_string(c.tools_bytes));
  out.append(",\"history_bytes\":");
  out.append(std::to_string(c.history_bytes));
  out.append(",\"current_turn_bytes\":");
  out.append(std::to_string(c.current_turn_bytes));
  out.append(",\"system_tokens\":");
  out.append(std::to_string(c.system_tokens));
  out.append(",\"tools_tokens\":");
  out.append(std::to_string(c.tools_tokens));
  out.append(",\"history_tokens\":");
  out.append(std::to_string(c.history_tokens));
  out.append(",\"current_turn_tokens\":");
  out.append(std::to_string(c.current_turn_tokens));
  out.append(",\"system_pct_bps\":");
  out.append(std::to_string(c.system_pct_bps));
  out.append(",\"tools_pct_bps\":");
  out.append(std::to_string(c.tools_pct_bps));
  out.append(",\"history_pct_bps\":");
  out.append(std::to_string(c.history_pct_bps));
  out.append(",\"current_turn_pct_bps\":");
  out.append(std::to_string(c.current_turn_pct_bps));
  out.append(",\"system_pct\":");
  append_bps_as_pct_decimal(out, c.system_pct_bps);
  out.append(",\"tools_pct\":");
  append_bps_as_pct_decimal(out, c.tools_pct_bps);
  out.append(",\"history_pct\":");
  append_bps_as_pct_decimal(out, c.history_pct_bps);
  out.append(",\"current_turn_pct\":");
  append_bps_as_pct_decimal(out, c.current_turn_pct_bps);
  out.push_back('}');
}

[[nodiscard]] bool parse_traffic_status_filter_str(
    std::string_view sv,
    policy::TrafficStatusFilter& out) noexcept {
  if (sv.empty() || sv == "all") {
    out = policy::TrafficStatusFilter::kAll;
    return true;
  }
  if (sv == "blocked") {
    out = policy::TrafficStatusFilter::kBlocked;
    return true;
  }
  if (sv == "failover_429" || sv == "failover" || sv == "429") {
    out = policy::TrafficStatusFilter::kFailover429;
    return true;
  }
  if (sv == "confidential") {
    out = policy::TrafficStatusFilter::kConfidential;
    return true;
  }
  if (sv == "slow") {
    out = policy::TrafficStatusFilter::kSlow;
    return true;
  }
  return false;
}

[[nodiscard]] bool parse_metrics_window_str(
    std::string_view sv,
    policy::MetricsTimeWindow& out) noexcept {
  if (sv.empty() || sv == "24h") {
    out = policy::MetricsTimeWindow::kLast24Hours;
    return true;
  }
  if (sv == "7d") {
    out = policy::MetricsTimeWindow::kLast7Days;
    return true;
  }
  if (sv == "30d") {
    out = policy::MetricsTimeWindow::kLast30Days;
    return true;
  }
  return false;
}

[[nodiscard]] bool parse_metrics_group_by_str(
    std::string_view sv,
    policy::MetricsGroupBy& out) noexcept {
  if (sv.empty() || sv == "tier") {
    out = policy::MetricsGroupBy::kTier;
    return true;
  }
  if (sv == "agent") {
    out = policy::MetricsGroupBy::kAgent;
    return true;
  }
  if (sv == "upstream") {
    out = policy::MetricsGroupBy::kUpstream;
    return true;
  }
  return false;
}

[[nodiscard]] constexpr std::string_view route_agent_label(
    policy::AgentId id) noexcept {
  if (id == policy::AgentId::kOpenAiGeneric) {
    return "default";
  }
  return policy::agent_id_label(id);
}

void json_append_escaped(std::string& out, std::string_view sv) {
  out.push_back('"');
  for (unsigned char ch : sv) {
    switch (ch) {
      case '"':
        out.append("\\\"");
        break;
      case '\\':
        out.append("\\\\");
        break;
      case '\b':
        out.append("\\b");
        break;
      case '\f':
        out.append("\\f");
        break;
      case '\n':
        out.append("\\n");
        break;
      case '\r':
        out.append("\\r");
        break;
      case '\t':
        out.append("\\t");
        break;
      default:
        if (ch < 0x20) {
          char esc[8]{};
          std::snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(ch));
          out.append(esc);
        } else {
          out.push_back(static_cast<char>(ch));
        }
        break;
    }
  }
  out.push_back('"');
}

[[nodiscard]] std::string generate_token_hex(std::size_t num_bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::vector<unsigned char> buf(num_bytes, 0);
  if (RAND_bytes(buf.data(), static_cast<int>(buf.size())) != 1) {
    core::secure_zero(buf.data(), buf.size());
    return {};
  }
  std::string out;
  out.reserve(num_bytes * 2);
  for (unsigned char b : buf) {
    out.push_back(kHex[(b >> 4) & 0x0Fu]);
    out.push_back(kHex[b & 0x0Fu]);
  }
  core::secure_zero(buf.data(), buf.size());
  return out;
}

[[nodiscard]] bool ensure_secure_dir_0700(const std::filesystem::path& dir,
                                          std::string& error_out) {
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) {
    error_out = "cannot create directory '" + dir.string() + "': " + ec.message();
    return false;
  }
  struct stat st {};
  if (::lstat(dir.c_str(), &st) != 0) {
    error_out = "lstat failed on '" + dir.string() + "': " + std::strerror(errno);
    return false;
  }
  if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
    error_out = "directory '" + dir.string() + "' must not be a symlink";
    return false;
  }
  if (st.st_uid != ::geteuid()) {
    error_out = "directory '" + dir.string() + "' is not owned by current user";
    return false;
  }
  (void)::chmod(dir.c_str(), 0700);
  return true;
}

[[nodiscard]] bool write_atomic_0600_file(const std::string& dest_path,
                                          std::string_view content,
                                          std::string& error_out) {
  const std::filesystem::path p(dest_path);
  if (p.has_parent_path() &&
      !ensure_secure_dir_0700(p.parent_path(), error_out)) {
    return false;
  }
  const std::string suffix = generate_token_hex(8);
  if (suffix.empty()) {
    error_out = "CSPRNG failed generating temp suffix";
    return false;
  }
  const std::string tmp_path = dest_path + ".tmp." + suffix;
  const int fd = ::open(
      tmp_path.c_str(),
      O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
      0600);
  if (fd < 0) {
    error_out = "failed opening exclusive temp file '" + tmp_path +
                "': " + std::strerror(errno);
    return false;
  }
  (void)::fchmod(fd, 0600);
  std::size_t off = 0;
  while (off < content.size()) {
    const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      error_out = "write failed on '" + tmp_path + "': " + std::strerror(errno);
      (void)::close(fd);
      (void)::unlink(tmp_path.c_str());
      return false;
    }
    off += static_cast<std::size_t>(n);
  }
  (void)::fsync(fd);
  (void)::close(fd);

  struct stat dst_st {};
  if (::lstat(dest_path.c_str(), &dst_st) == 0 && S_ISLNK(dst_st.st_mode)) {
    (void)::unlink(tmp_path.c_str());
    error_out = "refusing to overwrite symlink '" + dest_path + "'";
    return false;
  }
  if (::rename(tmp_path.c_str(), dest_path.c_str()) != 0) {
    error_out = "rename failed '" + tmp_path + "' -> '" + dest_path +
                "': " + std::strerror(errno);
    (void)::unlink(tmp_path.c_str());
    return false;
  }
  return true;
}

[[nodiscard]] bool os_resolve_peer_uid(int client_fd, uid_t& uid_out) noexcept {
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  uid_t euid = 0;
  gid_t egid = 0;
  if (::getpeereid(client_fd, &euid, &egid) != 0) {
    return false;
  }
  uid_out = euid;
  return true;
#elif defined(__linux__)
  struct ucred cred {};
  socklen_t len = sizeof(cred);
  if (::getsockopt(client_fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0 ||
      len != sizeof(cred)) {
    return false;
  }
  uid_out = cred.uid;
  return true;
#else
  (void)client_fd;
  (void)uid_out;
  return false;
#endif
}

[[nodiscard]] bool read_line_with_timeout(
    int fd,
    int timeout_ms,
    std::string& line_out,
    const std::atomic<bool>* stop_flag = nullptr) {
  if (!line_out.empty()) {
    core::secure_zero(line_out.data(), line_out.size());
    line_out.clear();
  }
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  std::array<char, 4096> buf{};
  ScopedArrayScrub<4096> buf_scrub{buf};

  auto fail_scrub = [&]() noexcept -> bool {
    if (!line_out.empty()) {
      core::secure_zero(line_out.data(), line_out.size());
      line_out.clear();
    }
    return false;
  };

  for (;;) {
    if (stop_flag != nullptr && stop_flag->load(std::memory_order_acquire)) {
      return fail_scrub();
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      return fail_scrub();
    }
    const int rem_ms = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
    const int poll_ms = (stop_flag != nullptr) ? std::min(std::max(1, rem_ms), 50)
                                               : std::max(1, rem_ms);
    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const int pr = ::poll(&pfd, 1, poll_ms);
    if (pr < 0) {
      if (errno == EINTR) {
        continue;
      }
      return fail_scrub();
    }
    if (pr == 0) {
      if (stop_flag != nullptr && std::chrono::steady_clock::now() < deadline) {
        continue;
      }
      return fail_scrub();
    }
    const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
        continue;
      }
      return fail_scrub();
    }
    if (n == 0) {
      return !line_out.empty();
    }
    for (ssize_t i = 0; i < n; ++i) {
      if (buf[static_cast<std::size_t>(i)] == '\n') {
        return true;
      }
      line_out.push_back(buf[static_cast<std::size_t>(i)]);
      if (line_out.size() > kMaxIpcFrameBytes) {
        return fail_scrub();
      }
    }
  }
}

[[nodiscard]] bool write_frame_with_timeout(int fd,
                                            std::string_view payload,
                                            int timeout_ms) {
  ScrubbedSecret framed;
  framed.value.reserve(payload.size() + 1);
  framed.value.append(payload);
  framed.value.push_back('\n');
  const auto span =
      std::as_bytes(std::span<const char>(framed.value.data(), framed.value.size()));
  return net::write_all_raw_fd(fd, span, timeout_ms) == net::StreamIoStatus::kOk;
}

[[nodiscard]] std::string make_error_response(policy::ControlPlaneErrorCode code,
                                              std::string_view message,
                                              std::uint64_t active_rev = 0) {
  std::string out;
  out.reserve(160 + message.size());
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":false,\"error_code\":");
  json_append_escaped(out, policy::control_plane_error_label(code));
  out.append(",\"error_message\":");
  json_append_escaped(out, message);
  out.append(",\"active_rev\":");
  out.append(std::to_string(active_rev));
  out.push_back('}');
  return out;
}

[[nodiscard]] std::string make_unsupported_capability_response(
    policy::ControlPlaneOp op,
    std::uint64_t supported_mask,
    std::uint64_t active_rev) {
  const std::string_view op_label = policy::control_plane_op_label(op);
  const std::uint64_t req_bit = policy::required_capability_for_op(op);
  const std::string msg =
      "operation '" + std::string(op_label) +
      "' is not supported by this server's supported_capabilities_mask";
  std::string out;
  out.reserve(256 + msg.size());
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":false,\"error_code\":");
  json_append_escaped(
      out,
      policy::control_plane_error_label(
          policy::ControlPlaneErrorCode::kUnsupportedCapability));
  out.append(",\"error_message\":");
  json_append_escaped(out, msg);
  out.append(",\"active_rev\":");
  out.append(std::to_string(active_rev));
  out.append(",\"op\":");
  json_append_escaped(out, op_label);
  out.append(",\"supported_capabilities_mask\":");
  out.append(std::to_string(supported_mask));
  out.append(",\"required_capability_bit\":");
  out.append(std::to_string(req_bit));
  out.push_back('}');
  return out;
}

[[nodiscard]] policy::ControlPlaneErrorCode classify_policy_error(
    std::string_view err_msg) noexcept {
  if (err_msg.find("unknown upstream") != std::string_view::npos ||
      err_msg.find("default_upstream") != std::string_view::npos ||
      err_msg.find("reference") != std::string_view::npos) {
    return policy::ControlPlaneErrorCode::kPolicyReferenceError;
  }
  if (err_msg.find("revision_conflict") != std::string_view::npos) {
    return policy::ControlPlaneErrorCode::kRevisionConflict;
  }
  if (err_msg.find("allowed_tiers") != std::string_view::npos ||
      err_msg.find("trust_tier") != std::string_view::npos ||
      err_msg.find("confidential_min_tier") != std::string_view::npos ||
      err_msg.find("port") != std::string_view::npos) {
    return policy::ControlPlaneErrorCode::kPolicyConstraintViolation;
  }
  return policy::ControlPlaneErrorCode::kPolicySyntaxError;
}

[[nodiscard]] policy::AgentId parse_agent_name(std::string_view name) noexcept {
  std::string lower;
  lower.reserve(name.size());
  for (unsigned char c : name) {
    lower.push_back(static_cast<char>(std::tolower(c)));
  }
  if (lower == "zcode") {
    return policy::AgentId::kZCode;
  }
  if (lower == "claude" || lower == "claude_code" || lower == "claudecode") {
    return policy::AgentId::kClaudeCode;
  }
  if (lower == "codex" || lower == "codex_cli") {
    return policy::AgentId::kCodexCli;
  }
  if (lower == "gemini" || lower == "gemini_cli") {
    return policy::AgentId::kGeminiCli;
  }
  return policy::AgentId::kUnknown;
}

[[nodiscard]] std::vector<policy::FieldPermissionDescriptor>
build_personal_field_permissions() {
  return {
      {"listen.port", policy::FieldPermissionLevel::kEditable, "1..65535 (loopback only)", "", ""},
      {"no_cross_tier_failover", policy::FieldPermissionLevel::kEditable, "boolean (recommended true)", "", ""},
      {"audit_only", policy::FieldPermissionLevel::kEditable, "boolean", "", ""},
      {"upstreams", policy::FieldPermissionLevel::kEditable, "4-tier trust_tier pool", "", ""},
      {"routes", policy::FieldPermissionLevel::kEditable, "agent route bindings", "", ""},
  };
}

void append_field_permissions_json(
    std::string& out,
    const std::vector<policy::FieldPermissionDescriptor>& perms) {
  out.push_back('[');
  for (std::size_t i = 0; i < perms.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    const auto& p = perms[i];
    out.append("{\"field_path\":");
    json_append_escaped(out, p.field_path);
    out.append(",\"level\":");
    json_append_escaped(out, policy::field_permission_label(p.level));
    out.append(",\"constraint_summary\":");
    json_append_escaped(out, p.constraint_summary);
    out.append(",\"locked_by\":");
    json_append_escaped(out, p.locked_by);
    out.append(",\"reason\":");
    json_append_escaped(out, p.reason);
    out.push_back('}');
  }
  out.push_back(']');
}

struct SingleProbeOutcome {
  bool connected{false};
  std::uint16_t http_status{0};
  std::string detail;
};

[[nodiscard]] SingleProbeOutcome execute_zero_token_http_probe(
    net::UpstreamPool& pool,
    const policy::UpstreamEndpointPolicy& upstream,
    std::string_view probe_path,
    int timeout_ms,
    const std::atomic<bool>* stop_flag = nullptr) {
  SingleProbeOutcome res;
  if (stop_flag != nullptr && stop_flag->load(std::memory_order_acquire)) {
    res.detail = "probe aborted on server shutdown";
    return res;
  }
  net::UpstreamTargetSpec spec;
  spec.host = upstream.host;
  spec.port = upstream.port;
  spec.use_tls = upstream.tls;
  spec.verify_peer_cert = true;

  auto acq = pool.acquire(spec, timeout_ms);
  if (!acq.conn.valid()) {
    res.detail = acq.error_reason.empty() ? "upstream dial failed" : acq.error_reason;
    return res;
  }

  ScrubbedSecret req;
  req.value.reserve(192 + probe_path.size() + upstream.host.size() +
                    upstream.upstream_bearer_token.size());
  req.value.append("GET ");
  req.value.append(probe_path);
  req.value.append(" HTTP/1.1\r\nHost: ");
  req.value.append(upstream.host);
  req.value.push_back(':');
  req.value.append(std::to_string(upstream.port));
  req.value.append(
      "\r\nUser-Agent: lexweird-probe/0.1\r\nAccept: application/json\r\nConnection: close\r\n");
  if (!upstream.upstream_bearer_token.empty()) {
    req.value.append("Authorization: Bearer ");
    req.value.append(upstream.upstream_bearer_token);
    req.value.append("\r\n");
  }
  req.value.append("\r\n");

  const auto req_bytes =
      std::as_bytes(std::span<const char>(req.value.data(), req.value.size()));
  const auto wst = acq.conn.write_all(req_bytes, timeout_ms);
  req.wipe();
  if (wst != net::StreamIoStatus::kOk) {
    res.detail = "failed sending lightweight probe request";
    return res;
  }

  net::HttpResponseStreamParser parser;
  std::array<std::byte, 4096> buf{};
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

  for (;;) {
    if (stop_flag != nullptr && stop_flag->load(std::memory_order_acquire)) {
      res.detail = "probe aborted on server shutdown";
      return res;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      res.detail = "probe response timeout";
      return res;
    }
    const int rem_ms = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
    const int slice_ms = (stop_flag != nullptr) ? std::min(std::max(1, rem_ms), 100)
                                                : std::max(1, rem_ms);
    const auto rr = acq.conn.read_some(buf, slice_ms);
    if (rr.bytes_transferred > 0) {
      if (!parser.feed(std::span<const std::byte>(buf.data(), rr.bytes_transferred))) {
        res.detail = "malformed HTTP response from upstream probe";
        return res;
      }
      if (parser.headers_complete()) {
        res.connected = true;
        res.http_status = parser.status_code();
        res.detail = std::string("GET ") + std::string(probe_path) +
                     " -> HTTP " + std::to_string(res.http_status);
        return res;
      }
    }
    if (rr.status == net::StreamIoStatus::kEof) {
      if (parser.headers_complete()) {
        res.connected = true;
        res.http_status = parser.status_code();
        res.detail = std::string("GET ") + std::string(probe_path) +
                     " -> HTTP " + std::to_string(res.http_status);
        return res;
      }
      res.detail = "upstream closed connection before HTTP status headers";
      return res;
    }
    if (rr.status == net::StreamIoStatus::kTimeout) {
      if (stop_flag != nullptr && stop_flag->load(std::memory_order_acquire)) {
        res.detail = "probe aborted on server shutdown";
        return res;
      }
      if (std::chrono::steady_clock::now() < deadline) {
        continue;
      }
      res.detail = "probe read timeout";
      return res;
    }
    if (rr.status != net::StreamIoStatus::kOk) {
      res.detail = "upstream peer read error";
      return res;
    }
  }
}

[[nodiscard]] bool read_optional_regular_file(const std::string& path,
                                              bool& existed_out,
                                              std::string& content_out) {
  existed_out = false;
  content_out.clear();
  struct stat st {};
  if (::lstat(path.c_str(), &st) != 0) {
    return errno == ENOENT;
  }
  if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
    return false;
  }
  const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    return false;
  }
  std::array<char, 4096> buf{};
  for (;;) {
    const ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      (void)::close(fd);
      return false;
    }
    if (n == 0) {
      break;
    }
    content_out.append(buf.data(), static_cast<std::size_t>(n));
    if (content_out.size() > kMaxIpcFrameBytes) {
      (void)::close(fd);
      return false;
    }
  }
  (void)::close(fd);
  existed_out = true;
  return true;
}

}  // namespace

std::string resolve_default_control_socket_path() {
  return (std::filesystem::path(resolve_lexweir_data_dir()) / "ctl.sock").string();
}

std::string resolve_default_control_token_file_path(
    std::string_view control_sock_path) {
  const std::filesystem::path sock_p =
      control_sock_path.empty()
          ? std::filesystem::path(resolve_default_control_socket_path())
          : std::filesystem::path(control_sock_path);
  if (sock_p.has_parent_path()) {
    return (sock_p.parent_path() / "ctl.token").string();
  }
  return (std::filesystem::path(resolve_lexweir_data_dir()) / "ctl.token").string();
}

ControlPlaneIpcServer::ControlPlaneIpcServer(
    ControlPlaneStore& store,
    policy::RcuGatewayPolicyManager& policy_mgr,
    net::GatewayServer* gateway_server,
    policy::RcuGatewayPolicyManager::PostParseBinder policy_binder,
    net::UpstreamPool::DialCallback probe_dialer)
    : store_(store),
      policy_mgr_(policy_mgr),
      gateway_server_(gateway_server),
      policy_binder_(std::move(policy_binder)),
      probe_dialer_(std::move(probe_dialer)) {}

ControlPlaneIpcServer::~ControlPlaneIpcServer() { stop(); }

void ControlPlaneIpcServer::set_peer_uid_resolver_for_test(PeerUidResolver resolver) {
  std::lock_guard<std::mutex> lock(state_mu_);
  peer_uid_resolver_ = std::move(resolver);
}

void ControlPlaneIpcServer::set_sighup_notifier_for_test(SighupNotifier notifier) {
  std::lock_guard<std::mutex> lock(state_mu_);
  sighup_notifier_ = std::move(notifier);
}

bool ControlPlaneIpcServer::start(const ControlPlaneEndpointConfig& config,
                                  std::string& error_out) {
  if (running_.load(std::memory_order_acquire)) {
    error_out = "ControlPlaneIpcServer is already running";
    return false;
  }

  config_ = config;
  if (config_.transport == ControlPlaneTransportKind::kWindowsNamedPipe) {
    error_out =
        "Windows Named Pipe transport adapter is reserved for Windows builds; "
        "use kUnixDomainSocket on POSIX hosts";
    return false;
  }

  if (config_.endpoint_path.empty()) {
    config_.endpoint_path = resolve_default_control_socket_path();
  }
  if (!config_.override_expected_uid) {
    config_.expected_uid = ::geteuid();
  }
  if (config_.io_timeout_ms <= 0) {
    config_.io_timeout_ms = 5000;
  }

  const std::filesystem::path sock_path(config_.endpoint_path);
  if (sock_path.has_parent_path() &&
      !ensure_secure_dir_0700(sock_path.parent_path(), error_out)) {
    return false;
  }

  struct sockaddr_un addr {};
  if (config_.endpoint_path.size() >= sizeof(addr.sun_path)) {
    error_out = "UDS path exceeds sockaddr_un::sun_path limit: '" +
                config_.endpoint_path + "'";
    return false;
  }

  struct stat existing_st {};
  if (::lstat(config_.endpoint_path.c_str(), &existing_st) == 0) {
    if (!S_ISSOCK(existing_st.st_mode)) {
      error_out = "refusing to remove non-socket file at '" +
                  config_.endpoint_path + "'";
      return false;
    }
    if (::unlink(config_.endpoint_path.c_str()) != 0) {
      error_out = "failed unlinking stale socket '" + config_.endpoint_path +
                  "': " + std::strerror(errno);
      return false;
    }
  }

  ScrubbedSecret fresh_token(generate_token_hex(32));
  if (fresh_token.value.empty()) {
    error_out = "CSPRNG failed generating IPC session token";
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(state_mu_);
    session_token_.wipe();
    session_token_.value = fresh_token.value;
  }

  if (!config_.token_file_path.empty()) {
    ScrubbedSecret token_line;
    token_line.value.reserve(fresh_token.value.size() + 1);
    token_line.value.append(fresh_token.value);
    token_line.value.push_back('\n');
    if (!write_atomic_0600_file(config_.token_file_path, token_line.value, error_out)) {
      std::lock_guard<std::mutex> lock(state_mu_);
      session_token_.wipe();
      return false;
    }
  }
  fresh_token.wipe();

  auto cleanup_start_failure = [&]() noexcept {
    if (!config_.token_file_path.empty()) {
      struct stat st {};
      if (::lstat(config_.token_file_path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
        (void)::unlink(config_.token_file_path.c_str());
      }
    }
    std::lock_guard<std::mutex> lock(state_mu_);
    session_token_.wipe();
  };

  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) {
    error_out = std::string("socket(AF_UNIX) failed: ") + std::strerror(errno);
    cleanup_start_failure();
    return false;
  }
  (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
  net::configure_stream_fd_nonblocking_nosigpipe(fd);

  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, config_.endpoint_path.data(), config_.endpoint_path.size());
  addr.sun_path[config_.endpoint_path.size()] = '\0';

  if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
    error_out = "bind(AF_UNIX, '" + config_.endpoint_path +
                "') failed: " + std::strerror(errno);
    (void)::close(fd);
    cleanup_start_failure();
    return false;
  }
  (void)::chmod(config_.endpoint_path.c_str(), 0600);

  if (::listen(fd, 32) != 0) {
    error_out = std::string("listen(AF_UNIX) failed: ") + std::strerror(errno);
    (void)::close(fd);
    (void)::unlink(config_.endpoint_path.c_str());
    cleanup_start_failure();
    return false;
  }

  stop_requested_.store(false, std::memory_order_release);
  listen_fd_.store(fd, std::memory_order_release);
  running_.store(true, std::memory_order_release);
  if (gateway_server_ != nullptr) {
    gateway_server_->set_trace_emission_enabled(true);
    trace_writer_thread_ = std::thread([this]() { trace_writer_loop(); });
  }
  workers_.clear();
  workers_.reserve(kIpcWorkerCount);
  for (std::size_t i = 0; i < kIpcWorkerCount; ++i) {
    workers_.emplace_back([this]() { worker_loop(); });
  }
  accept_thread_ = std::thread([this]() { accept_loop(); });
  return true;
}

void ControlPlaneIpcServer::stop() noexcept {
  stop_requested_.store(true, std::memory_order_release);
  trace_stop_cv_.notify_all();
  const int fd = listen_fd_.load(std::memory_order_acquire);
  if (fd >= 0) {
    (void)::shutdown(fd, SHUT_RDWR);
  }
  if (accept_thread_.joinable()) {
    accept_thread_.join();
  }
  {
    std::lock_guard<std::mutex> qlock(queue_mu_);
    while (!pending_fds_.empty()) {
      const int cfd = pending_fds_.front();
      pending_fds_.pop_front();
      (void)::close(cfd);
    }
    for (int active_fd : active_client_fds_) {
      (void)::shutdown(active_fd, SHUT_RDWR);
    }
  }
  queue_cv_.notify_all();
  for (auto& w : workers_) {
    if (w.joinable()) {
      w.join();
    }
  }
  workers_.clear();
  if (trace_writer_thread_.joinable()) {
    trace_writer_thread_.join();
  }
  if (gateway_server_ != nullptr) {
    gateway_server_->set_trace_emission_enabled(false);
    drain_gateway_traces();
  }
  const int fd_close = listen_fd_.exchange(-1, std::memory_order_acq_rel);
  if (fd_close >= 0) {
    (void)::close(fd_close);
  }
  if (!config_.endpoint_path.empty()) {
    struct stat st {};
    if (::lstat(config_.endpoint_path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode)) {
      (void)::unlink(config_.endpoint_path.c_str());
    }
  }
  if (!config_.token_file_path.empty()) {
    struct stat st {};
    if (::lstat(config_.token_file_path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
      (void)::unlink(config_.token_file_path.c_str());
    }
  }
  {
    std::lock_guard<std::mutex> lock(state_mu_);
    session_token_.wipe();
  }
  running_.store(false, std::memory_order_release);
}

std::string ControlPlaneIpcServer::endpoint_path() const {
  return config_.endpoint_path;
}

std::string ControlPlaneIpcServer::session_token() const {
  std::lock_guard<std::mutex> lock(state_mu_);
  return session_token_.value;
}

bool ControlPlaneIpcServer::verify_session_token(
    std::string_view candidate) const noexcept {
  std::lock_guard<std::mutex> lock(state_mu_);
  if (session_token_.value.empty() ||
      candidate.size() != session_token_.value.size()) {
    return false;
  }
  return CRYPTO_memcmp(
             candidate.data(), session_token_.value.data(), candidate.size()) == 0;
}

void ControlPlaneIpcServer::accept_loop() noexcept {
  while (!stop_requested_.load(std::memory_order_acquire)) {
    const int fd = listen_fd_.load(std::memory_order_acquire);
    if (fd < 0) {
      break;
    }
    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const int pr = ::poll(&pfd, 1, 50);
    if (pr <= 0) {
      continue;
    }
    for (;;) {
      const int client_fd = ::accept(fd, nullptr, nullptr);
      if (client_fd < 0) {
        if (errno == EINTR) {
          continue;
        }
        break;
      }
      (void)::fcntl(client_fd, F_SETFD, FD_CLOEXEC);
      net::configure_stream_fd_nonblocking_nosigpipe(client_fd);
      bool enqueued = false;
      {
        std::lock_guard<std::mutex> qlock(queue_mu_);
        if (!stop_requested_.load(std::memory_order_acquire) &&
            pending_fds_.size() < kMaxPendingIpcConnections) {
          pending_fds_.push_back(client_fd);
          enqueued = true;
        }
      }
      if (enqueued) {
        queue_cv_.notify_one();
      } else {
        (void)::close(client_fd);
      }
    }
  }
}

void ControlPlaneIpcServer::worker_loop() noexcept {
  for (;;) {
    int client_fd = -1;
    {
      std::unique_lock<std::mutex> qlock(queue_mu_);
      queue_cv_.wait(qlock, [&]() {
        return stop_requested_.load(std::memory_order_acquire) ||
               !pending_fds_.empty();
      });
      if (stop_requested_.load(std::memory_order_acquire) && pending_fds_.empty()) {
        break;
      }
      if (pending_fds_.empty()) {
        continue;
      }
      client_fd = pending_fds_.front();
      pending_fds_.pop_front();
      active_client_fds_.push_back(client_fd);
    }

    handle_client_fd(client_fd);

    {
      std::lock_guard<std::mutex> qlock(queue_mu_);
      auto it = std::find(active_client_fds_.begin(), active_client_fds_.end(), client_fd);
      if (it != active_client_fds_.end()) {
        active_client_fds_.erase(it);
      }
    }
    (void)::close(client_fd);
  }
}

void ControlPlaneIpcServer::flush_pending_traces() {
  drain_gateway_traces();
}

void ControlPlaneIpcServer::drain_gateway_traces() noexcept {
  if (gateway_server_ == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> drain_lock(trace_drain_mu_);
  net::RedactedTraceEvent ev{};
  while (gateway_server_->pop_trace_event(ev)) {
    try {
      const policy::TrafficTraceSummary summary = trace_event_to_summary(ev);
      std::string err;
      const auto write_rc = store_.write_traffic_trace_checked(summary, err);
      if (write_rc != policy::ControlPlaneErrorCode::kOk) {
        rejected_trace_writes_.fetch_add(1, std::memory_order_relaxed);
        if (write_rc == policy::ControlPlaneErrorCode::kPlaintextLeakBlocked) {
          blocked_plaintext_writes_.fetch_add(1, std::memory_order_relaxed);
        }
      }
    } catch (...) {
      rejected_trace_writes_.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

void ControlPlaneIpcServer::trace_writer_loop() noexcept {
  while (!stop_requested_.load(std::memory_order_acquire)) {
    drain_gateway_traces();
    std::unique_lock<std::mutex> lk(trace_cv_mu_);
    trace_stop_cv_.wait_for(lk, std::chrono::milliseconds(15), [this]() {
      return stop_requested_.load(std::memory_order_acquire);
    });
  }
  drain_gateway_traces();
}

void ControlPlaneIpcServer::handle_client_fd(int client_fd) noexcept {
  uid_t peer_uid = static_cast<uid_t>(-1);
  bool resolved = false;
  {
    PeerUidResolver custom;
    {
      std::lock_guard<std::mutex> lock(state_mu_);
      custom = peer_uid_resolver_;
    }
    if (custom) {
      resolved = custom(client_fd, peer_uid);
    } else {
      resolved = os_resolve_peer_uid(client_fd, peer_uid);
    }
  }

  const bool uid_ok = resolved && (peer_uid == config_.expected_uid);

  ScrubbedSecret raw_line;
  if (!read_line_with_timeout(
          client_fd, config_.io_timeout_ms, raw_line.value, &stop_requested_)) {
    return;
  }

  const std::string reply = dispatch_json_request(raw_line.value, uid_ok, peer_uid);
  raw_line.wipe();
  (void)write_frame_with_timeout(client_fd, reply, config_.io_timeout_ms);
}

std::string ControlPlaneIpcServer::dispatch_json_request(std::string_view raw_json,
                                                         bool peer_uid_authorized,
                                                         uid_t /*peer_uid*/) {
  const std::uint64_t current_rev = policy_mgr_.rev();

  if (!peer_uid_authorized) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kUnauthorized,
        "UDS peer UID does not match daemon owner UID",
        current_rev);
  }

  simdjson::dom::parser parser;
  simdjson::dom::element root;
  if (parser.parse(raw_json).get(root) != simdjson::SUCCESS || !root.is_object()) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kInvalidRequest,
        "IPC request must be a valid JSON object",
        current_rev);
  }

  simdjson::dom::object obj = root.get_object().value();

  std::string_view token_sv;
  if (obj["token"].get_string().get(token_sv) != simdjson::SUCCESS ||
      !verify_session_token(token_sv)) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kUnauthorized,
        "missing or invalid IPC session token",
        current_rev);
  }

  std::string_view op_sv;
  if (obj["op"].get_string().get(op_sv) != simdjson::SUCCESS) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kInvalidRequest,
        "missing required string field 'op'",
        current_rev);
  }

  const std::uint64_t active_caps =
      supported_capabilities_mask_.load(std::memory_order_acquire);

  // Graceful capability negotiation gate for all formal ControlPlaneOp values (1..19):
  // legacy clients/servers return kUnsupportedCapability cleanly without crashing.
  policy::ControlPlaneOp parsed_op{};
  if (policy::parse_control_plane_op(op_sv, parsed_op) &&
      !policy::is_op_supported(active_caps, parsed_op)) {
    return make_unsupported_capability_response(parsed_op, active_caps, current_rev);
  }

  if (op_sv == "status_query") {
    bool include_upstreams = true;
    bool include_field_perms = false;
    (void)obj["include_upstreams"].get_bool().get(include_upstreams);
    (void)obj["include_field_permissions"].get_bool().get(include_field_perms);
    bool include_routes = include_upstreams;
    (void)obj["include_routes"].get_bool().get(include_routes);
    std::uint64_t client_caps = 0;
    const bool has_client_caps =
        (obj["client_capabilities_mask"].get_uint64().get(client_caps) ==
         simdjson::SUCCESS);
    return handle_status_query(include_upstreams,
                               include_field_perms,
                               include_routes,
                               has_client_caps,
                               client_caps);
  }

  if (op_sv == "validate_draft") {
    std::string_view yaml_sv;
    if (obj["yaml_text"].get_string().get(yaml_sv) != simdjson::SUCCESS) {
      return make_error_response(
          policy::ControlPlaneErrorCode::kInvalidRequest,
          "validate_draft requires string field 'yaml_text'",
          current_rev);
    }
    return handle_validate_draft(yaml_sv);
  }

  if (op_sv == "publish_policy") {
    std::string_view yaml_sv;
    if (obj["yaml_text"].get_string().get(yaml_sv) != simdjson::SUCCESS) {
      return make_error_response(
          policy::ControlPlaneErrorCode::kInvalidRequest,
          "publish_policy requires string field 'yaml_text'",
          current_rev);
    }
    std::uint64_t expected_rev = 0;
    (void)obj["expected_rev"].get_uint64().get(expected_rev);
    return handle_publish_policy(yaml_sv, expected_rev);
  }

  if (op_sv == "set_kill_switch") {
    bool active = false;
    if (obj["active"].get_bool().get(active) != simdjson::SUCCESS) {
      return make_error_response(
          policy::ControlPlaneErrorCode::kInvalidRequest,
          "set_kill_switch requires boolean field 'active'",
          current_rev);
    }
    std::string_view reason_sv;
    (void)obj["reason"].get_string().get(reason_sv);
    return handle_set_kill_switch(active, reason_sv);
  }

  if (op_sv == "probe_upstream") {
    std::string_view upstream_sv;
    (void)obj["upstream_id"].get_string().get(upstream_sv);
    std::uint64_t timeout_u64 = 2000;
    (void)obj["timeout_ms"].get_uint64().get(timeout_u64);
    const std::uint32_t timeout_ms =
        static_cast<std::uint32_t>(std::clamp<std::uint64_t>(timeout_u64, 100, 15000));
    return handle_probe_upstream(upstream_sv, timeout_ms);
  }

  if (op_sv == "list_field_permissions") {
    return handle_list_field_permissions();
  }

  if (op_sv == "query_traffic_list") {
    policy::TrafficListQueryRequest qreq{};
    std::string_view agent_sv;
    if (obj["agent"].get_string().get(agent_sv) == simdjson::SUCCESS ||
        obj["agent_filter"].get_string().get(agent_sv) == simdjson::SUCCESS) {
      if (!agent_sv.empty() && agent_sv != "all") {
        if (agent_sv == "openai_generic" || agent_sv == "default") {
          qreq.agent_filter = policy::AgentId::kOpenAiGeneric;
        } else {
          qreq.agent_filter = parse_agent_name(agent_sv);
          if (qreq.agent_filter == policy::AgentId::kUnknown) {
            return make_error_response(
                policy::ControlPlaneErrorCode::kInvalidRequest,
                "invalid agent filter in query_traffic_list",
                current_rev);
          }
        }
      }
    }
    std::string_view status_sv;
    if (obj["status_filter"].get_string().get(status_sv) == simdjson::SUCCESS ||
        obj["status"].get_string().get(status_sv) == simdjson::SUCCESS) {
      if (!parse_traffic_status_filter_str(status_sv, qreq.status_filter)) {
        return make_error_response(
            policy::ControlPlaneErrorCode::kInvalidRequest,
            "invalid status_filter (expected all|blocked|failover_429|confidential|slow)",
            current_rev);
      }
    }
    (void)obj["hide_synthetic"].get_bool().get(qreq.hide_synthetic);
    (void)obj["after_seq"].get_uint64().get(qreq.after_seq);
    std::uint64_t limit_u64 = 50;
    if (obj["limit"].get_uint64().get(limit_u64) == simdjson::SUCCESS) {
      qreq.limit = static_cast<std::uint32_t>(
          std::clamp<std::uint64_t>(limit_u64, 1, 500));
    }
    std::uint64_t slow_ms = 3000;
    if (obj["slow_threshold_ms"].get_uint64().get(slow_ms) == simdjson::SUCCESS &&
        slow_ms > 0) {
      qreq.slow_threshold_ms = slow_ms;
    }
    return handle_query_traffic_list(qreq);
  }

  if (op_sv == "query_traffic_xray_detail") {
    std::uint64_t seq = 0;
    if (obj["seq"].get_uint64().get(seq) != simdjson::SUCCESS || seq == 0) {
      return make_error_response(
          policy::ControlPlaneErrorCode::kInvalidRequest,
          "query_traffic_xray_detail requires positive uint64 field 'seq'",
          current_rev);
    }
    return handle_query_traffic_xray_detail(seq);
  }

  if (op_sv == "query_cost_and_quota_metrics") {
    policy::CostAndQuotaMetricsRequest mreq{};
    std::string_view win_sv;
    if (obj["window"].get_string().get(win_sv) == simdjson::SUCCESS) {
      if (!parse_metrics_window_str(win_sv, mreq.window)) {
        return make_error_response(
            policy::ControlPlaneErrorCode::kInvalidRequest,
            "invalid window (expected 24h|7d|30d)",
            current_rev);
      }
    }
    std::string_view grp_sv;
    if (obj["group_by"].get_string().get(grp_sv) == simdjson::SUCCESS) {
      if (!parse_metrics_group_by_str(grp_sv, mreq.group_by)) {
        return make_error_response(
            policy::ControlPlaneErrorCode::kInvalidRequest,
            "invalid group_by (expected tier|agent|upstream)",
            current_rev);
      }
    }
    (void)obj["hide_synthetic"].get_bool().get(mreq.hide_synthetic);
    std::int64_t now_override = 0;
    if (obj["now_unix_ms_override"].get_int64().get(now_override) ==
            simdjson::SUCCESS &&
        now_override > 0) {
      mreq.now_unix_ms_override = now_override;
    }
    return handle_query_cost_and_quota_metrics(mreq);
  }

  if (op_sv == "put_credential") {
    std::string_view id_sv;
    std::string_view kind_sv;
    std::string_view secret_sv;
    if (obj["id"].get_string().get(id_sv) != simdjson::SUCCESS ||
        obj["kind"].get_string().get(kind_sv) != simdjson::SUCCESS ||
        obj["secret"].get_string().get(secret_sv) != simdjson::SUCCESS) {
      return make_error_response(
          policy::ControlPlaneErrorCode::kInvalidRequest,
          "put_credential requires string fields 'id', 'kind', and 'secret'",
          current_rev);
    }
    return handle_put_credential(id_sv, kind_sv, secret_sv);
  }

  if (op_sv == "list_credentials") {
    return handle_list_credentials();
  }

  if (op_sv == "delete_credential") {
    std::string_view id_sv;
    if (obj["id"].get_string().get(id_sv) != simdjson::SUCCESS) {
      return make_error_response(
          policy::ControlPlaneErrorCode::kInvalidRequest,
          "delete_credential requires string field 'id'",
          current_rev);
    }
    return handle_delete_credential(id_sv);
  }

  if (op_sv == "agent_hosting_preview" || op_sv == "agent_hosting_apply" ||
      op_sv == "agent_hosting_status" || op_sv == "agent_hosting_restore") {
    std::string_view agent_sv;
    if (obj["agent"].get_string().get(agent_sv) != simdjson::SUCCESS) {
      return make_error_response(
          policy::ControlPlaneErrorCode::kInvalidRequest,
          "agent hosting operation requires string field 'agent'",
          current_rev);
    }
    std::string_view target_override_sv;
    (void)obj["target_path"].get_string().get(target_override_sv);
    bool force_drift = false;
    (void)obj["force_overwrite_drift"].get_bool().get(force_drift);
    return handle_agent_hosting(op_sv, agent_sv, target_override_sv, force_drift);
  }

  if (policy::parse_control_plane_op(op_sv, parsed_op)) {
    return make_unsupported_capability_response(parsed_op, active_caps, current_rev);
  }

  return make_error_response(
      policy::ControlPlaneErrorCode::kInvalidRequest,
      "unknown ControlPlane op",
      current_rev);
}

std::string ControlPlaneIpcServer::handle_status_query(
    bool include_upstreams,
    bool include_field_permissions,
    bool include_routes,
    bool has_client_capabilities_mask,
    std::uint64_t client_capabilities_mask) {
  const auto snap = policy_mgr_.active();
  const net::GatewayMetricsSnapshot m =
      (gateway_server_ != nullptr) ? gateway_server_->metrics_snapshot()
                                    : net::GatewayMetricsSnapshot{};
  const bool gw_running =
      (gateway_server_ != nullptr) && gateway_server_->is_running();
  const bool kill_active =
      (gateway_server_ != nullptr) && gateway_server_->is_kill_switch_active();
  const std::uint16_t bound_port =
      (gateway_server_ != nullptr && gateway_server_->bound_port() != 0)
          ? gateway_server_->bound_port()
          : (snap ? snap->listen_port : 0);
  const std::string listen_host = snap ? snap->listen_host : "127.0.0.1";
  const std::uint32_t listen_workers = snap ? snap->workers : 2u;

  std::string out;
  out.reserve(2048);
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":true,\"error_code\":\"ok\",\"error_message\":\"\"");
  out.append(",\"gateway_running\":");
  out.append(gw_running ? "true" : "false");
  out.append(",\"kill_switch_active\":");
  out.append(kill_active ? "true" : "false");
  out.append(",\"audit_only\":");
  out.append((snap && snap->audit_only) ? "true" : "false");
  out.append(",\"no_cross_tier_failover\":");
  out.append((snap && snap->no_cross_tier_failover) ? "true" : "false");
  out.append(",\"active_rev\":");
  out.append(std::to_string(policy_mgr_.rev()));
  out.append(",\"listen_host\":");
  json_append_escaped(out, listen_host);
  out.append(",\"listen_port\":");
  out.append(std::to_string(bound_port));
  out.append(",\"listen_workers\":");
  out.append(std::to_string(listen_workers));
  out.append(",\"total_requests\":");
  out.append(std::to_string(m.total_requests));
  out.append(",\"policy_blocked_requests\":");
  out.append(std::to_string(m.policy_blocked_requests));
  out.append(",\"policy_audited_requests\":");
  out.append(std::to_string(m.policy_audited_requests));
  out.append(",\"kill_switch_rejected_requests\":");
  out.append(std::to_string(m.kill_switch_rejected_requests));
  const std::uint64_t active_caps =
      supported_capabilities_mask_.load(std::memory_order_acquire);
  out.append(",\"supported_capabilities_mask\":");
  out.append(std::to_string(active_caps));
  if (has_client_capabilities_mask) {
    out.append(",\"negotiated_capabilities_mask\":");
    out.append(std::to_string(
        policy::negotiate_capabilities_mask(client_capabilities_mask, active_caps)));
  }
  out.append(",\"gateway_overhead_p99_us\":");
  out.append(std::to_string(m.gateway_overhead_p99_us));
  out.append(",\"dropped_trace_count\":");
  out.append(std::to_string(m.dropped_trace_count));

  out.append(",\"upstreams\":[");
  if (include_upstreams && snap != nullptr) {
    const std::int64_t now_ms = net::GatewayServer::current_steady_ms();
    for (std::size_t i = 0; i < snap->upstreams.size(); ++i) {
      if (i > 0) {
        out.push_back(',');
      }
      const auto& up = snap->upstreams[i];
      const std::int64_t until_ms =
          (gateway_server_ != nullptr)
              ? gateway_server_->upstream_cooldown_until_ms(up.id)
              : 0;
      const bool in_cd = until_ms > now_ms;
      const std::int64_t rem_ms = in_cd ? (until_ms - now_ms) : 0;

      out.append("{\"id\":");
      json_append_escaped(out, up.id);
      out.append(",\"host\":");
      json_append_escaped(out, up.host);
      out.append(",\"port\":");
      out.append(std::to_string(up.port));
      out.append(",\"tls\":");
      out.append(up.tls ? "true" : "false");
      out.append(",\"base_path_prefix\":");
      json_append_escaped(out, up.base_path_prefix);
      out.append(",\"plugin\":");
      json_append_escaped(out, up.managed_plugin);
      out.append(",\"protocol\":");
      json_append_escaped(out, policy::wire_proto_label(up.protocol));
      out.append(",\"tool_mode\":");
      json_append_escaped(out, policy::tool_mode_label(up.tool_mode));
      out.append(",\"trust_tier\":");
      json_append_escaped(out, policy::trust_tier_label(up.trust_tier));
      out.append(",\"auth_mode\":");
      json_append_escaped(out, policy::auth_mode_label(up.auth_mode));
      out.append(",\"weight\":");
      out.append(std::to_string(up.weight));
      out.append(",\"cooldown_sec\":");
      out.append(std::to_string(up.cooldown_sec));
      out.append(",\"in_cooldown\":");
      out.append(in_cd ? "true" : "false");
      out.append(",\"cooldown_remaining_ms\":");
      out.append(std::to_string(rem_ms));
      out.push_back('}');
    }
  }
  out.push_back(']');

  out.append(",\"routes\":[");
  if (include_routes && snap != nullptr) {
    static constexpr std::array<policy::UpstreamTrustTier, 4> kOrderedTiers = {
        policy::UpstreamTrustTier::kLocalPrivate,
        policy::UpstreamTrustTier::kEnterpriseZdr,
        policy::UpstreamTrustTier::kPersonalPaid,
        policy::UpstreamTrustTier::kWebSessionSidecar,
    };
    for (std::size_t i = 0; i < snap->routes.size(); ++i) {
      if (i > 0) {
        out.push_back(',');
      }
      const auto& r = snap->routes[i];
      out.append("{\"agent\":");
      json_append_escaped(out, route_agent_label(r.agent));
      out.append(",\"default_upstream\":");
      json_append_escaped(out, r.default_upstream_id);
      out.append(",\"allowed_tiers\":[");
      bool first_tier = true;
      for (const auto tier : kOrderedTiers) {
        if (policy::trust_tier_in_mask(tier, r.allowed_tiers_mask)) {
          if (!first_tier) {
            out.push_back(',');
          }
          first_tier = false;
          json_append_escaped(out, policy::trust_tier_label(tier));
        }
      }
      out.append("],\"confidential_min_tier\":");
      json_append_escaped(out, policy::trust_tier_label(r.confidential_min_tier));
      out.append(",\"override_model\":");
      json_append_escaped(out, r.override_model);
      out.append(",\"reasoning_override_model\":");
      json_append_escaped(out, r.reasoning_override_model);
      out.append(",\"reasoning_model_suffix\":");
      json_append_escaped(out, r.reasoning_model_suffix);
      out.append(",\"reasoning_effort_max\":");
      json_append_escaped(out, r.reasoning_effort_max);
      out.push_back('}');
    }
  }
  out.push_back(']');

  out.append(",\"field_permissions\":");
  if (include_field_permissions) {
    append_field_permissions_json(out, build_personal_field_permissions());
  } else {
    out.append("[]");
  }
  out.push_back('}');
  return out;
}

std::string ControlPlaneIpcServer::handle_validate_draft(std::string_view yaml_text) {
  const auto res = policy_mgr_.validate_yaml_draft(yaml_text);
  const std::uint64_t active_rev = policy_mgr_.rev();

  std::string out;
  out.reserve(256);
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":");
  out.append(res.ok ? "true" : "false");
  out.append(",\"error_code\":");
  json_append_escaped(
      out,
      policy::control_plane_error_label(
          res.ok ? policy::ControlPlaneErrorCode::kOk
                 : classify_policy_error(res.error_message)));
  out.append(",\"error_line\":");
  out.append(std::to_string(res.error_line));
  out.append(",\"error_message\":");
  json_append_escaped(out, res.error_message);
  out.append(",\"active_rev\":");
  out.append(std::to_string(active_rev));
  out.push_back('}');
  return out;
}

std::string ControlPlaneIpcServer::handle_publish_policy(
    std::string_view yaml_text,
    std::uint64_t expected_rev) {
  std::lock_guard<std::mutex> pub_lock(publish_mu_);
  const std::uint64_t prev_rev = policy_mgr_.rev();

  auto make_publish_fail = [&](policy::ControlPlaneErrorCode code,
                               std::size_t err_line,
                               std::string_view err_msg,
                               std::uint64_t current_rev) {
    std::string out;
    out.reserve(256 + err_msg.size());
    out.append("{\"protocol_version\":");
    out.append(std::to_string(policy::kControlPlaneProtocolVersion));
    out.append(",\"ok\":false,\"error_code\":");
    json_append_escaped(out, policy::control_plane_error_label(code));
    out.append(",\"error_line\":");
    out.append(std::to_string(err_line));
    out.append(",\"error_message\":");
    json_append_escaped(out, err_msg);
    out.append(",\"previous_rev\":");
    out.append(std::to_string(prev_rev));
    out.append(",\"published_rev\":");
    out.append(std::to_string(current_rev));
    out.push_back('}');
    return out;
  };

  // 1. Validate draft syntax & referential integrity without mutating RCU or disk.
  const auto dry = policy_mgr_.validate_yaml_draft(yaml_text);
  if (!dry.ok) {
    return make_publish_fail(
        classify_policy_error(dry.error_message), dry.error_line, dry.error_message, prev_rev);
  }

  // 2. Check optimistic CAS expected_rev BEFORE touching RocksDB or disk.
  if (expected_rev != 0 && prev_rev != expected_rev) {
    const std::string msg =
        "revision_conflict: expected_rev=" + std::to_string(expected_rev) +
        " does not match active rev=" + std::to_string(prev_rev);
    return make_publish_fail(
        policy::ControlPlaneErrorCode::kRevisionConflict, 0, msg, prev_rev);
  }

  // 3. Dry-run post-parse binder (if installed) before persisting anything.
  if (policy_binder_ && dry.policy) {
    auto trial_copy = std::make_shared<policy::RuntimeGatewayPolicy>(*dry.policy);
    std::string bind_err;
    if (!policy_binder_(*trial_copy, bind_err)) {
      return make_publish_fail(
          classify_policy_error(bind_err), 0, bind_err, prev_rev);
    }
  }

  // 4. Snapshot previous durable RocksDB & file state for transactional rollback.
  std::string prev_store_yaml;
  std::uint64_t prev_store_rev = 0;
  std::string prev_store_err;
  const ActivePolicyLoadStatus prev_store_status =
      store_.load_active_policy_status(prev_store_yaml, prev_store_rev, prev_store_err);
  if (prev_store_status == ActivePolicyLoadStatus::kError) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kInternalError, prev_store_err, prev_rev);
  }

  bool prev_file_existed = false;
  std::string prev_file_content;
  if (!config_.policy_snapshot_path.empty()) {
    (void)read_optional_regular_file(
        config_.policy_snapshot_path, prev_file_existed, prev_file_content);
  }

  auto rollback_store = [&]() noexcept {
    std::string rb_err;
    if (prev_store_status == ActivePolicyLoadStatus::kLoaded) {
      (void)store_.save_active_policy(prev_store_yaml, prev_store_rev, rb_err);
    } else {
      (void)store_.delete_active_policy(rb_err);
    }
  };

  auto rollback_snapshot_file = [&]() noexcept {
    if (config_.policy_snapshot_path.empty()) {
      return;
    }
    if (prev_file_existed) {
      std::string rb_err;
      (void)write_atomic_0600_file(
          config_.policy_snapshot_path, prev_file_content, rb_err);
    } else {
      struct stat st {};
      if (::lstat(config_.policy_snapshot_path.c_str(), &st) == 0 &&
          S_ISREG(st.st_mode)) {
        (void)::unlink(config_.policy_snapshot_path.c_str());
      }
    }
  };

  const std::uint64_t target_rev = prev_rev + 1;

  // 5. Persist immutable compiled snapshot to RocksDB cf_config FIRST (before RCU switch).
  std::string store_err;
  if (!store_.save_active_policy(yaml_text, target_rev, store_err)) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kInternalError, store_err, prev_rev);
  }

  // 6. Write atomic immutable policy.yaml snapshot file BEFORE RCU switch.
  if (!config_.policy_snapshot_path.empty()) {
    std::string file_err;
    if (!write_atomic_0600_file(config_.policy_snapshot_path, yaml_text, file_err)) {
      rollback_store();
      return make_error_response(
          policy::ControlPlaneErrorCode::kInternalError, file_err, prev_rev);
    }
  }

  // 7. Commit live RCU snapshot via CAS anchored to prev_rev; roll back durable state on race.
  const auto rel =
      policy_mgr_.reload_from_yaml_cas(yaml_text, prev_rev, policy_binder_);
  if (!rel.ok) {
    rollback_snapshot_file();
    rollback_store();
    const auto code = classify_policy_error(rel.error_message);
    return make_publish_fail(code, rel.error_line, rel.error_message, policy_mgr_.rev());
  }

  const std::uint64_t published_rev = rel.policy->rev();

  // 8. Deliver SIGHUP to target gateway PID (or test hook) for external RCU switch.
  bool sighup_sent = false;
  if (config_.target_gateway_pid > 0) {
    SighupNotifier custom_sighup;
    {
      std::lock_guard<std::mutex> lock(state_mu_);
      custom_sighup = sighup_notifier_;
    }
    std::string hup_err;
    if (custom_sighup) {
      if (!custom_sighup(config_.target_gateway_pid, hup_err)) {
        return make_error_response(
            policy::ControlPlaneErrorCode::kInternalError, hup_err, published_rev);
      }
      sighup_sent = true;
    } else {
      if (::kill(config_.target_gateway_pid, SIGHUP) != 0) {
        return make_error_response(
            policy::ControlPlaneErrorCode::kInternalError,
            std::string("failed delivering SIGHUP to gateway pid: ") + std::strerror(errno),
            published_rev);
      }
      sighup_sent = true;
    }
  }

  std::string out;
  out.reserve(256);
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":true,\"error_code\":\"ok\",\"error_line\":0,\"error_message\":\"\"");
  out.append(",\"previous_rev\":");
  out.append(std::to_string(prev_rev));
  out.append(",\"published_rev\":");
  out.append(std::to_string(published_rev));
  out.append(",\"sighup_sent\":");
  out.append(sighup_sent ? "true" : "false");
  out.push_back('}');
  return out;
}

std::string ControlPlaneIpcServer::handle_set_kill_switch(bool active,
                                                          std::string_view /*reason*/) {
  const std::uint64_t rev = policy_mgr_.rev();
  if (gateway_server_ == nullptr) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kInternalError,
        "no in-process GatewayServer attached for Kill Switch control",
        rev);
  }
  const bool prev = gateway_server_->is_kill_switch_active();
  gateway_server_->set_kill_switch(active);

  std::string out;
  out.reserve(192);
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":true,\"error_code\":\"ok\",\"error_message\":\"\"");
  out.append(",\"previous_active\":");
  out.append(prev ? "true" : "false");
  out.append(",\"active\":");
  out.append(active ? "true" : "false");
  out.append(",\"active_rev\":");
  out.append(std::to_string(rev));
  out.push_back('}');
  return out;
}

std::string ControlPlaneIpcServer::handle_probe_upstream(
    std::string_view upstream_id,
    std::uint32_t timeout_ms) {
  const std::uint64_t rev = policy_mgr_.rev();
  const auto t0 = std::chrono::steady_clock::now();

  if (upstream_id.empty()) {
    const bool alive = (gateway_server_ == nullptr) || gateway_server_->is_running();
    std::string out;
    out.reserve(192);
    out.append("{\"protocol_version\":");
    out.append(std::to_string(policy::kControlPlaneProtocolVersion));
    out.append(",\"ok\":true,\"error_code\":\"ok\",\"reachable\":");
    out.append(alive ? "true" : "false");
    out.append(",\"latency_ms\":0,\"http_status\":");
    out.append(alive ? "200" : "503");
    out.append(",\"active_rev\":");
    out.append(std::to_string(rev));
    out.append(",\"detail\":\"local control-plane liveness (zero inference tokens)\"}");
    return out;
  }

  const auto snap = policy_mgr_.active();
  const auto* up = snap ? snap->find_upstream_by_id(upstream_id) : nullptr;
  if (up == nullptr) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kUpstreamNotFound,
        "upstream id not found in active policy",
        rev);
  }

  net::UpstreamPool probe_pool(probe_dialer_, 0);
  SingleProbeOutcome outcome;

  if (up->trust_tier == policy::UpstreamTrustTier::kWebSessionSidecar) {
    // Lightweight Web Session liveness probe: GET /readyz (zero inference tokens).
    outcome = execute_zero_token_http_probe(
        probe_pool, *up, "/readyz", static_cast<int>(timeout_ms), &stop_requested_);
    if (outcome.connected && outcome.http_status == 404) {
      const std::string models_path =
          up->base_path_prefix.empty() ? "/v1/models" : (up->base_path_prefix + "/models");
      outcome = execute_zero_token_http_probe(
          probe_pool, *up, models_path, static_cast<int>(timeout_ms), &stop_requested_);
    }
  } else {
    const std::string models_path =
        up->base_path_prefix.empty() ? "/v1/models" : (up->base_path_prefix + "/models");
    outcome = execute_zero_token_http_probe(
        probe_pool, *up, models_path, static_cast<int>(timeout_ms), &stop_requested_);
  }

  const auto elapsed_ms = static_cast<std::uint32_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - t0)
          .count());
  const bool reachable =
      outcome.connected && outcome.http_status >= 200 && outcome.http_status < 400;

  std::string out;
  out.reserve(256);
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":");
  out.append(outcome.connected ? "true" : "false");
  out.append(",\"error_code\":");
  json_append_escaped(
      out,
      policy::control_plane_error_label(
          outcome.connected ? policy::ControlPlaneErrorCode::kOk
                            : policy::ControlPlaneErrorCode::kProbeFailed));
  out.append(",\"reachable\":");
  out.append(reachable ? "true" : "false");
  out.append(",\"latency_ms\":");
  out.append(std::to_string(elapsed_ms));
  out.append(",\"http_status\":");
  out.append(std::to_string(outcome.http_status));
  out.append(",\"active_rev\":");
  out.append(std::to_string(rev));
  out.append(",\"detail\":");
  json_append_escaped(out, outcome.detail);
  out.push_back('}');
  return out;
}

std::string ControlPlaneIpcServer::handle_list_field_permissions() {
  std::string out;
  out.reserve(512);
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":true,\"error_code\":\"ok\",\"active_rev\":");
  out.append(std::to_string(policy_mgr_.rev()));
  out.append(",\"field_permissions\":");
  append_field_permissions_json(out, build_personal_field_permissions());
  out.push_back('}');
  return out;
}

std::string ControlPlaneIpcServer::handle_query_traffic_list(
    const policy::TrafficListQueryRequest& req) {
  drain_gateway_traces();
  const std::uint64_t active_rev = policy_mgr_.rev();
  const std::uint64_t dropped =
      (gateway_server_ != nullptr) ? gateway_server_->dropped_trace_count() : 0ULL;

  policy::TrafficListQueryResponse resp{};
  std::string err;
  if (!store_.query_traffic_list(req, resp, err)) {
    return make_error_response(
        resp.error_code == policy::ControlPlaneErrorCode::kOk
            ? policy::ControlPlaneErrorCode::kInternalError
            : resp.error_code,
        err,
        active_rev);
  }

  std::string out;
  out.reserve(512 + resp.items.size() * 640);
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":true,\"error_code\":\"ok\",\"error_message\":\"\"");
  out.append(",\"active_rev\":");
  out.append(std::to_string(active_rev));
  out.append(",\"total_matched\":");
  out.append(std::to_string(resp.total_matched));
  out.append(",\"next_after_seq\":");
  out.append(std::to_string(resp.next_after_seq));
  out.append(",\"has_more\":");
  out.append(resp.has_more ? "true" : "false");
  out.append(",\"dropped_trace_count\":");
  out.append(std::to_string(dropped));
  out.append(",\"items\":[");
  for (std::size_t i = 0; i < resp.items.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    out.append(serialize_traffic_trace_summary_json(resp.items[i]));
  }
  out.append("]}");
  return out;
}

std::string ControlPlaneIpcServer::handle_query_traffic_xray_detail(std::uint64_t seq) {
  drain_gateway_traces();
  const std::uint64_t active_rev = policy_mgr_.rev();

  policy::TrafficXRayDetailResponse resp{};
  std::string err;
  if (!store_.query_traffic_xray_detail(seq, resp, err)) {
    return make_error_response(
        resp.error_code == policy::ControlPlaneErrorCode::kOk
            ? policy::ControlPlaneErrorCode::kInternalError
            : resp.error_code,
        err,
        active_rev);
  }

  const std::string summary_json = serialize_traffic_trace_summary_json(resp.summary);
  std::string out;
  out.reserve(256 + summary_json.size());
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":true,\"error_code\":\"ok\",\"error_message\":\"\"");
  out.append(",\"active_rev\":");
  out.append(std::to_string(active_rev));
  out.append(",\"summary\":");
  out.append(summary_json);
  out.push_back('}');
  return out;
}

std::string ControlPlaneIpcServer::handle_query_cost_and_quota_metrics(
    const policy::CostAndQuotaMetricsRequest& req) {
  drain_gateway_traces();
  const std::uint64_t active_rev = policy_mgr_.rev();

  policy::CostAndQuotaMetricsResponse resp{};
  std::string err;
  if (!store_.query_cost_and_quota_metrics(req, resp, err)) {
    return make_error_response(
        resp.error_code == policy::ControlPlaneErrorCode::kOk
            ? policy::ControlPlaneErrorCode::kInternalError
            : resp.error_code,
        err,
        active_rev);
  }
  if (resp.gateway_overhead_p99_us == 0 && gateway_server_ != nullptr) {
    resp.gateway_overhead_p99_us = gateway_server_->gateway_overhead_p99_us();
  }

  std::string out;
  out.reserve(2048);
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":true,\"error_code\":\"ok\",\"error_message\":\"\"");
  out.append(",\"active_rev\":");
  out.append(std::to_string(active_rev));
  out.append(",\"window\":");
  json_append_escaped(out, policy::metrics_time_window_label(resp.window));
  out.append(",\"group_by\":");
  json_append_escaped(out, policy::metrics_group_by_label(resp.group_by));
  out.append(",\"total_requests\":");
  out.append(std::to_string(resp.total_requests));
  out.append(",\"blocked_requests\":");
  out.append(std::to_string(resp.blocked_requests));
  out.append(",\"confidential_requests\":");
  out.append(std::to_string(resp.confidential_requests));
  out.append(",\"upstream_429_count\":");
  out.append(std::to_string(resp.upstream_429_count));
  out.append(",\"same_tier_failover_attempts\":");
  out.append(std::to_string(resp.same_tier_failover_attempts));
  out.append(",\"same_tier_failover_successes\":");
  out.append(std::to_string(resp.same_tier_failover_successes));
  out.append(",\"same_tier_failover_success_rate_bps\":");
  out.append(std::to_string(resp.same_tier_failover_success_rate_bps));
  out.append(",\"same_tier_failover_success_rate_pct\":");
  append_bps_as_pct_decimal(out, resp.same_tier_failover_success_rate_bps);
  out.append(",\"total_prompt_tokens\":");
  out.append(std::to_string(resp.total_prompt_tokens));
  out.append(",\"total_completion_tokens\":");
  out.append(std::to_string(resp.total_completion_tokens));
  out.append(",\"total_reasoning_tokens\":");
  out.append(std::to_string(resp.total_reasoning_tokens));
  out.append(",\"total_cache_read_tokens\":");
  out.append(std::to_string(resp.total_cache_read_tokens));
  out.append(",\"total_tokens\":");
  out.append(std::to_string(resp.total_tokens));
  out.append(",\"gateway_overhead_p99_us\":");
  out.append(std::to_string(resp.gateway_overhead_p99_us));
  out.append(",\"overall_composition\":");
  append_prompt_composition_json(out, resp.overall_composition);

  out.append(",\"tier_distribution\":[");
  for (std::size_t i = 0; i < resp.tier_distribution.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    const auto& td = resp.tier_distribution[i];
    out.append("{\"trust_tier\":");
    json_append_escaped(out, policy::trust_tier_label(td.trust_tier));
    out.append(",\"request_count\":");
    out.append(std::to_string(td.request_count));
    out.append(",\"prompt_tokens\":");
    out.append(std::to_string(td.prompt_tokens));
    out.append(",\"completion_tokens\":");
    out.append(std::to_string(td.completion_tokens));
    out.append(",\"reasoning_tokens\":");
    out.append(std::to_string(td.reasoning_tokens));
    out.append(",\"cache_read_tokens\":");
    out.append(std::to_string(td.cache_read_tokens));
    out.append(",\"total_tokens\":");
    out.append(std::to_string(td.total_tokens));
    out.append(",\"token_share_bps\":");
    out.append(std::to_string(td.token_share_bps));
    out.append(",\"token_share_pct\":");
    append_bps_as_pct_decimal(out, td.token_share_bps);
    out.push_back('}');
  }
  out.push_back(']');

  out.append(",\"agent_breakdowns\":[");
  for (std::size_t i = 0; i < resp.agent_breakdowns.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    const auto& ab = resp.agent_breakdowns[i];
    out.append("{\"agent\":");
    json_append_escaped(out, policy::agent_id_label(ab.agent));
    out.append(",\"request_count\":");
    out.append(std::to_string(ab.request_count));
    out.append(",\"prompt_tokens\":");
    out.append(std::to_string(ab.prompt_tokens));
    out.append(",\"completion_tokens\":");
    out.append(std::to_string(ab.completion_tokens));
    out.append(",\"reasoning_tokens\":");
    out.append(std::to_string(ab.reasoning_tokens));
    out.append(",\"total_tokens\":");
    out.append(std::to_string(ab.total_tokens));
    out.append(",\"composition\":");
    append_prompt_composition_json(out, ab.composition);
    out.push_back('}');
  }
  out.push_back(']');

  out.append(",\"groups\":[");
  for (std::size_t i = 0; i < resp.groups.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    const auto& g = resp.groups[i];
    out.append("{\"group_key\":");
    json_append_escaped(out, g.group_key);
    out.append(",\"request_count\":");
    out.append(std::to_string(g.request_count));
    out.append(",\"blocked_count\":");
    out.append(std::to_string(g.blocked_count));
    out.append(",\"upstream_429_count\":");
    out.append(std::to_string(g.upstream_429_count));
    out.append(",\"failover_attempts\":");
    out.append(std::to_string(g.failover_attempts));
    out.append(",\"failover_successes\":");
    out.append(std::to_string(g.failover_successes));
    out.append(",\"prompt_tokens\":");
    out.append(std::to_string(g.prompt_tokens));
    out.append(",\"completion_tokens\":");
    out.append(std::to_string(g.completion_tokens));
    out.append(",\"reasoning_tokens\":");
    out.append(std::to_string(g.reasoning_tokens));
    out.append(",\"cache_read_tokens\":");
    out.append(std::to_string(g.cache_read_tokens));
    out.append(",\"total_tokens\":");
    out.append(std::to_string(g.total_tokens));
    out.append(",\"token_share_bps\":");
    out.append(std::to_string(g.token_share_bps));
    out.append(",\"token_share_pct\":");
    append_bps_as_pct_decimal(out, g.token_share_bps);
    out.append(",\"composition\":");
    append_prompt_composition_json(out, g.composition);
    out.push_back('}');
  }
  out.append("]}");
  return out;
}

std::string ControlPlaneIpcServer::handle_put_credential(std::string_view id,
                                                         std::string_view kind,
                                                         std::string_view secret) {
  CredentialMetadata meta;
  std::string err;
  if (!store_.put_credential(id, kind, secret, meta, err)) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kInvalidRequest, err, policy_mgr_.rev());
  }

  // Write-only contract: response returns ONLY masked tail preview, never plaintext.
  std::string out;
  out.reserve(256);
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":true,\"error_code\":\"ok\",\"credential\":{\"id\":");
  json_append_escaped(out, meta.id);
  out.append(",\"kind\":");
  json_append_escaped(out, meta.kind);
  out.append(",\"masked_preview\":");
  json_append_escaped(out, meta.masked_preview);
  out.append(",\"updated_at_ms\":");
  out.append(std::to_string(meta.updated_at_ms));
  out.append("}}");
  return out;
}

std::string ControlPlaneIpcServer::handle_list_credentials() {
  std::string err;
  const auto creds = store_.list_credentials(err);
  if (!err.empty()) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kInternalError, err, policy_mgr_.rev());
  }

  std::string out;
  out.reserve(256);
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":true,\"error_code\":\"ok\",\"credentials\":[");
  for (std::size_t i = 0; i < creds.size(); ++i) {
    if (i > 0) {
      out.push_back(',');
    }
    out.append("{\"id\":");
    json_append_escaped(out, creds[i].id);
    out.append(",\"kind\":");
    json_append_escaped(out, creds[i].kind);
    out.append(",\"masked_preview\":");
    json_append_escaped(out, creds[i].masked_preview);
    out.append(",\"updated_at_ms\":");
    out.append(std::to_string(creds[i].updated_at_ms));
    out.push_back('}');
  }
  out.append("]}");
  return out;
}

std::string ControlPlaneIpcServer::handle_delete_credential(std::string_view id) {
  bool existed = false;
  std::string err;
  if (!store_.delete_credential(id, existed, err)) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kInvalidRequest, err, policy_mgr_.rev());
  }
  std::string out;
  out.reserve(128);
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":true,\"error_code\":\"ok\",\"deleted\":");
  out.append(existed ? "true" : "false");
  out.push_back('}');
  return out;
}

std::string ControlPlaneIpcServer::handle_agent_hosting(
    std::string_view op,
    std::string_view agent_name,
    std::string_view target_path_override,
    bool force_overwrite_drift) {
  std::lock_guard<std::mutex> host_lock(hosting_mu_);
  const policy::AgentId agent = parse_agent_name(agent_name);
  if (agent == policy::AgentId::kUnknown) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kInvalidRequest,
        "unknown agent name (expected zcode, claude, codex, or gemini)",
        policy_mgr_.rev());
  }

  AgentHostingOptions opts;
  opts.home_dir_override = config_.agent_home_dir_override;
  opts.target_path_override.assign(target_path_override);
  opts.force_overwrite_drift = force_overwrite_drift;

  const auto snap = policy_mgr_.active();
  const std::string listen_host = snap ? snap->listen_host : "127.0.0.1";
  const std::uint16_t listen_port =
      (gateway_server_ != nullptr && gateway_server_->bound_port() != 0)
          ? gateway_server_->bound_port()
          : (snap ? snap->listen_port : 3425);

  if (op == "agent_hosting_preview") {
    const auto prev = preview_agent_hosting(agent, listen_host, listen_port, opts);
    if (!prev.ok) {
      return make_error_response(
          policy::ControlPlaneErrorCode::kInternalError,
          prev.error_message,
          policy_mgr_.rev());
    }
    std::string out;
    out.reserve(512 + prev.unified_diff.size());
    out.append("{\"protocol_version\":");
    out.append(std::to_string(policy::kControlPlaneProtocolVersion));
    out.append(",\"ok\":true,\"error_code\":\"ok\",\"agent\":");
    json_append_escaped(out, policy::agent_id_label(agent));
    out.append(",\"target_path\":");
    json_append_escaped(out, prev.target_path);
    out.append(",\"file_existed\":");
    out.append(prev.file_existed ? "true" : "false");
    out.append(",\"original_sha256\":");
    json_append_escaped(out, prev.original_sha256);
    out.append(",\"proposed_sha256\":");
    json_append_escaped(out, prev.proposed_sha256);
    out.append(",\"unified_diff\":");
    json_append_escaped(out, prev.unified_diff);
    out.push_back('}');
    return out;
  }

  if (op == "agent_hosting_apply") {
    const auto applied =
        apply_agent_hosting(store_, agent, listen_host, listen_port, opts);
    if (!applied.ok) {
      return make_error_response(
          applied.state == AgentHostingState::kDrift
              ? policy::ControlPlaneErrorCode::kRevisionConflict
              : policy::ControlPlaneErrorCode::kInternalError,
          applied.error_message,
          policy_mgr_.rev());
    }
    std::string out;
    out.reserve(512 + applied.unified_diff.size());
    out.append("{\"protocol_version\":");
    out.append(std::to_string(policy::kControlPlaneProtocolVersion));
    out.append(",\"ok\":true,\"error_code\":\"ok\",\"agent\":");
    json_append_escaped(out, policy::agent_id_label(agent));
    out.append(",\"state\":");
    json_append_escaped(out, agent_hosting_state_label(applied.state));
    out.append(",\"target_path\":");
    json_append_escaped(out, applied.target_path);
    out.append(",\"original_sha256\":");
    json_append_escaped(out, applied.original_sha256);
    out.append(",\"managed_sha256\":");
    json_append_escaped(out, applied.managed_sha256);
    out.append(",\"unified_diff\":");
    json_append_escaped(out, applied.unified_diff);
    out.push_back('}');
    return out;
  }

  if (op == "agent_hosting_status") {
    const auto st = inspect_agent_hosting_status(store_, agent, opts);
    if (!st.ok) {
      return make_error_response(
          policy::ControlPlaneErrorCode::kInternalError,
          st.error_message,
          policy_mgr_.rev());
    }
    std::string out;
    out.reserve(384);
    out.append("{\"protocol_version\":");
    out.append(std::to_string(policy::kControlPlaneProtocolVersion));
    out.append(",\"ok\":true,\"error_code\":\"ok\",\"agent\":");
    json_append_escaped(out, policy::agent_id_label(agent));
    out.append(",\"state\":");
    json_append_escaped(out, agent_hosting_state_label(st.state));
    out.append(",\"target_path\":");
    json_append_escaped(out, st.target_path);
    out.append(",\"file_exists\":");
    out.append(st.file_exists ? "true" : "false");
    out.append(",\"original_sha256\":");
    json_append_escaped(out, st.original_sha256);
    out.append(",\"managed_sha256\":");
    json_append_escaped(out, st.managed_sha256);
    out.append(",\"current_sha256\":");
    json_append_escaped(out, st.current_sha256);
    out.push_back('}');
    return out;
  }

  // agent_hosting_restore
  const auto restored = restore_agent_hosting(store_, agent, opts);
  if (!restored.ok) {
    return make_error_response(
        policy::ControlPlaneErrorCode::kInternalError,
        restored.error_message,
        policy_mgr_.rev());
  }
  std::string out;
  out.reserve(384);
  out.append("{\"protocol_version\":");
  out.append(std::to_string(policy::kControlPlaneProtocolVersion));
  out.append(",\"ok\":true,\"error_code\":\"ok\",\"agent\":");
  json_append_escaped(out, policy::agent_id_label(agent));
  out.append(",\"target_path\":");
  json_append_escaped(out, restored.target_path);
  out.append(",\"restored_file_existed\":");
  out.append(restored.restored_file_existed ? "true" : "false");
  out.append(",\"expected_original_sha256\":");
  json_append_escaped(out, restored.expected_original_sha256);
  out.append(",\"restored_sha256\":");
  json_append_escaped(out, restored.restored_sha256);
  out.push_back('}');
  return out;
}

ControlPlaneIpcClient::ControlPlaneIpcClient(std::string socket_path,
                                             std::string session_token,
                                             int timeout_ms)
    : socket_path_(std::move(socket_path)),
      session_token_(std::move(session_token)),
      timeout_ms_(timeout_ms > 0 ? timeout_ms : 5000) {
  if (!session_token.empty()) {
    core::secure_zero(session_token.data(), session_token.size());
    session_token.clear();
  }
}

bool ControlPlaneIpcClient::send_json(std::string_view request_json,
                                      std::string& response_json_out,
                                      std::string& error_out) const {
  struct sockaddr_un addr {};
  if (socket_path_.empty() || socket_path_.size() >= sizeof(addr.sun_path)) {
    error_out = "invalid UDS socket path";
    return false;
  }

  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) {
    error_out = std::string("socket(AF_UNIX) failed: ") + std::strerror(errno);
    return false;
  }
  (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);

  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, socket_path_.data(), socket_path_.size());
  addr.sun_path[socket_path_.size()] = '\0';

  if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
    error_out = "connect(AF_UNIX, '" + socket_path_ +
                "') failed: " + std::strerror(errno);
    (void)::close(fd);
    return false;
  }
  net::configure_stream_fd_nonblocking_nosigpipe(fd);

  ScrubbedSecret wire_payload;
  // Convenience: if caller provided a session token on the client and did not
  // manually embed `"token"` in the JSON object, inject it cleanly into a
  // pre-reserved ScrubbedSecret buffer so zero unscrubbed copies remain in heap.
  const bool inject_token =
      !session_token_.value.empty() &&
      request_json.find("\"token\"") == std::string_view::npos &&
      !request_json.empty() && request_json.front() == '{';
  if (inject_token) {
    wire_payload.value.reserve(request_json.size() + session_token_.value.size() * 2 + 16);
    wire_payload.value.append("{\"token\":");
    json_append_escaped(wire_payload.value, session_token_.value);
    if (request_json.size() > 2) {
      wire_payload.value.push_back(',');
    }
    wire_payload.value.append(request_json.substr(1));
  } else {
    wire_payload.value.assign(request_json);
  }

  const bool wrote = write_frame_with_timeout(fd, wire_payload.value, timeout_ms_);
  wire_payload.wipe();
  if (!wrote) {
    error_out = "failed writing IPC request to UDS socket";
    (void)::close(fd);
    return false;
  }

  if (!read_line_with_timeout(fd, timeout_ms_, response_json_out)) {
    error_out = "failed reading IPC response from UDS socket";
    (void)::close(fd);
    return false;
  }
  (void)::close(fd);
  return true;
}

}  // namespace lexweir::cli
