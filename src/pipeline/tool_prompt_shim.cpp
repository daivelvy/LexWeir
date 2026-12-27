#include "pipeline/tool_prompt_shim.hpp"

#include <algorithm>
#include <cstring>
#include <memory_resource>
#include <new>

namespace lexweir::pipeline {
namespace {

[[nodiscard]] std::string_view trim_cr_and_spaces(std::string_view sv) noexcept {
  if (!sv.empty() && sv.back() == '\r') {
    sv.remove_suffix(1);
  }
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
    sv.remove_prefix(1);
  }
  return sv;
}

[[nodiscard]] const std::uint8_t* stage_padded_in_arena(
    std::string_view json_sv,
    core::ChunkArena& arena) {
  const std::size_t padded_len = json_sv.size() + simdjson::SIMDJSON_PADDING;
  auto* mem = static_cast<std::uint8_t*>(
      arena.resource()->allocate(padded_len, alignof(std::max_align_t)));
  if (!json_sv.empty()) {
    std::memcpy(mem, json_sv.data(), json_sv.size());
  }
  std::memset(mem + json_sv.size(), 0, simdjson::SIMDJSON_PADDING);
  return mem;
}

void append_xml_attr_sanitized(ArenaJsonWriter& out, std::string_view sv) noexcept {
  for (char ch : sv) {
    switch (ch) {
      case '"':
        out.append_raw("&quot;");
        break;
      case '&':
        out.append_raw("&amp;");
        break;
      case '<':
        out.append_raw("&lt;");
        break;
      case '>':
        out.append_raw("&gt;");
        break;
      default:
        if (static_cast<unsigned char>(ch) >= 0x20) {
          out.append_char(ch);
        }
        break;
    }
  }
}

void write_dom_element(simdjson::dom::element elem, ArenaJsonWriter& out) {
  switch (elem.type()) {
    case simdjson::dom::element_type::OBJECT: {
      out.append_char('{');
      bool first = true;
      for (auto field : simdjson::dom::object(elem)) {
        if (!first) {
          out.append_char(',');
        }
        first = false;
        out.append_escaped_string(field.key);
        out.append_char(':');
        write_dom_element(field.value, out);
      }
      out.append_char('}');
      break;
    }
    case simdjson::dom::element_type::ARRAY: {
      out.append_char('[');
      bool first = true;
      for (simdjson::dom::element child : simdjson::dom::array(elem)) {
        if (!first) {
          out.append_char(',');
        }
        first = false;
        write_dom_element(child, out);
      }
      out.append_char(']');
      break;
    }
    case simdjson::dom::element_type::STRING: {
      std::string_view sv{};
      if (elem.get_string().get(sv) == simdjson::SUCCESS) {
        out.append_escaped_string(sv);
      } else {
        out.append_raw("\"\"");
      }
      break;
    }
    case simdjson::dom::element_type::INT64: {
      std::int64_t iv = 0;
      (void)elem.get_int64().get(iv);
      out.append_int64(iv);
      break;
    }
    case simdjson::dom::element_type::UINT64: {
      std::uint64_t uv = 0;
      (void)elem.get_uint64().get(uv);
      out.append_uint64(uv);
      break;
    }
    case simdjson::dom::element_type::DOUBLE: {
      double dv = 0.0;
      (void)elem.get_double().get(dv);
      out.append_double(dv);
      break;
    }
    case simdjson::dom::element_type::BOOL: {
      bool bv = false;
      (void)elem.get_bool().get(bv);
      out.append_bool(bv);
      break;
    }
    case simdjson::dom::element_type::NULL_VALUE:
    default:
      out.append_raw("null");
      break;
  }
}

void append_message_content_text(simdjson::dom::element content_elem,
                                 std::pmr::vector<char>& dst) {
  std::string_view sv{};
  if (content_elem.get_string().get(sv) == simdjson::SUCCESS) {
    dst.insert(dst.end(), sv.begin(), sv.end());
    return;
  }
  simdjson::dom::array parts;
  if (content_elem.get_array().get(parts) == simdjson::SUCCESS) {
    for (simdjson::dom::element part : parts) {
      std::string_view ptext{};
      if (part.get_string().get(ptext) == simdjson::SUCCESS ||
          part["text"].get_string().get(ptext) == simdjson::SUCCESS) {
        if (!dst.empty() && !ptext.empty() && dst.back() != '\n') {
          dst.push_back('\n');
        }
        dst.insert(dst.end(), ptext.begin(), ptext.end());
      }
    }
  }
}

[[nodiscard]] int reasoning_effort_rank(std::string_view effort) noexcept {
  if (effort == "low") {
    return 1;
  }
  if (effort == "medium") {
    return 2;
  }
  if (effort == "high") {
    return 3;
  }
  if (effort == "xhigh") {
    return 4;
  }
  return 0;
}

[[nodiscard]] bool is_active_reasoning_effort(std::string_view effort) noexcept {
  return !effort.empty() && effort != "none" && effort != "off" &&
         effort != "disabled";
}

[[nodiscard]] bool ends_with(std::string_view s, std::string_view suffix) noexcept {
  return s.size() >= suffix.size() &&
         s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

struct ResolvedRequestMapping {
  std::string_view model;
  std::string_view reasoning_effort;
  bool model_changed{false};
  bool effort_changed{false};
};

[[nodiscard]] ResolvedRequestMapping resolve_openai_request_mapping(
    simdjson::dom::element root,
    std::string_view override_model,
    std::string_view reasoning_override_model,
    std::string_view reasoning_model_suffix,
    std::string_view reasoning_effort_max,
    core::ChunkArena& chunk_arena) {
  std::string_view orig_model{};
  const bool has_orig_model =
      (root["model"].get_string().get(orig_model) == simdjson::SUCCESS);

  std::string_view orig_effort{};
  const bool has_orig_effort =
      (root["reasoning_effort"].get_string().get(orig_effort) == simdjson::SUCCESS);

  const bool active_reasoning =
      has_orig_effort && is_active_reasoning_effort(orig_effort);

  std::string_view eff_effort = orig_effort;
  bool effort_changed = false;
  if (active_reasoning && !reasoning_effort_max.empty()) {
    const int req_rank = reasoning_effort_rank(orig_effort);
    const int max_rank = reasoning_effort_rank(reasoning_effort_max);
    if (max_rank > 0 && req_rank > max_rank) {
      eff_effort = reasoning_effort_max;
      effort_changed = (eff_effort != orig_effort);
    }
  }

  std::string_view eff_model = orig_model;
  if (active_reasoning && !reasoning_override_model.empty()) {
    eff_model = reasoning_override_model;
  } else {
    if (!override_model.empty()) {
      eff_model = override_model;
    }
    if (active_reasoning && !reasoning_model_suffix.empty() &&
        !eff_model.empty() && !ends_with(eff_model, reasoning_model_suffix)) {
      const std::size_t total = eff_model.size() + reasoning_model_suffix.size();
      auto* buf = static_cast<char*>(chunk_arena.resource()->allocate(total, 1));
      std::memcpy(buf, eff_model.data(), eff_model.size());
      std::memcpy(buf + eff_model.size(),
                  reasoning_model_suffix.data(),
                  reasoning_model_suffix.size());
      eff_model = std::string_view(buf, total);
    }
  }

  const bool model_changed =
      (!eff_model.empty() && (!has_orig_model || eff_model != orig_model));

  return ResolvedRequestMapping{
      eff_model, eff_effort, model_changed, effort_changed};
}

[[nodiscard]] constexpr bool is_ascii_ws(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

[[nodiscard]] constexpr std::uint64_t rotl64(std::uint64_t x, int b) noexcept {
  return (x << b) | (x >> (64 - b));
}

inline void sipround(std::uint64_t& v0,
                     std::uint64_t& v1,
                     std::uint64_t& v2,
                     std::uint64_t& v3) noexcept {
  v0 += v1;
  v1 = rotl64(v1, 13);
  v1 ^= v0;
  v0 = rotl64(v0, 32);
  v2 += v3;
  v3 = rotl64(v3, 16);
  v3 ^= v2;
  v0 += v3;
  v3 = rotl64(v3, 21);
  v3 ^= v0;
  v2 += v1;
  v1 = rotl64(v1, 17);
  v1 ^= v2;
  v2 = rotl64(v2, 32);
}

[[nodiscard]] std::uint64_t load_le64(const unsigned char* p) noexcept {
  return (static_cast<std::uint64_t>(p[0])) |
         (static_cast<std::uint64_t>(p[1]) << 8) |
         (static_cast<std::uint64_t>(p[2]) << 16) |
         (static_cast<std::uint64_t>(p[3]) << 24) |
         (static_cast<std::uint64_t>(p[4]) << 32) |
         (static_cast<std::uint64_t>(p[5]) << 40) |
         (static_cast<std::uint64_t>(p[6]) << 48) |
         (static_cast<std::uint64_t>(p[7]) << 56);
}

[[nodiscard]] std::uint64_t siphash24(std::uint64_t k0,
                                      std::uint64_t k1,
                                      std::string_view data) noexcept {
  std::uint64_t v0 = 0x736f6d6570736575ULL ^ k0;
  std::uint64_t v1 = 0x646f72616e646f6dULL ^ k1;
  std::uint64_t v2 = 0x6c7967656e657261ULL ^ k0;
  std::uint64_t v3 = 0x7465646279746573ULL ^ k1;

  const auto* in = reinterpret_cast<const unsigned char*>(data.data());
  const std::size_t inlen = data.size();
  const std::size_t blocks = inlen / 8;
  for (std::size_t i = 0; i < blocks; ++i) {
    const std::uint64_t m = load_le64(in + i * 8);
    v3 ^= m;
    sipround(v0, v1, v2, v3);
    sipround(v0, v1, v2, v3);
    v0 ^= m;
  }

  std::uint64_t b = static_cast<std::uint64_t>(inlen) << 56;
  const unsigned char* tail = in + blocks * 8;
  switch (inlen & 7u) {
    case 7:
      b |= static_cast<std::uint64_t>(tail[6]) << 48;
      [[fallthrough]];
    case 6:
      b |= static_cast<std::uint64_t>(tail[5]) << 40;
      [[fallthrough]];
    case 5:
      b |= static_cast<std::uint64_t>(tail[4]) << 32;
      [[fallthrough]];
    case 4:
      b |= static_cast<std::uint64_t>(tail[3]) << 24;
      [[fallthrough]];
    case 3:
      b |= static_cast<std::uint64_t>(tail[2]) << 16;
      [[fallthrough]];
    case 2:
      b |= static_cast<std::uint64_t>(tail[1]) << 8;
      [[fallthrough]];
    case 1:
      b |= static_cast<std::uint64_t>(tail[0]);
      break;
    case 0:
    default:
      break;
  }

  v3 ^= b;
  sipround(v0, v1, v2, v3);
  sipround(v0, v1, v2, v3);
  v0 ^= b;

  v2 ^= 0xffULL;
  sipround(v0, v1, v2, v3);
  sipround(v0, v1, v2, v3);
  sipround(v0, v1, v2, v3);
  sipround(v0, v1, v2, v3);

  return v0 ^ v1 ^ v2 ^ v3;
}

void skip_json_ws(std::string_view sv, std::size_t& pos) noexcept {
  while (pos < sv.size() && is_ascii_ws(sv[pos])) {
    ++pos;
  }
}

[[nodiscard]] bool parse_json_string_token(std::string_view sv,
                                           std::size_t& pos,
                                           std::string_view& inner_out) noexcept {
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
      inner_out = sv.substr(start, (pos - 1) - start);
      return true;
    }
  }
  return false;
}

[[nodiscard]] bool skip_json_value(std::string_view sv, std::size_t& pos) noexcept {
  skip_json_ws(sv, pos);
  if (pos >= sv.size()) {
    return false;
  }
  const char first = sv[pos];
  if (first == '"') {
    std::string_view unused{};
    return parse_json_string_token(sv, pos, unused);
  }
  if (first == '{' || first == '[') {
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
    if (is_ascii_ws(c) || c == ',' || c == '}' || c == ']') {
      return true;
    }
    ++pos;
  }
  return true;
}

[[nodiscard]] std::string_view extract_first_user_session_anchor(
    std::string_view body) noexcept {
  static constexpr std::size_t kMaxAnchorBytes = 256;
  std::size_t pos = 0;
  skip_json_ws(body, pos);
  if (pos < body.size() && body[pos] == '{') {
    ++pos;
    while (pos < body.size()) {
      skip_json_ws(body, pos);
      if (pos >= body.size() || body[pos] == '}') {
        break;
      }
      std::string_view top_key{};
      if (!parse_json_string_token(body, pos, top_key)) {
        break;
      }
      skip_json_ws(body, pos);
      if (pos >= body.size() || body[pos] != ':') {
        break;
      }
      ++pos;
      skip_json_ws(body, pos);

      if (top_key == "messages" && pos < body.size() && body[pos] == '[') {
        ++pos;
        while (pos < body.size()) {
          skip_json_ws(body, pos);
          if (pos >= body.size() || body[pos] == ']') {
            break;
          }
          if (body[pos] != '{') {
            if (!skip_json_value(body, pos)) {
              break;
            }
          } else {
            ++pos;
            bool is_user = false;
            std::string_view content_span{};
            bool obj_ok = true;
            while (pos < body.size()) {
              skip_json_ws(body, pos);
              if (pos >= body.size()) {
                obj_ok = false;
                break;
              }
              if (body[pos] == '}') {
                ++pos;
                break;
              }
              std::string_view field_key{};
              if (!parse_json_string_token(body, pos, field_key)) {
                obj_ok = false;
                break;
              }
              skip_json_ws(body, pos);
              if (pos >= body.size() || body[pos] != ':') {
                obj_ok = false;
                break;
              }
              ++pos;
              skip_json_ws(body, pos);

              if (field_key == "role" && pos < body.size() && body[pos] == '"') {
                std::string_view role_val{};
                if (!parse_json_string_token(body, pos, role_val)) {
                  obj_ok = false;
                  break;
                }
                if (role_val == "user") {
                  is_user = true;
                }
              } else if (field_key == "content") {
                const std::size_t val_start = pos;
                if (!skip_json_value(body, pos)) {
                  obj_ok = false;
                  break;
                }
                content_span = body.substr(val_start, pos - val_start);
              } else {
                if (!skip_json_value(body, pos)) {
                  obj_ok = false;
                  break;
                }
              }
              skip_json_ws(body, pos);
              if (pos < body.size() && body[pos] == ',') {
                ++pos;
              }
            }
            if (!obj_ok) {
              break;
            }
            if (is_user && !content_span.empty()) {
              return content_span.substr(
                  0, std::min<std::size_t>(content_span.size(), kMaxAnchorBytes));
            }
          }
          skip_json_ws(body, pos);
          if (pos < body.size() && body[pos] == ',') {
            ++pos;
          }
        }
        break;
      }

      if (!skip_json_value(body, pos)) {
        break;
      }
      skip_json_ws(body, pos);
      if (pos < body.size() && body[pos] == ',') {
        ++pos;
      }
    }
  }
  return body.substr(0, std::min<std::size_t>(body.size(), kMaxAnchorBytes));
}

}  // namespace

OpenAiRequestRewriteHook::OpenAiRequestRewriteHook(
    OpenAiRequestRewriteOptions rewrite_opts,
    std::size_t max_json_document_bytes)
    : override_model_(rewrite_opts.override_model),
      reasoning_override_model_(rewrite_opts.reasoning_override_model),
      reasoning_model_suffix_(rewrite_opts.reasoning_model_suffix),
      reasoning_effort_max_(rewrite_opts.reasoning_effort_max),
      max_json_doc_bytes_(max_json_document_bytes) {
  const bool alloc_ok =
      (parser_.allocate(max_json_document_bytes) == simdjson::SUCCESS) &&
      (doc_.allocate(max_json_document_bytes) == simdjson::SUCCESS);
  if (alloc_ok) {
    alignas(64) std::array<std::uint8_t, 2 + simdjson::SIMDJSON_PADDING> warmup{};
    warmup[0] = static_cast<std::uint8_t>('{');
    warmup[1] = static_cast<std::uint8_t>('}');
    simdjson::dom::element d;
    parser_ready_ =
        (parser_.parse_into_document(doc_, warmup.data(), 2, false).get(d) ==
         simdjson::SUCCESS);
  }
}

TransformResult OpenAiRequestRewriteHook::on_request_body(
    std::span<const std::byte> request_body,
    core::SessionArena& /*session_arena*/,
    core::ChunkArena& chunk_arena) noexcept {
  try {
    const std::string_view raw_sv(
        reinterpret_cast<const char*>(request_body.data()), request_body.size());
    // Zero-parse, zero-copy fast path for ordinary non-thinking requests when
    // no unconditional override_model is configured.
    if (override_model_.empty() &&
        raw_sv.find("reasoning_effort") == std::string_view::npos) {
      return TransformResult{request_body, false, true, {}};
    }
    if (!parser_ready_ || raw_sv.size() > max_json_doc_bytes_) {
      return TransformResult{request_body, false, true, {}};
    }

    const std::uint8_t* padded = stage_padded_in_arena(raw_sv, chunk_arena);
    simdjson::dom::element root;
    if (parser_.parse_into_document(doc_, padded, raw_sv.size(), false)
                .get(root) != simdjson::SUCCESS ||
        root.type() != simdjson::dom::element_type::OBJECT) {
      return TransformResult{request_body, false, true, {}};
    }

    const ResolvedRequestMapping mapped = resolve_openai_request_mapping(
        root,
        override_model_,
        reasoning_override_model_,
        reasoning_model_suffix_,
        reasoning_effort_max_,
        chunk_arena);
    if (!mapped.model_changed && !mapped.effort_changed) {
      return TransformResult{request_body, false, true, {}};
    }

    ArenaJsonWriter out(chunk_arena, std::max<std::size_t>(1024, raw_sv.size() + 128));
    out.append_char('{');
    bool first = true;
    bool wrote_model = false;
    for (auto field : simdjson::dom::object(root)) {
      if (!first) {
        out.append_char(',');
      }
      first = false;
      out.append_escaped_string(field.key);
      out.append_char(':');
      if (field.key == "model" && mapped.model_changed) {
        out.append_escaped_string(mapped.model);
        wrote_model = true;
      } else if (field.key == "reasoning_effort" && mapped.effort_changed) {
        out.append_escaped_string(mapped.reasoning_effort);
      } else {
        write_dom_element(field.value, out);
        if (field.key == "model") {
          wrote_model = true;
        }
      }
    }
    if (mapped.model_changed && !wrote_model) {
      if (!first) {
        out.append_char(',');
      }
      out.append_raw("\"model\":");
      out.append_escaped_string(mapped.model);
    }
    out.append_char('}');
    return TransformResult{out.as_byte_span(), true, true, {}};
  } catch (const std::bad_alloc&) {
    return TransformResult{{}, false, false, "chunk_arena_bad_alloc"};
  }
}

std::array<char, 4> derive_session_tool_nonce(
    std::uint64_t key_k0,
    std::uint64_t key_k1,
    std::string_view request_body) noexcept {
  static constexpr char kHex[] = "0123456789abcdef";
  const std::string_view anchor = extract_first_user_session_anchor(request_body);
  const std::uint64_t h = siphash24(key_k0, key_k1, anchor);
  const std::uint16_t low16 = static_cast<std::uint16_t>(h & 0xFFFFu);
  return {
      kHex[(low16 >> 12) & 0x0Fu],
      kHex[(low16 >> 8) & 0x0Fu],
      kHex[(low16 >> 4) & 0x0Fu],
      kHex[low16 & 0x0Fu],
  };
}

void XmlToolTagInterceptFsm::configure_nonce(std::array<char, 4> hex_nonce) noexcept {
  static constexpr std::string_view kOpenPre = "<lexw_call_";
  static constexpr std::string_view kClosePre = "</lexw_call_";
  std::memcpy(open_tag.data(), kOpenPre.data(), kOpenPre.size());
  std::memcpy(open_tag.data() + 11, hex_nonce.data(), 4);
  open_tag[15] = '>';

  std::memcpy(close_tag.data(), kClosePre.data(), kClosePre.size());
  std::memcpy(close_tag.data() + 12, hex_nonce.data(), 4);
  close_tag[16] = '>';
}

PromptToolShimHook::PromptToolShimHook(std::array<char, 4> session_hex_nonce,
                                       std::size_t max_json_document_bytes,
                                       bool emit_non_stream_as_sse,
                                       OpenAiRequestRewriteOptions rewrite_opts)
    : nonce_(session_hex_nonce),
      max_json_doc_bytes_(max_json_document_bytes),
      emit_non_stream_as_sse_(emit_non_stream_as_sse),
      override_model_(rewrite_opts.override_model),
      reasoning_override_model_(rewrite_opts.reasoning_override_model),
      reasoning_model_suffix_(rewrite_opts.reasoning_model_suffix),
      reasoning_effort_max_(rewrite_opts.reasoning_effort_max),
      payload_capture_buf_(XmlToolTagInterceptFsm::kMaxToolPayloadBytes, '\0') {
  fsm_.configure_nonce(nonce_);

  const bool alloc_ok =
      (sse_parser_.allocate(max_json_document_bytes) == simdjson::SUCCESS) &&
      (sse_doc_.allocate(max_json_document_bytes) == simdjson::SUCCESS) &&
      (tool_parser_.allocate(XmlToolTagInterceptFsm::kMaxToolPayloadBytes + 1024) ==
       simdjson::SUCCESS) &&
      (tool_doc_.allocate(XmlToolTagInterceptFsm::kMaxToolPayloadBytes + 1024) ==
       simdjson::SUCCESS);

  if (alloc_ok) {
    alignas(64) std::array<std::uint8_t, 2 + simdjson::SIMDJSON_PADDING> warmup{};
    warmup[0] = static_cast<std::uint8_t>('{');
    warmup[1] = static_cast<std::uint8_t>('}');
    simdjson::dom::element d1;
    simdjson::dom::element d2;
    parsers_ready_ =
        (sse_parser_.parse_into_document(sse_doc_, warmup.data(), 2, false).get(d1) ==
         simdjson::SUCCESS) &&
        (tool_parser_.parse_into_document(tool_doc_, warmup.data(), 2, false).get(d2) ==
         simdjson::SUCCESS);
  }
}

void PromptToolShimHook::reset_stream_state() noexcept {
  fsm_ = XmlToolTagInterceptFsm{};
  fsm_.configure_nonce(nonce_);
  payload_len_ = 0;
  sse_spillover_line_.clear();
  non_stream_json_buf_.clear();
  non_stream_overflowed_ = false;
}

TransformResult PromptToolShimHook::on_request_body(
    std::span<const std::byte> request_body,
    core::SessionArena& /*session_arena*/,
    core::ChunkArena& chunk_arena) noexcept {
  try {
    reset_stream_state();
    if (!parsers_ready_) {
      return TransformResult{{}, false, false, "simdjson_parser_uninitialized"};
    }

    const std::string_view raw_sv(
        reinterpret_cast<const char*>(request_body.data()), request_body.size());
    const std::uint8_t* padded = stage_padded_in_arena(raw_sv, chunk_arena);

    simdjson::dom::element root;
    if (sse_parser_.parse_into_document(sse_doc_, padded, raw_sv.size(), false)
                .get(root) != simdjson::SUCCESS ||
        root.type() != simdjson::dom::element_type::OBJECT) {
      return TransformResult{{}, false, false, "invalid_request_json"};
    }

    ArenaJsonWriter tool_prompt(chunk_arena, 2048);
    simdjson::dom::array tools_arr;
    const bool has_tools =
        (root["tools"].get_array().get(tools_arr) == simdjson::SUCCESS &&
         tools_arr.size() > 0);

    if (has_tools) {
      tool_prompt.append_raw("\n\n[LexWeir Tool Execution Protocol]\n");
      tool_prompt.append_raw(
          "To invoke a tool, wrap strict JSON {\"name\":\"<tool_name>\",\"arguments\":{...}} inside ");
      tool_prompt.append_raw(open_tag_view());
      tool_prompt.append_raw("...");
      tool_prompt.append_raw(close_tag_view());
      tool_prompt.append_raw(
          ". Write normal prose outside these tags. Stop generating immediately after closing the tool call tag; never fabricate or emit <lexw_result_...> yourself. Available tools:\n");

      for (simdjson::dom::element t : tools_arr) {
        simdjson::dom::element fn;
        if (t["function"].get(fn) != simdjson::SUCCESS) {
          fn = t;
        }
        std::string_view tname{};
        if (fn["name"].get_string().get(tname) != simdjson::SUCCESS) {
          continue;
        }
        tool_prompt.append_raw("- ");
        tool_prompt.append_raw(tname);
        std::string_view tdesc{};
        if (fn["description"].get_string().get(tdesc) == simdjson::SUCCESS &&
            !tdesc.empty()) {
          tool_prompt.append_raw(": ");
          tool_prompt.append_raw(tdesc);
        }
        tool_prompt.append_raw(" | params=");
        simdjson::dom::element params;
        if (fn["parameters"].get(params) == simdjson::SUCCESS ||
            fn["input_schema"].get(params) == simdjson::SUCCESS) {
          write_dom_element(params, tool_prompt);
        } else {
          tool_prompt.append_raw("{}");
        }
        tool_prompt.append_char('\n');
      }
    }

    const ResolvedRequestMapping mapped = resolve_openai_request_mapping(
        root,
        override_model_,
        reasoning_override_model_,
        reasoning_model_suffix_,
        reasoning_effort_max_,
        chunk_arena);

    ArenaJsonWriter out(chunk_arena, std::max<std::size_t>(4096, raw_sv.size() + 1024));
    out.append_char('{');
    bool first_top = true;
    bool wrote_model = false;

    for (auto field : simdjson::dom::object(root)) {
      if (field.key == "tools" || field.key == "tool_choice" ||
          field.key == "parallel_tool_calls" || field.key == "messages") {
        continue;
      }
      if (!first_top) {
        out.append_char(',');
      }
      first_top = false;
      out.append_escaped_string(field.key);
      out.append_char(':');
      if (field.key == "model" && mapped.model_changed) {
        out.append_escaped_string(mapped.model);
        wrote_model = true;
      } else if (field.key == "reasoning_effort" && mapped.effort_changed) {
        out.append_escaped_string(mapped.reasoning_effort);
      } else {
        write_dom_element(field.value, out);
        if (field.key == "model") {
          wrote_model = true;
        }
      }
    }
    if (mapped.model_changed && !wrote_model) {
      if (!first_top) {
        out.append_char(',');
      }
      first_top = false;
      out.append_raw("\"model\":");
      out.append_escaped_string(mapped.model);
    }

    if (!first_top) {
      out.append_char(',');
    }
    out.append_raw("\"messages\":[");

    bool first_msg = true;
    bool injected_into_system = false;
    auto emit_comma = [&]() {
      if (!first_msg) {
        out.append_char(',');
      }
      first_msg = false;
    };

    simdjson::dom::array msgs;
    if (root["messages"].get_array().get(msgs) == simdjson::SUCCESS) {
      bool has_sys_msg = false;
      for (simdjson::dom::element m : msgs) {
        std::string_view r{};
        if (m["role"].get_string().get(r) == simdjson::SUCCESS && r == "system") {
          has_sys_msg = true;
          break;
        }
      }

      if (has_tools && !has_sys_msg) {
        emit_comma();
        out.append_raw("{\"role\":\"system\",\"content\":");
        out.append_escaped_string(tool_prompt.as_string_view());
        out.append_char('}');
        injected_into_system = true;
      }

      const std::string_view nonce_sv(nonce_.data(), nonce_.size());

      for (simdjson::dom::element m : msgs) {
        std::string_view role{};
        if (m["role"].get_string().get(role) != simdjson::SUCCESS) {
          continue;
        }

        if (role == "system") {
          std::pmr::vector<char> combined(chunk_arena.resource());
          combined.reserve(tool_prompt.size() + 256);
          simdjson::dom::element ce;
          if (m["content"].get(ce) == simdjson::SUCCESS) {
            append_message_content_text(ce, combined);
          }
          if (has_tools && !injected_into_system) {
            const std::string_view tp = tool_prompt.as_string_view();
            combined.insert(combined.end(), tp.begin(), tp.end());
            injected_into_system = true;
          }
          emit_comma();
          out.append_raw("{\"role\":\"system\",\"content\":");
          out.append_escaped_string(std::string_view(combined.data(), combined.size()));
          out.append_char('}');
          continue;
        }

        if (role == "assistant") {
          std::pmr::vector<char> folded(chunk_arena.resource());
          folded.reserve(512);
          simdjson::dom::element ce;
          if (m["content"].get(ce) == simdjson::SUCCESS) {
            append_message_content_text(ce, folded);
          }
          simdjson::dom::array tcs;
          if (m["tool_calls"].get_array().get(tcs) == simdjson::SUCCESS) {
            for (simdjson::dom::element tc : tcs) {
              std::string_view fn_name{"tool"};
              std::string_view fn_args{"{}"};
              (void)tc["function"]["name"].get_string().get(fn_name);
              (void)tc["function"]["arguments"].get_string().get(fn_args);

              ArenaJsonWriter call_blk(chunk_arena, 256);
              if (!folded.empty()) {
                call_blk.append_char('\n');
              }
              call_blk.append_raw(open_tag_view());
              call_blk.append_raw("{\"name\":");
              call_blk.append_escaped_string(fn_name);
              call_blk.append_raw(",\"arguments\":");
              call_blk.append_raw(fn_args.empty() ? "{}" : fn_args);
              call_blk.append_char('}');
              call_blk.append_raw(close_tag_view());

              const std::string_view sv = call_blk.as_string_view();
              folded.insert(folded.end(), sv.begin(), sv.end());
            }
          }
          emit_comma();
          out.append_raw("{\"role\":\"assistant\",\"content\":");
          out.append_escaped_string(std::string_view(folded.data(), folded.size()));
          out.append_char('}');
          continue;
        }

        if (role == "tool") {
          std::string_view tc_id{"call_0"};
          (void)m["tool_call_id"].get_string().get(tc_id);
          std::pmr::vector<char> tc_text(chunk_arena.resource());
          simdjson::dom::element ce;
          if (m["content"].get(ce) == simdjson::SUCCESS) {
            append_message_content_text(ce, tc_text);
          }
          const std::string_view tc_out(tc_text.data(), tc_text.size());

          ArenaJsonWriter res_blk(chunk_arena, tc_out.size() + 64);
          res_blk.append_raw("<lexw_result_");
          res_blk.append_raw(nonce_sv);
          res_blk.append_raw(" id=\"");
          append_xml_attr_sanitized(res_blk, tc_id);
          res_blk.append_raw("\">");
          res_blk.append_raw(tc_out);
          res_blk.append_raw("</lexw_result_");
          res_blk.append_raw(nonce_sv);
          res_blk.append_char('>');

          emit_comma();
          out.append_raw("{\"role\":\"user\",\"content\":");
          out.append_escaped_string(res_blk.as_string_view());
          out.append_char('}');
          continue;
        }

        emit_comma();
        write_dom_element(m, out);
      }
    }

    out.append_raw("]}");
    return TransformResult{out.as_byte_span(), true, true, {}};
  } catch (const std::bad_alloc&) {
    return TransformResult{{}, false, false, "chunk_arena_bad_alloc"};
  }
}

void PromptToolShimHook::emit_openai_reasoning_chunk(
    std::string_view chunk_id,
    std::string_view model_name,
    std::string_view reasoning_content,
    std::string_view reasoning,
    ArenaJsonWriter& out) noexcept {
  if (reasoning_content.empty() && reasoning.empty()) {
    return;
  }
  out.append_raw("data: {\"id\":");
  out.append_escaped_string(chunk_id);
  out.append_raw(",\"object\":\"chat.completion.chunk\",\"model\":");
  out.append_escaped_string(model_name);
  out.append_raw(",\"choices\":[{\"index\":0,\"delta\":{");
  bool first = true;
  if (!reasoning_content.empty()) {
    out.append_raw("\"reasoning_content\":");
    out.append_escaped_string(reasoning_content);
    first = false;
  }
  if (!reasoning.empty()) {
    if (!first) {
      out.append_char(',');
    }
    out.append_raw("\"reasoning\":");
    out.append_escaped_string(reasoning);
  }
  out.append_raw("},\"finish_reason\":null}]}\n\n");
}

void PromptToolShimHook::emit_openai_text_chunk(
    std::string_view chunk_id,
    std::string_view model_name,
    std::string_view text,
    ArenaJsonWriter& out) noexcept {
  if (text.empty()) {
    return;
  }
  out.append_raw("data: {\"id\":");
  out.append_escaped_string(chunk_id);
  out.append_raw(",\"object\":\"chat.completion.chunk\",\"model\":");
  out.append_escaped_string(model_name);
  out.append_raw(",\"choices\":[{\"index\":0,\"delta\":{\"content\":");
  out.append_escaped_string(text);
  out.append_raw("},\"finish_reason\":null}]}\n\n");
}

void PromptToolShimHook::emit_openai_tool_call_chunk(
    std::string_view chunk_id,
    std::string_view model_name,
    std::uint32_t tool_index,
    std::string_view tool_name,
    std::string_view arguments_json,
    ArenaJsonWriter& out) noexcept {
  out.append_raw("data: {\"id\":");
  out.append_escaped_string(chunk_id);
  out.append_raw(",\"object\":\"chat.completion.chunk\",\"model\":");
  out.append_escaped_string(model_name);
  out.append_raw(",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":");
  out.append_uint64(tool_index);
  out.append_raw(",\"id\":\"call_lexw_");
  out.append_uint64(tool_index + 1);
  out.append_raw("\",\"type\":\"function\",\"function\":{\"name\":");
  out.append_escaped_string(tool_name);
  out.append_raw(",\"arguments\":");
  out.append_escaped_string(arguments_json);
  out.append_raw("}}]},\"finish_reason\":null}]}\n\n");
}

void PromptToolShimHook::flush_residual_buffers_as_text(
    std::string_view chunk_id,
    std::string_view model_name,
    ArenaJsonWriter& out) noexcept {
  if (fsm_.flushed_eof_residuals) {
    return;
  }
  if (fsm_.state == XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination) {
    fsm_.hold_len = 0;
    payload_len_ = 0;
    fsm_.flushed_eof_residuals = true;
    return;
  }
  if (fsm_.state == XmlToolTagInterceptFsm::State::kMatchingOpenTag &&
      fsm_.hold_len > 0) {
    if (fsm_.emitted_tool_calls > 0) {
      fsm_.hold_len = 0;
      fsm_.state = XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination;
    } else {
      emit_openai_text_chunk(
          chunk_id,
          model_name,
          std::string_view(fsm_.hold_buf.data(), fsm_.hold_len),
          out);
      fsm_.hold_len = 0;
      fsm_.state = XmlToolTagInterceptFsm::State::kStreamingText;
    }
  } else if (fsm_.state == XmlToolTagInterceptFsm::State::kCapturingToolPayload) {
    if (fsm_.emitted_tool_calls > 0) {
      payload_len_ = 0;
      fsm_.state = XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination;
    } else {
      emit_openai_text_chunk(chunk_id, model_name, open_tag_view(), out);
      if (payload_len_ > 0) {
        emit_openai_text_chunk(
            chunk_id,
            model_name,
            std::string_view(payload_capture_buf_.data(), payload_len_),
            out);
        payload_len_ = 0;
      }
      fsm_.state = XmlToolTagInterceptFsm::State::kStreamingText;
    }
  }
  fsm_.flushed_eof_residuals = true;
}

void PromptToolShimHook::feed_content_text(
    std::string_view chunk_id,
    std::string_view model_name,
    std::string_view delta_text,
    core::ChunkArena& chunk_arena,
    ArenaJsonWriter& out) noexcept {
  if (fsm_.state == XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination) {
    return;
  }

  std::pmr::vector<char> safe_text(chunk_arena.resource());
  safe_text.reserve(delta_text.size() + 32);

  const std::string_view open_sv = open_tag_view();
  const std::string_view close_sv = close_tag_view();

  for (std::size_t i = 0; i < delta_text.size(); ++i) {
    const char c = delta_text[i];

  reprocess_char:
    if (fsm_.state == XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination) {
      break;
    }

    if (fsm_.state == XmlToolTagInterceptFsm::State::kStreamingText) {
      if (fsm_.emitted_tool_calls > 0) {
        if (c == '<') {
          fsm_.hold_buf[0] = '<';
          fsm_.hold_len = 1;
          fsm_.state = XmlToolTagInterceptFsm::State::kMatchingOpenTag;
        } else if (!is_ascii_ws(c)) {
          fsm_.state = XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination;
          break;
        }
        continue;
      }
      if (c != '<') {
        safe_text.push_back(c);
      } else {
        fsm_.hold_buf[0] = '<';
        fsm_.hold_len = 1;
        fsm_.state = XmlToolTagInterceptFsm::State::kMatchingOpenTag;
      }
      continue;
    }

    if (fsm_.state == XmlToolTagInterceptFsm::State::kMatchingOpenTag) {
      if (c == open_sv[fsm_.hold_len]) {
        fsm_.hold_buf[fsm_.hold_len++] = c;
        if (fsm_.hold_len == open_sv.size()) {
          if (!safe_text.empty()) {
            emit_openai_text_chunk(
                chunk_id,
                model_name,
                std::string_view(safe_text.data(), safe_text.size()),
                out);
            safe_text.clear();
          }
          fsm_.hold_len = 0;
          payload_len_ = 0;
          fsm_.state = XmlToolTagInterceptFsm::State::kCapturingToolPayload;
        }
      } else {
        if (fsm_.emitted_tool_calls > 0) {
          fsm_.hold_len = 0;
          fsm_.state = XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination;
          break;
        }
        safe_text.insert(
            safe_text.end(), fsm_.hold_buf.data(), fsm_.hold_buf.data() + fsm_.hold_len);
        fsm_.hold_len = 0;
        fsm_.state = XmlToolTagInterceptFsm::State::kStreamingText;
        goto reprocess_char;
      }
      continue;
    }

    if (fsm_.state == XmlToolTagInterceptFsm::State::kCapturingToolPayload) {
      if (payload_len_ >= XmlToolTagInterceptFsm::kMaxToolPayloadBytes) {
        if (fsm_.emitted_tool_calls > 0) {
          payload_len_ = 0;
          fsm_.state = XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination;
          break;
        }
        safe_text.insert(safe_text.end(), open_sv.begin(), open_sv.end());
        safe_text.insert(
            safe_text.end(),
            payload_capture_buf_.data(),
            payload_capture_buf_.data() + payload_len_);
        safe_text.push_back(c);
        payload_len_ = 0;
        fsm_.state = XmlToolTagInterceptFsm::State::kStreamingText;
        continue;
      }

      payload_capture_buf_[payload_len_++] = c;

      if (payload_len_ >= close_sv.size() &&
          std::memcmp(
              payload_capture_buf_.data() + (payload_len_ - close_sv.size()),
              close_sv.data(),
              close_sv.size()) == 0) {
        const std::size_t json_len = payload_len_ - close_sv.size();
        const std::string_view raw_tool_json(payload_capture_buf_.data(), json_len);

        const std::uint8_t* padded_tool = stage_padded_in_arena(raw_tool_json, chunk_arena);
        simdjson::dom::element tool_obj;
        std::string_view tool_name{};
        simdjson::dom::element args_elem;

        const bool valid_tool_json =
            (tool_parser_.parse_into_document(tool_doc_, padded_tool, json_len, false)
                 .get(tool_obj) == simdjson::SUCCESS) &&
            (tool_obj.type() == simdjson::dom::element_type::OBJECT) &&
            (tool_obj["name"].get_string().get(tool_name) == simdjson::SUCCESS) &&
            (!tool_name.empty()) &&
            (tool_obj["arguments"].get(args_elem) == simdjson::SUCCESS) &&
            (args_elem.type() == simdjson::dom::element_type::OBJECT);

        if (valid_tool_json) {
          if (!safe_text.empty()) {
            emit_openai_text_chunk(
                chunk_id,
                model_name,
                std::string_view(safe_text.data(), safe_text.size()),
                out);
            safe_text.clear();
          }
          ArenaJsonWriter args_writer(chunk_arena, json_len + 16);
          write_dom_element(args_elem, args_writer);

          const std::uint32_t idx = fsm_.emitted_tool_calls++;
          emit_openai_tool_call_chunk(
              chunk_id, model_name, idx, tool_name, args_writer.as_string_view(), out);
          payload_len_ = 0;
          fsm_.state = XmlToolTagInterceptFsm::State::kStreamingText;
        } else {
          if (fsm_.emitted_tool_calls > 0) {
            payload_len_ = 0;
            fsm_.state = XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination;
            break;
          }
          safe_text.insert(safe_text.end(), open_sv.begin(), open_sv.end());
          safe_text.insert(safe_text.end(), raw_tool_json.begin(), raw_tool_json.end());
          safe_text.insert(safe_text.end(), close_sv.begin(), close_sv.end());
          payload_len_ = 0;
          fsm_.state = XmlToolTagInterceptFsm::State::kStreamingText;
        }
      }
    }
  }

  if (!safe_text.empty()) {
    emit_openai_text_chunk(
        chunk_id,
        model_name,
        std::string_view(safe_text.data(), safe_text.size()),
        out);
  }
}

void PromptToolShimHook::process_sse_line(
    std::string_view raw_line,
    core::ChunkArena& chunk_arena,
    ArenaJsonWriter& out) noexcept {
  const std::string_view line = trim_cr_and_spaces(raw_line);
  if (line.empty()) {
    return;
  }
  if (line.front() == ':') {
    out.append_raw(line);
    out.append_raw("\n\n");
    return;
  }

  static constexpr std::string_view kDataPrefix = "data:";
  if (line.rfind(kDataPrefix, 0) != 0) {
    return;
  }
  const std::string_view payload = trim_cr_and_spaces(line.substr(kDataPrefix.size()));
  if (payload.empty()) {
    return;
  }
  if (payload == "[DONE]") {
    flush_residual_buffers_as_text(
        std::string_view(last_chunk_id_buf_.data(), last_chunk_id_len_),
        std::string_view(last_model_buf_.data(), last_model_len_),
        out);
    out.append_raw("data: [DONE]\n\n");
    fsm_.saw_done = true;
    return;
  }

  const std::uint8_t* padded = stage_padded_in_arena(payload, chunk_arena);
  simdjson::dom::element chunk;
  if (sse_parser_.parse_into_document(sse_doc_, padded, payload.size(), false)
              .get(chunk) != simdjson::SUCCESS ||
      chunk.type() != simdjson::dom::element_type::OBJECT) {
    return;
  }

  std::string_view chunk_id{"chatcmpl_lexw_shim"};
  std::string_view model_name{"gemini-web"};
  if (chunk["id"].get_string().get(chunk_id) == simdjson::SUCCESS && !chunk_id.empty()) {
    last_chunk_id_len_ = std::min(chunk_id.size(), last_chunk_id_buf_.size());
    std::memcpy(last_chunk_id_buf_.data(), chunk_id.data(), last_chunk_id_len_);
  }
  if (chunk["model"].get_string().get(model_name) == simdjson::SUCCESS &&
      !model_name.empty()) {
    last_model_len_ = std::min(model_name.size(), last_model_buf_.size());
    std::memcpy(last_model_buf_.data(), model_name.data(), last_model_len_);
  }

  simdjson::dom::array choices;
  if (chunk["choices"].get_array().get(choices) != simdjson::SUCCESS ||
      choices.size() == 0) {
    out.append_raw("data: ");
    out.append_raw(payload);
    out.append_raw("\n\n");
    return;
  }

  simdjson::dom::element c0 = choices.at(0);
  std::string_view delta_reasoning_content{};
  const bool has_reasoning_content =
      (c0["delta"]["reasoning_content"].get_string().get(delta_reasoning_content) ==
           simdjson::SUCCESS &&
       !delta_reasoning_content.empty());
  std::string_view delta_reasoning{};
  const bool has_reasoning =
      (c0["delta"]["reasoning"].get_string().get(delta_reasoning) ==
           simdjson::SUCCESS &&
       !delta_reasoning.empty());

  std::string_view delta_content{};
  const bool has_content =
      (c0["delta"]["content"].get_string().get(delta_content) == simdjson::SUCCESS &&
       !delta_content.empty());

  std::string_view finish_reason{};
  const bool has_finish =
      (c0["finish_reason"].get_string().get(finish_reason) == simdjson::SUCCESS &&
       !finish_reason.empty());

  if (!has_content && !has_finish) {
    out.append_raw("data: ");
    out.append_raw(payload);
    out.append_raw("\n\n");
    return;
  }

  if (has_reasoning_content || has_reasoning) {
    emit_openai_reasoning_chunk(
        chunk_id, model_name, delta_reasoning_content, delta_reasoning, out);
  }

  if (has_content) {
    feed_content_text(chunk_id, model_name, delta_content, chunk_arena, out);
  }

  if (has_finish) {
    flush_residual_buffers_as_text(chunk_id, model_name, out);

    const std::string_view effective_reason =
        (fsm_.emitted_tool_calls > 0 && finish_reason == "stop")
            ? std::string_view("tool_calls")
            : finish_reason;

    out.append_raw("data: {\"id\":");
    out.append_escaped_string(chunk_id);
    out.append_raw(",\"object\":\"chat.completion.chunk\",\"model\":");
    out.append_escaped_string(model_name);
    out.append_raw(",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":");
    out.append_escaped_string(effective_reason);
    out.append_raw("}]");
    simdjson::dom::element usage;
    if (chunk["usage"].get(usage) == simdjson::SUCCESS) {
      out.append_raw(",\"usage\":");
      write_dom_element(usage, out);
    }
    out.append_raw("}\n\n");
    return;
  }

  simdjson::dom::element usage;
  if (chunk["usage"].get(usage) == simdjson::SUCCESS) {
    out.append_raw("data: {\"id\":");
    out.append_escaped_string(chunk_id);
    out.append_raw(",\"object\":\"chat.completion.chunk\",\"model\":");
    out.append_escaped_string(model_name);
    out.append_raw(",\"choices\":[],\"usage\":");
    write_dom_element(usage, out);
    out.append_raw("}\n\n");
  }
}

TransformResult PromptToolShimHook::finalize_non_stream_json_response(
    core::ChunkArena& chunk_arena) noexcept {
  try {
    if (non_stream_json_buf_.empty() || non_stream_overflowed_) {
      return TransformResult{{}, true, true, {}};
    }

    const std::string_view raw_json(
        non_stream_json_buf_.data(), non_stream_json_buf_.size());
    const std::string_view open_sv = open_tag_view();
    const std::string_view close_sv = close_tag_view();

    auto copy_verbatim = [&]() -> TransformResult {
      auto* mem = static_cast<std::byte*>(
          chunk_arena.resource()->allocate(raw_json.size(), 8));
      std::memcpy(mem, raw_json.data(), raw_json.size());
      return TransformResult{
          std::span<const std::byte>(mem, raw_json.size()), true, true, {}};
    };

    const std::uint8_t* padded = stage_padded_in_arena(raw_json, chunk_arena);
    simdjson::dom::element root;
    if (sse_parser_.parse_into_document(sse_doc_, padded, raw_json.size(), false)
                .get(root) != simdjson::SUCCESS ||
        root.type() != simdjson::dom::element_type::OBJECT) {
      return copy_verbatim();
    }

    simdjson::dom::array choices;
    if (root["choices"].get_array().get(choices) != simdjson::SUCCESS ||
        choices.size() == 0) {
      return copy_verbatim();
    }

    std::string_view chunk_id{"chatcmpl_lexw_shim"};
    std::string_view model_name{"gemini-web"};
    (void)root["id"].get_string().get(chunk_id);
    (void)root["model"].get_string().get(model_name);

    std::string_view content_sv{};
    const bool has_str_content =
        (choices.at(0)["message"]["content"].get_string().get(content_sv) ==
         simdjson::SUCCESS);
    std::string_view msg_reasoning_content{};
    const bool has_msg_reasoning_content =
        (choices.at(0)["message"]["reasoning_content"]
             .get_string()
             .get(msg_reasoning_content) == simdjson::SUCCESS &&
         !msg_reasoning_content.empty());
    std::string_view msg_reasoning{};
    const bool has_msg_reasoning =
        (choices.at(0)["message"]["reasoning"].get_string().get(msg_reasoning) ==
             simdjson::SUCCESS &&
         !msg_reasoning.empty());

    // When chained ahead of ProtocolBridgeHook (e.g. Claude Code Anthropic client),
    // convert the non-streaming OpenAI response into synthetic OpenAI SSE frames
    // through feed_content_text() so ProtocolBridgeHook emits valid Anthropic events!
    if (emit_non_stream_as_sse_) {
      ArenaJsonWriter sse_out(chunk_arena, raw_json.size() + 512);
      if (has_msg_reasoning_content || has_msg_reasoning) {
        emit_openai_reasoning_chunk(
            chunk_id, model_name, msg_reasoning_content, msg_reasoning, sse_out);
      }
      if (has_str_content && !content_sv.empty()) {
        feed_content_text(chunk_id, model_name, content_sv, chunk_arena, sse_out);
      }
      flush_residual_buffers_as_text(chunk_id, model_name, sse_out);
      const std::string_view eff_reason =
          (fsm_.emitted_tool_calls > 0) ? "tool_calls" : "stop";
      sse_out.append_raw("data: {\"id\":");
      sse_out.append_escaped_string(chunk_id);
      sse_out.append_raw(",\"object\":\"chat.completion.chunk\",\"model\":");
      sse_out.append_escaped_string(model_name);
      sse_out.append_raw(",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":");
      sse_out.append_escaped_string(eff_reason);
      sse_out.append_raw("}]");
      simdjson::dom::element usage;
      if (root["usage"].get(usage) == simdjson::SUCCESS) {
        sse_out.append_raw(",\"usage\":");
        write_dom_element(usage, sse_out);
      }
      sse_out.append_raw("}\n\ndata: [DONE]\n\n");
      return TransformResult{sse_out.as_byte_span(), true, true, {}};
    }

    if (!has_str_content || content_sv.find(open_sv) == std::string_view::npos) {
      return copy_verbatim();
    }

    struct ParsedCall {
      std::string_view name;
      std::string_view args_json;
    };
    std::pmr::vector<ParsedCall> calls(chunk_arena.resource());
    std::pmr::vector<char> clean_prose(chunk_arena.resource());
    clean_prose.reserve(content_sv.size());

    std::size_t cursor = 0;
    while (cursor < content_sv.size()) {
      const std::size_t open_pos = content_sv.find(open_sv, cursor);
      if (open_pos == std::string_view::npos) {
        if (fsm_.emitted_tool_calls > 0) {
          fsm_.state = XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination;
          break;
        }
        const std::string_view rest = content_sv.substr(cursor);
        clean_prose.insert(clean_prose.end(), rest.begin(), rest.end());
        break;
      }
      const std::string_view before = content_sv.substr(cursor, open_pos - cursor);
      if (fsm_.emitted_tool_calls > 0) {
        bool has_non_ws = false;
        for (char ch : before) {
          if (!is_ascii_ws(ch)) {
            has_non_ws = true;
            break;
          }
        }
        if (has_non_ws) {
          fsm_.state = XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination;
          break;
        }
      } else {
        clean_prose.insert(clean_prose.end(), before.begin(), before.end());
      }

      const std::size_t payload_start = open_pos + open_sv.size();
      const std::size_t close_pos = content_sv.find(close_sv, payload_start);
      if (close_pos == std::string_view::npos) {
        if (fsm_.emitted_tool_calls > 0) {
          fsm_.state = XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination;
          break;
        }
        const std::string_view rest = content_sv.substr(open_pos);
        clean_prose.insert(clean_prose.end(), rest.begin(), rest.end());
        break;
      }

      const std::string_view raw_tool =
          content_sv.substr(payload_start, close_pos - payload_start);
      bool ok_call = false;
      if (raw_tool.size() <= XmlToolTagInterceptFsm::kMaxToolPayloadBytes) {
        const std::uint8_t* pt = stage_padded_in_arena(raw_tool, chunk_arena);
        simdjson::dom::element tobj;
        std::string_view tname{};
        simdjson::dom::element targs;
        if (tool_parser_.parse_into_document(tool_doc_, pt, raw_tool.size(), false)
                    .get(tobj) == simdjson::SUCCESS &&
            tobj.type() == simdjson::dom::element_type::OBJECT &&
            tobj["name"].get_string().get(tname) == simdjson::SUCCESS &&
            !tname.empty() &&
            tobj["arguments"].get(targs) == simdjson::SUCCESS &&
            targs.type() == simdjson::dom::element_type::OBJECT) {
          auto* name_mem = static_cast<char*>(
              chunk_arena.resource()->allocate(tname.size(), 1));
          std::memcpy(name_mem, tname.data(), tname.size());

          ArenaJsonWriter aw(chunk_arena, raw_tool.size() + 16);
          write_dom_element(targs, aw);
          calls.push_back(ParsedCall{
              std::string_view(name_mem, tname.size()), aw.as_string_view()});
          ++fsm_.emitted_tool_calls;
          ok_call = true;
        }
      }

      if (!ok_call) {
        if (fsm_.emitted_tool_calls > 0) {
          fsm_.state = XmlToolTagInterceptFsm::State::kDrainingPostToolHallucination;
          break;
        }
        const std::string_view verbatim =
            content_sv.substr(open_pos, (close_pos + close_sv.size()) - open_pos);
        clean_prose.insert(clean_prose.end(), verbatim.begin(), verbatim.end());
      }
      cursor = close_pos + close_sv.size();
    }

    if (calls.empty()) {
      return copy_verbatim();
    }

    ArenaJsonWriter out(chunk_arena, raw_json.size() + 512);
    out.append_char('{');
    bool first_top = true;
    for (auto field : simdjson::dom::object(root)) {
      if (field.key == "choices") {
        continue;
      }
      if (!first_top) {
        out.append_char(',');
      }
      first_top = false;
      out.append_escaped_string(field.key);
      out.append_char(':');
      write_dom_element(field.value, out);
    }
    if (!first_top) {
      out.append_char(',');
    }
    out.append_raw("\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",");
    if (has_msg_reasoning_content) {
      out.append_raw("\"reasoning_content\":");
      out.append_escaped_string(msg_reasoning_content);
      out.append_char(',');
    }
    if (has_msg_reasoning) {
      out.append_raw("\"reasoning\":");
      out.append_escaped_string(msg_reasoning);
      out.append_char(',');
    }
    out.append_raw("\"content\":");
    const std::string_view prose_sv(clean_prose.data(), clean_prose.size());
    if (prose_sv.empty()) {
      out.append_raw("null");
    } else {
      out.append_escaped_string(prose_sv);
    }
    out.append_raw(",\"tool_calls\":[");
    for (std::size_t idx = 0; idx < calls.size(); ++idx) {
      if (idx > 0) {
        out.append_char(',');
      }
      out.append_raw("{\"id\":\"call_lexw_");
      out.append_uint64(idx + 1);
      out.append_raw("\",\"type\":\"function\",\"function\":{\"name\":");
      out.append_escaped_string(calls[idx].name);
      out.append_raw(",\"arguments\":");
      out.append_escaped_string(calls[idx].args_json);
      out.append_raw("}}");
    }
    out.append_raw("]},\"finish_reason\":\"tool_calls\"}]}");
    return TransformResult{out.as_byte_span(), true, true, {}};
  } catch (const std::bad_alloc&) {
    return TransformResult{{}, false, false, "chunk_arena_bad_alloc"};
  }
}

TransformResult PromptToolShimHook::on_response_chunk(
    std::span<const std::byte> upstream_chunk,
    core::SessionArena& /*session_arena*/,
    core::ChunkArena& chunk_arena) noexcept {
  if (!parsers_ready_) {
    return TransformResult{{}, false, false, "simdjson_parser_uninitialized"};
  }

  const auto* bytes = reinterpret_cast<const char*>(upstream_chunk.data());
  const std::size_t n = upstream_chunk.size();

  if (fsm_.resp_format == XmlToolTagInterceptFsm::ResponseFormat::kUndecided) {
    for (std::size_t i = 0; i < n; ++i) {
      const char c = bytes[i];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        continue;
      }
      fsm_.resp_format =
          (c == '{') ? XmlToolTagInterceptFsm::ResponseFormat::kNonStreamJson
                     : XmlToolTagInterceptFsm::ResponseFormat::kSse;
      break;
    }
    if (fsm_.resp_format == XmlToolTagInterceptFsm::ResponseFormat::kUndecided) {
      return TransformResult{{}, true, true, {}};
    }
  }

  if (fsm_.resp_format == XmlToolTagInterceptFsm::ResponseFormat::kNonStreamJson) {
    try {
      if (non_stream_overflowed_) {
        if (emit_non_stream_as_sse_) {
          return TransformResult{{}, false, false, "non_stream_json_exceeds_max_bytes"};
        }
        return TransformResult{upstream_chunk, false, true, {}};
      }
      if (n <= max_json_doc_bytes_ &&
          non_stream_json_buf_.size() <= max_json_doc_bytes_ - n) {
        non_stream_json_buf_.insert(non_stream_json_buf_.end(), bytes, bytes + n);
        return TransformResult{{}, true, true, {}};
      }
      if (emit_non_stream_as_sse_) {
        return TransformResult{{}, false, false, "non_stream_json_exceeds_max_bytes"};
      }
      non_stream_overflowed_ = true;
      const std::size_t total = non_stream_json_buf_.size() + n;
      auto* mem = static_cast<std::byte*>(
          chunk_arena.resource()->allocate(total, 8));
      if (!non_stream_json_buf_.empty()) {
        std::memcpy(mem, non_stream_json_buf_.data(), non_stream_json_buf_.size());
      }
      std::memcpy(mem + non_stream_json_buf_.size(), bytes, n);
      non_stream_json_buf_.clear();
      return TransformResult{std::span<const std::byte>(mem, total), true, true, {}};
    } catch (const std::bad_alloc&) {
      return TransformResult{{}, false, false, "non_stream_bad_alloc"};
    }
  }

  try {
    ArenaJsonWriter out(chunk_arena, 8192);
    for (std::size_t i = 0; i < n; ++i) {
      const char c = bytes[i];
      if (c == '\n') {
        if (!sse_spillover_line_.empty()) {
          if (!fsm_.sse_line_overflowed) {
            process_sse_line(sse_spillover_line_, chunk_arena, out);
          }
          sse_spillover_line_.clear();
        } else if (!fsm_.sse_line_overflowed && fsm_.sse_line_len > 0) {
          process_sse_line(
              std::string_view(fsm_.sse_line_buf.data(), fsm_.sse_line_len),
              chunk_arena,
              out);
        }
        fsm_.sse_line_len = 0;
        fsm_.sse_line_overflowed = false;
      } else {
        if (sse_spillover_line_.empty() &&
            fsm_.sse_line_len < XmlToolTagInterceptFsm::kMaxSseLineBytes) {
          fsm_.sse_line_buf[fsm_.sse_line_len++] = c;
        } else if (!fsm_.sse_line_overflowed) {
          if (sse_spillover_line_.empty()) {
            sse_spillover_line_.assign(
                fsm_.sse_line_buf.data(), fsm_.sse_line_len);
            fsm_.sse_line_len = 0;
          }
          if (sse_spillover_line_.size() < max_json_doc_bytes_) {
            sse_spillover_line_.push_back(c);
          } else {
            fsm_.sse_line_overflowed = true;
            sse_spillover_line_.clear();
          }
        }
      }
    }
    return TransformResult{out.as_byte_span(), true, true, {}};
  } catch (const std::bad_alloc&) {
    return TransformResult{{}, false, false, "sse_chunk_bad_alloc"};
  }
}

TransformResult PromptToolShimHook::on_response_end(
    core::SessionArena& /*session_arena*/,
    core::ChunkArena& chunk_arena) noexcept {
  if (fsm_.resp_format == XmlToolTagInterceptFsm::ResponseFormat::kNonStreamJson) {
    return finalize_non_stream_json_response(chunk_arena);
  }

  try {
    ArenaJsonWriter out(chunk_arena, 1024);
    if (!sse_spillover_line_.empty() && !fsm_.sse_line_overflowed) {
      process_sse_line(sse_spillover_line_, chunk_arena, out);
      sse_spillover_line_.clear();
    } else if (!fsm_.sse_line_overflowed && fsm_.sse_line_len > 0) {
      process_sse_line(
          std::string_view(fsm_.sse_line_buf.data(), fsm_.sse_line_len),
          chunk_arena,
          out);
      fsm_.sse_line_len = 0;
    }
    flush_residual_buffers_as_text(
        std::string_view(last_chunk_id_buf_.data(), last_chunk_id_len_),
        std::string_view(last_model_buf_.data(), last_model_len_),
        out);
    return TransformResult{out.as_byte_span(), true, true, {}};
  } catch (const std::bad_alloc&) {
    return TransformResult{{}, false, false, "sse_end_bad_alloc"};
  }
}

}  // namespace lexweir::pipeline
