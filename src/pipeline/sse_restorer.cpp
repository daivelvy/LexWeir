#include "pipeline/sse_restorer.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory_resource>
#include <string_view>
#include <vector>

namespace lexweir::pipeline {
namespace {

[[nodiscard]] constexpr bool is_hex_digit(unsigned char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

[[nodiscard]] bool is_valid_placeholder_prefix(std::string_view sv) noexcept {
  if (sv.empty() || sv.size() > kSecretPlaceholderLength) {
    return false;
  }
  constexpr std::string_view kPrefix = magic_token_prefix();  // "__LEXW_SEC_" (11B)
  const std::size_t prefix_check = std::min(sv.size(), kPrefix.size());
  for (std::size_t i = 0; i < prefix_check; ++i) {
    if (sv[i] != kPrefix[i]) {
      return false;
    }
  }
  if (sv.size() <= 11) {
    return true;
  }
  const std::size_t hex_end = std::min<std::size_t>(sv.size(), 15);
  for (std::size_t i = 11; i < hex_end; ++i) {
    if (!is_hex_digit(static_cast<unsigned char>(sv[i]))) {
      return false;
    }
  }
  if (sv.size() == kSecretPlaceholderLength) {
    return sv[15] == '_';
  }
  return true;
}

// Secondary JSON string escaping (without surrounding quotes) for inner JSON
// fragment channels (`input_json_delta` and `function.arguments`).
void append_inner_json_escaped(std::string_view raw, std::pmr::vector<char>& dst) {
  static constexpr char kHex[] = "0123456789abcdef";
  for (unsigned char uc : raw) {
    switch (uc) {
      case '"':
        dst.push_back('\\');
        dst.push_back('"');
        break;
      case '\\':
        dst.push_back('\\');
        dst.push_back('\\');
        break;
      case '\b':
        dst.push_back('\\');
        dst.push_back('b');
        break;
      case '\f':
        dst.push_back('\\');
        dst.push_back('f');
        break;
      case '\n':
        dst.push_back('\\');
        dst.push_back('n');
        break;
      case '\r':
        dst.push_back('\\');
        dst.push_back('r');
        break;
      case '\t':
        dst.push_back('\\');
        dst.push_back('t');
        break;
      default:
        if (uc < 0x20) {
          dst.push_back('\\');
          dst.push_back('u');
          dst.push_back('0');
          dst.push_back('0');
          dst.push_back(kHex[(uc >> 4) & 0x0Fu]);
          dst.push_back(kHex[uc & 0x0Fu]);
        } else {
          dst.push_back(static_cast<char>(uc));
        }
        break;
    }
  }
}

[[nodiscard]] std::string_view trim_leading_ws(std::string_view sv) noexcept {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
    sv.remove_prefix(1);
  }
  return sv;
}

[[nodiscard]] std::string_view trim_ws(std::string_view sv) noexcept {
  sv = trim_leading_ws(sv);
  while (!sv.empty() &&
         (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
    sv.remove_suffix(1);
  }
  return sv;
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
      if (elem.get_int64().get(iv) == simdjson::SUCCESS) {
        out.append_int64(iv);
      } else {
        out.append_char('0');
      }
      break;
    }
    case simdjson::dom::element_type::UINT64: {
      std::uint64_t uv = 0;
      if (elem.get_uint64().get(uv) == simdjson::SUCCESS) {
        out.append_uint64(uv);
      } else {
        out.append_char('0');
      }
      break;
    }
    case simdjson::dom::element_type::DOUBLE: {
      double dv = 0.0;
      if (elem.get_double().get(dv) == simdjson::SUCCESS) {
        out.append_double(dv);
      } else {
        out.append_char('0');
      }
      break;
    }
    case simdjson::dom::element_type::BOOL: {
      bool bv = false;
      if (elem.get_bool().get(bv) == simdjson::SUCCESS) {
        out.append_bool(bv);
      } else {
        out.append_raw("false");
      }
      break;
    }
    case simdjson::dom::element_type::NULL_VALUE:
      out.append_raw("null");
      break;
    default:
      out.append_raw("null");
      break;
  }
}

void write_line_ending(bool had_cr, bool has_newline, ArenaJsonWriter& out) {
  if (had_cr) {
    out.append_char('\r');
  }
  if (has_newline) {
    out.append_char('\n');
  }
}

}  // namespace

void ChannelHoldState::set_openai_context(std::string_view id,
                                          std::string_view model,
                                          std::uint32_t idx) noexcept {
  block_index = idx;
  if (!id.empty()) {
    chunk_id_len = std::min(id.size(), chunk_id.size());
    std::memcpy(chunk_id.data(), id.data(), chunk_id_len);
  }
  if (!model.empty()) {
    model_name_len = std::min(model.size(), model_name.size());
    std::memcpy(model_name.data(), model.data(), model_name_len);
  }
  active = true;
}

HoldBackRestorer::HoldBackRestorer(const SecretVault& vault,
                                   std::size_t max_json_document_bytes)
    : vault_(vault),
      max_json_doc_bytes_(std::min(max_json_document_bytes, kMaxSseLineBytes)) {
  if (parser_.allocate(max_json_doc_bytes_) == simdjson::SUCCESS &&
      doc_.allocate(max_json_doc_bytes_) == simdjson::SUCCESS) {
    // Eagerly warm up simdjson once at construction so steady-state SSE chunk
    // parsing executes with 0 global heap allocations.
    alignas(64) std::array<std::uint8_t, 2 + simdjson::SIMDJSON_PADDING> warmup{};
    warmup[0] = static_cast<std::uint8_t>('{');
    warmup[1] = static_cast<std::uint8_t>('}');
    simdjson::dom::element dummy;
    parser_ready_ =
        (parser_.parse_into_document(doc_, warmup.data(), 2, /*realloc_if_needed=*/false)
             .get(dummy) == simdjson::SUCCESS);
  }
}

void HoldBackRestorer::reset() noexcept {
  line_len_ = 0;
  line_overflowed_ = false;
  saw_anthropic_event_line_ = false;
  pending_anthropic_delta_event_ = false;
  pending_anthropic_delta_event_had_cr_ = false;
  restored_placeholders_ = 0;
  channel_restored_counts_.fill(0);
  unknown_placeholders_passthrough_ = 0;
  holdback_flushes_ = 0;
  max_hold_bytes_observed_ = 0;
  for (auto& ch : channels_) {
    ch = ChannelHoldState{};
  }
}

void HoldBackRestorer::feed_channel_text(RestoreChannel channel,
                                         std::string_view incoming,
                                         bool inner_json_escape,
                                         std::pmr::vector<char>& out_text) noexcept {
  ChannelHoldState& ch = channels_[static_cast<std::size_t>(channel)];
  std::size_t pos = 0;
  const std::size_t n = incoming.size();

  while (pos < n) {
    // Fast path when hold_buf is empty: scan straight to the next '_' trigger byte.
    if (ch.hold_len == 0) {
      const void* found = std::memchr(incoming.data() + pos, '_', n - pos);
      if (found == nullptr) {
        out_text.insert(out_text.end(), incoming.data() + pos, incoming.data() + n);
        return;
      }
      const std::size_t idx =
          static_cast<std::size_t>(static_cast<const char*>(found) - incoming.data());
      if (idx > pos) {
        out_text.insert(out_text.end(), incoming.data() + pos, incoming.data() + idx);
      }
      pos = idx;
    }

    const char c = incoming[pos++];
    ch.hold_buf[ch.hold_len++] = c;
    if (ch.hold_len > max_hold_bytes_observed_) {
      max_hold_bytes_observed_ = static_cast<std::uint32_t>(ch.hold_len);
    }

    std::string_view held(ch.hold_buf.data(), ch.hold_len);
    if (is_valid_placeholder_prefix(held)) {
      if (ch.hold_len == kSecretPlaceholderLength) {
        const auto secret = vault_.lookup(held);
        if (secret.has_value()) {
          if (inner_json_escape) {
            append_inner_json_escaped(*secret, out_text);
          } else {
            out_text.insert(out_text.end(), secret->begin(), secret->end());
          }
          ++restored_placeholders_;
          ++channel_restored_counts_[static_cast<std::size_t>(channel)];
        } else {
          out_text.insert(out_text.end(), held.begin(), held.end());
          ++unknown_placeholders_passthrough_;
        }
        ch.hold_len = 0;
      } else if (ch.hold_len > ChannelHoldState::kMaxHoldPrefixLen) {
        // Defensive guard if kMaxHoldPrefixLen is narrowed (e.g. during ablation)
        out_text.push_back(ch.hold_buf[0]);
        std::memmove(ch.hold_buf.data(), ch.hold_buf.data() + 1, ch.hold_len - 1);
        --ch.hold_len;
      }
    } else {
      // KMP-equivalent prefix shift so overlapping triggers like "___LEXW_SEC_0001_"
      // or "__LEXW_SEC___LEXW_SEC_0001_" are never missed.
      while (ch.hold_len > 0 &&
             !is_valid_placeholder_prefix(
                 std::string_view(ch.hold_buf.data(), ch.hold_len))) {
        out_text.push_back(ch.hold_buf[0]);
        if (ch.hold_len > 1) {
          std::memmove(ch.hold_buf.data(), ch.hold_buf.data() + 1, ch.hold_len - 1);
        }
        --ch.hold_len;
      }
    }
  }
}

void HoldBackRestorer::emit_anthropic_frame(RestoreChannel channel,
                                            std::uint32_t block_index,
                                            std::string_view payload,
                                            bool include_event_prefix,
                                            ArenaJsonWriter& out) noexcept {
  if (include_event_prefix) {
    out.append_raw("event: content_block_delta\n");
  }
  out.append_raw("data: {\"type\":\"content_block_delta\",\"index\":");
  out.append_uint64(block_index);
  if (channel == RestoreChannel::kAnthropicTextDelta) {
    out.append_raw(",\"delta\":{\"type\":\"text_delta\",\"text\":");
  } else {
    out.append_raw(",\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":");
  }
  out.append_escaped_string(payload);
  out.append_raw("}}\n\n");
}

void HoldBackRestorer::emit_openai_content_frame(const ChannelHoldState& st,
                                                 std::string_view content,
                                                 ArenaJsonWriter& out) noexcept {
  const std::string_view id_sv =
      (st.chunk_id_len > 0) ? std::string_view(st.chunk_id.data(), st.chunk_id_len)
                            : std::string_view("chatcmpl_lexw");
  const std::string_view model_sv =
      (st.model_name_len > 0) ? std::string_view(st.model_name.data(), st.model_name_len)
                              : std::string_view("lexweir");
  out.append_raw("data: {\"id\":");
  out.append_escaped_string(id_sv);
  out.append_raw(",\"object\":\"chat.completion.chunk\",\"model\":");
  out.append_escaped_string(model_sv);
  out.append_raw(",\"choices\":[{\"index\":0,\"delta\":{\"content\":");
  out.append_escaped_string(content);
  out.append_raw("},\"finish_reason\":null}]}\n\n");
}

void HoldBackRestorer::emit_openai_tool_args_frame(const ChannelHoldState& st,
                                                   std::string_view args_fragment,
                                                   ArenaJsonWriter& out) noexcept {
  const std::string_view id_sv =
      (st.chunk_id_len > 0) ? std::string_view(st.chunk_id.data(), st.chunk_id_len)
                            : std::string_view("chatcmpl_lexw");
  const std::string_view model_sv =
      (st.model_name_len > 0) ? std::string_view(st.model_name.data(), st.model_name_len)
                              : std::string_view("lexweir");
  out.append_raw("data: {\"id\":");
  out.append_escaped_string(id_sv);
  out.append_raw(",\"object\":\"chat.completion.chunk\",\"model\":");
  out.append_escaped_string(model_sv);
  out.append_raw(",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":");
  out.append_uint64(st.block_index);
  out.append_raw(",\"function\":{\"arguments\":");
  out.append_escaped_string(args_fragment);
  out.append_raw("}}]},\"finish_reason\":null}]}\n\n");
}

void HoldBackRestorer::flush_channel_frame(RestoreChannel channel,
                                           ArenaJsonWriter& out) noexcept {
  ChannelHoldState& ch = channels_[static_cast<std::size_t>(channel)];
  if (ch.hold_len == 0) {
    return;
  }
  if (!out.empty() && out.as_string_view().back() != '\n') {
    out.append_raw("\n\n");
  }
  const std::string_view residual(ch.hold_buf.data(), ch.hold_len);
  switch (channel) {
    case RestoreChannel::kAnthropicTextDelta:
    case RestoreChannel::kAnthropicInputJsonDelta:
      emit_anthropic_frame(channel, ch.block_index, residual, saw_anthropic_event_line_, out);
      break;
    case RestoreChannel::kOpenAiDeltaContent:
      emit_openai_content_frame(ch, residual, out);
      break;
    case RestoreChannel::kOpenAiFunctionArguments:
      emit_openai_tool_args_frame(ch, residual, out);
      break;
  }
  ch.hold_len = 0;
  ++holdback_flushes_;
}

void HoldBackRestorer::flush_anthropic_channels(ArenaJsonWriter& out) noexcept {
  flush_channel_frame(RestoreChannel::kAnthropicTextDelta, out);
  flush_channel_frame(RestoreChannel::kAnthropicInputJsonDelta, out);
}

void HoldBackRestorer::flush_openai_channels(ArenaJsonWriter& out) noexcept {
  flush_channel_frame(RestoreChannel::kOpenAiDeltaContent, out);
  flush_channel_frame(RestoreChannel::kOpenAiFunctionArguments, out);
}

void HoldBackRestorer::flush_all_channels(ArenaJsonWriter& out) noexcept {
  flush_anthropic_channels(out);
  flush_openai_channels(out);
}

void HoldBackRestorer::emit_pending_anthropic_delta_event(
    ArenaJsonWriter& out) noexcept {
  if (!pending_anthropic_delta_event_) {
    return;
  }
  out.append_raw("event: content_block_delta");
  if (pending_anthropic_delta_event_had_cr_) {
    out.append_char('\r');
  }
  out.append_char('\n');
  pending_anthropic_delta_event_ = false;
  pending_anthropic_delta_event_had_cr_ = false;
}

void HoldBackRestorer::process_sse_line(std::string_view raw_line,
                                        bool had_cr,
                                        bool has_newline,
                                        core::ChunkArena& /*chunk_arena*/,
                                        std::pmr::vector<char>& restored_scratch,
                                        ArenaJsonWriter& out) noexcept {
  if (raw_line.empty()) {
    emit_pending_anthropic_delta_event(out);
    write_line_ending(had_cr, has_newline, out);
    return;
  }

  // Handle Anthropic `event: <name>` headers so any held bytes flush BEFORE
  // block/message termination headers arrive on the wire. Defer
  // `event: content_block_delta` until the paired `data:` line so mid-stream
  // channel or block-index flushes never duplicate or orphan `event:` headers.
  if (raw_line.size() >= 6 && std::memcmp(raw_line.data(), "event:", 6) == 0) {
    saw_anthropic_event_line_ = true;
    const std::string_view ev_name = trim_ws(raw_line.substr(6));
    if (ev_name == "content_block_delta" && has_newline) {
      emit_pending_anthropic_delta_event(out);
      pending_anthropic_delta_event_ = true;
      pending_anthropic_delta_event_had_cr_ = had_cr;
      return;
    }
    if (ev_name == "content_block_stop" || ev_name == "content_block_start" ||
        ev_name == "message_delta" || ev_name == "message_stop") {
      flush_anthropic_channels(out);
    }
    emit_pending_anthropic_delta_event(out);
    out.append_raw(raw_line);
    write_line_ending(had_cr, has_newline, out);
    return;
  }

  if (raw_line.size() < 5 || std::memcmp(raw_line.data(), "data:", 5) != 0) {
    emit_pending_anthropic_delta_event(out);
    out.append_raw(raw_line);
    write_line_ending(had_cr, has_newline, out);
    return;
  }

  const std::string_view data_payload = trim_ws(raw_line.substr(5));
  if (data_payload == "[DONE]") {
    flush_all_channels(out);
    emit_pending_anthropic_delta_event(out);
    out.append_raw(raw_line);
    write_line_ending(had_cr, has_newline, out);
    return;
  }

  if (data_payload.empty() || data_payload.front() != '{' ||
      data_payload.size() > max_json_doc_bytes_ || !parser_ready_) {
    emit_pending_anthropic_delta_event(out);
    out.append_raw(raw_line);
    write_line_ending(had_cr, has_newline, out);
    return;
  }

  // Copy JSON payload into fixed aligned scratch buffer with SIMDJSON_PADDING zeros.
  std::memcpy(parse_scratch_.data(), data_payload.data(), data_payload.size());
  std::memset(parse_scratch_.data() + data_payload.size(), 0, simdjson::SIMDJSON_PADDING);

  simdjson::dom::element root;
  if (parser_.parse_into_document(doc_, parse_scratch_.data(), data_payload.size(),
                                  /*realloc_if_needed=*/false)
          .get(root) != simdjson::SUCCESS ||
      root.type() != simdjson::dom::element_type::OBJECT) {
    emit_pending_anthropic_delta_event(out);
    out.append_raw(raw_line);
    write_line_ending(had_cr, has_newline, out);
    return;
  }

  // ---------------------------------------------------------------------------
  // Path A: Anthropic Messages SSE (`content_block_delta` / stop / message_stop)
  // ---------------------------------------------------------------------------
  std::string_view anth_type{};
  if (root["type"].get_string().get(anth_type) == simdjson::SUCCESS) {
    if (anth_type == "content_block_stop" || anth_type == "content_block_start" ||
        anth_type == "message_delta" || anth_type == "message_stop") {
      flush_anthropic_channels(out);
      emit_pending_anthropic_delta_event(out);
      out.append_raw(raw_line);
      write_line_ending(had_cr, has_newline, out);
      return;
    }

    if (anth_type == "content_block_delta") {
      simdjson::dom::element delta_elem;
      std::string_view delta_type{};
      if (root["delta"].get(delta_elem) == simdjson::SUCCESS &&
          delta_elem.type() == simdjson::dom::element_type::OBJECT &&
          delta_elem["type"].get_string().get(delta_type) == simdjson::SUCCESS &&
          (delta_type == "text_delta" || delta_type == "input_json_delta")) {
        const bool is_json_frag = (delta_type == "input_json_delta");
        const RestoreChannel ch_id = is_json_frag
                                         ? RestoreChannel::kAnthropicInputJsonDelta
                                         : RestoreChannel::kAnthropicTextDelta;
        const RestoreChannel other_anth = is_json_frag
                                              ? RestoreChannel::kAnthropicTextDelta
                                              : RestoreChannel::kAnthropicInputJsonDelta;
        const std::string_view field_name = is_json_frag ? "partial_json" : "text";

        std::uint64_t blk_idx = 0;
        (void)root["index"].get_uint64().get(blk_idx);

        // Flush any sibling Anthropic channel or prior content block index before switching
        flush_channel_frame(other_anth, out);
        ChannelHoldState& st = channels_[static_cast<std::size_t>(ch_id)];
        if (st.active && st.block_index != static_cast<std::uint32_t>(blk_idx) &&
            st.hold_len > 0) {
          flush_channel_frame(ch_id, out);
        }
        st.block_index = static_cast<std::uint32_t>(blk_idx);
        st.active = true;

        std::string_view field_val{};
        if (delta_elem[field_name].get_string().get(field_val) == simdjson::SUCCESS) {
          restored_scratch.clear();
          feed_channel_text(ch_id, field_val, is_json_frag, restored_scratch);
          const std::string_view restored_sv(restored_scratch.data(),
                                             restored_scratch.size());

          emit_pending_anthropic_delta_event(out);

          // Re-serialize preserving all sibling keys in root and delta
          out.append_raw("data: {");
          bool first_root = true;
          for (auto rf : simdjson::dom::object(root)) {
            if (!first_root) {
              out.append_char(',');
            }
            first_root = false;
            out.append_escaped_string(rf.key);
            out.append_char(':');
            if (rf.key == "delta") {
              out.append_char('{');
              bool first_delta = true;
              for (auto df : simdjson::dom::object(delta_elem)) {
                if (!first_delta) {
                  out.append_char(',');
                }
                first_delta = false;
                out.append_escaped_string(df.key);
                out.append_char(':');
                if (df.key == field_name) {
                  out.append_escaped_string(restored_sv);
                } else {
                  write_dom_element(df.value, out);
                }
              }
              out.append_char('}');
            } else {
              write_dom_element(rf.value, out);
            }
          }
          out.append_char('}');
          write_line_ending(had_cr, has_newline, out);
          return;
        }
      }
    }

    emit_pending_anthropic_delta_event(out);
    out.append_raw(raw_line);
    write_line_ending(had_cr, has_newline, out);
    return;
  }

  // ---------------------------------------------------------------------------
  // Path B: OpenAI Chat Completions SSE (`choices[].delta.content` /
  //         `choices[].delta.tool_calls[].function.arguments`)
  // ---------------------------------------------------------------------------
  simdjson::dom::array choices_arr;
  if (root["choices"].get_array().get(choices_arr) == simdjson::SUCCESS) {
    std::string_view chunk_id{};
    std::string_view model_name{};
    (void)root["id"].get_string().get(chunk_id);
    (void)root["model"].get_string().get(model_name);

    bool frame_has_content = false;
    bool frame_has_tool_args = false;
    bool frame_has_finish_reason = false;

    for (simdjson::dom::element choice : choices_arr) {
      if (choice.type() != simdjson::dom::element_type::OBJECT) {
        continue;
      }
      simdjson::dom::element fr;
      if (choice["finish_reason"].get(fr) == simdjson::SUCCESS &&
          fr.type() == simdjson::dom::element_type::STRING) {
        frame_has_finish_reason = true;
      }
      simdjson::dom::element delta_elem;
      if (choice["delta"].get(delta_elem) == simdjson::SUCCESS &&
          delta_elem.type() == simdjson::dom::element_type::OBJECT) {
        std::string_view c_sv{};
        if (delta_elem["content"].get_string().get(c_sv) == simdjson::SUCCESS) {
          frame_has_content = true;
        }
        simdjson::dom::array tc_arr;
        if (delta_elem["tool_calls"].get_array().get(tc_arr) == simdjson::SUCCESS) {
          for (simdjson::dom::element tc : tc_arr) {
            std::string_view arg_sv{};
            if (tc.type() == simdjson::dom::element_type::OBJECT &&
                tc["function"]["arguments"].get_string().get(arg_sv) ==
                    simdjson::SUCCESS) {
              frame_has_tool_args = true;
            }
          }
        }
      }
    }

    // If a finish_reason chunk arrives without carrying content/args itself,
    // flush held OpenAI channels BEFORE emitting the finish_reason chunk.
    if (frame_has_finish_reason) {
      if (!frame_has_content) {
        flush_channel_frame(RestoreChannel::kOpenAiDeltaContent, out);
      }
      if (!frame_has_tool_args) {
        flush_channel_frame(RestoreChannel::kOpenAiFunctionArguments, out);
      }
    }

    if (!frame_has_content && !frame_has_tool_args) {
      emit_pending_anthropic_delta_event(out);
      out.append_raw(raw_line);
      write_line_ending(had_cr, has_newline, out);
      return;
    }

    // If switching between OpenAI content and tool_args, flush the other channel first
    if (frame_has_tool_args && !frame_has_content) {
      flush_channel_frame(RestoreChannel::kOpenAiDeltaContent, out);
    } else if (frame_has_content && !frame_has_tool_args) {
      flush_channel_frame(RestoreChannel::kOpenAiFunctionArguments, out);
    }

    // Check if tool_calls switched tool index before emitting the rewritten frame
    if (frame_has_tool_args) {
      ChannelHoldState& arg_st =
          channels_[static_cast<std::size_t>(RestoreChannel::kOpenAiFunctionArguments)];
      for (simdjson::dom::element choice : choices_arr) {
        simdjson::dom::array tc_arr;
        if (choice.type() == simdjson::dom::element_type::OBJECT &&
            choice["delta"]["tool_calls"].get_array().get(tc_arr) == simdjson::SUCCESS) {
          for (simdjson::dom::element tc : tc_arr) {
            std::uint64_t tc_idx = 0;
            (void)tc["index"].get_uint64().get(tc_idx);
            if (arg_st.active && arg_st.block_index != static_cast<std::uint32_t>(tc_idx) &&
                arg_st.hold_len > 0) {
              flush_channel_frame(RestoreChannel::kOpenAiFunctionArguments, out);
            }
          }
        }
      }
    }

    emit_pending_anthropic_delta_event(out);
    out.append_raw("data: {");
    bool first_root = true;
    for (auto rf : simdjson::dom::object(root)) {
      if (!first_root) {
        out.append_char(',');
      }
      first_root = false;
      out.append_escaped_string(rf.key);
      out.append_char(':');

      if (rf.key != "choices") {
        write_dom_element(rf.value, out);
        continue;
      }

      out.append_char('[');
      bool first_choice = true;
      for (simdjson::dom::element choice : choices_arr) {
        if (!first_choice) {
          out.append_char(',');
        }
        first_choice = false;
        if (choice.type() != simdjson::dom::element_type::OBJECT) {
          write_dom_element(choice, out);
          continue;
        }

        bool choice_has_finish = false;
        simdjson::dom::element fr;
        if (choice["finish_reason"].get(fr) == simdjson::SUCCESS &&
            fr.type() == simdjson::dom::element_type::STRING) {
          choice_has_finish = true;
        }

        out.append_char('{');
        bool first_cf = true;
        for (auto cf : simdjson::dom::object(choice)) {
          if (!first_cf) {
            out.append_char(',');
          }
          first_cf = false;
          out.append_escaped_string(cf.key);
          out.append_char(':');

          if (cf.key != "delta" ||
              cf.value.type() != simdjson::dom::element_type::OBJECT) {
            write_dom_element(cf.value, out);
            continue;
          }

          out.append_char('{');
          bool first_df = true;
          for (auto df : simdjson::dom::object(cf.value)) {
            if (!first_df) {
              out.append_char(',');
            }
            first_df = false;
            out.append_escaped_string(df.key);
            out.append_char(':');

            if (df.key == "content" &&
                df.value.type() == simdjson::dom::element_type::STRING) {
              std::string_view c_sv{};
              (void)df.value.get_string().get(c_sv);
              ChannelHoldState& c_st =
                  channels_[static_cast<std::size_t>(RestoreChannel::kOpenAiDeltaContent)];
              c_st.set_openai_context(chunk_id, model_name, 0);
              restored_scratch.clear();
              feed_channel_text(RestoreChannel::kOpenAiDeltaContent, c_sv,
                                /*inner_json_escape=*/false, restored_scratch);
              if (choice_has_finish && c_st.hold_len > 0) {
                restored_scratch.insert(restored_scratch.end(), c_st.hold_buf.data(),
                                        c_st.hold_buf.data() + c_st.hold_len);
                c_st.hold_len = 0;
              }
              out.append_escaped_string(
                  std::string_view(restored_scratch.data(), restored_scratch.size()));
            } else if (df.key == "tool_calls" &&
                       df.value.type() == simdjson::dom::element_type::ARRAY) {
              out.append_char('[');
              bool first_tc = true;
              for (simdjson::dom::element tc : simdjson::dom::array(df.value)) {
                if (!first_tc) {
                  out.append_char(',');
                }
                first_tc = false;
                if (tc.type() != simdjson::dom::element_type::OBJECT) {
                  write_dom_element(tc, out);
                  continue;
                }
                std::uint64_t tc_idx = 0;
                (void)tc["index"].get_uint64().get(tc_idx);

                out.append_char('{');
                bool first_tcf = true;
                for (auto tcf : simdjson::dom::object(tc)) {
                  if (!first_tcf) {
                    out.append_char(',');
                  }
                  first_tcf = false;
                  out.append_escaped_string(tcf.key);
                  out.append_char(':');

                  if (tcf.key != "function" ||
                      tcf.value.type() != simdjson::dom::element_type::OBJECT) {
                    write_dom_element(tcf.value, out);
                    continue;
                  }

                  out.append_char('{');
                  bool first_fn = true;
                  for (auto fnf : simdjson::dom::object(tcf.value)) {
                    if (!first_fn) {
                      out.append_char(',');
                    }
                    first_fn = false;
                    out.append_escaped_string(fnf.key);
                    out.append_char(':');

                    if (fnf.key == "arguments" &&
                        fnf.value.type() == simdjson::dom::element_type::STRING) {
                      std::string_view arg_sv{};
                      (void)fnf.value.get_string().get(arg_sv);
                      ChannelHoldState& a_st = channels_[static_cast<std::size_t>(
                          RestoreChannel::kOpenAiFunctionArguments)];
                      a_st.set_openai_context(chunk_id, model_name,
                                              static_cast<std::uint32_t>(tc_idx));
                      restored_scratch.clear();
                      feed_channel_text(RestoreChannel::kOpenAiFunctionArguments, arg_sv,
                                        /*inner_json_escape=*/true, restored_scratch);
                      if (choice_has_finish && a_st.hold_len > 0) {
                        restored_scratch.insert(restored_scratch.end(),
                                                a_st.hold_buf.data(),
                                                a_st.hold_buf.data() + a_st.hold_len);
                        a_st.hold_len = 0;
                      }
                      out.append_escaped_string(std::string_view(
                          restored_scratch.data(), restored_scratch.size()));
                    } else {
                      write_dom_element(fnf.value, out);
                    }
                  }
                  out.append_char('}');
                }
                out.append_char('}');
              }
              out.append_char(']');
            } else {
              write_dom_element(df.value, out);
            }
          }
          out.append_char('}');
        }
        out.append_char('}');
      }
      out.append_char(']');
    }
    out.append_char('}');
    write_line_ending(had_cr, has_newline, out);
    return;
  }

  // Fallback for unrecognized JSON SSE lines: pass through verbatim.
  emit_pending_anthropic_delta_event(out);
  out.append_raw(raw_line);
  write_line_ending(had_cr, has_newline, out);
}

TransformResult HoldBackRestorer::process_chunk(
    std::span<const std::byte> upstream_chunk,
    core::ChunkArena& chunk_arena) noexcept {
  if (!parser_ready_) {
    return TransformResult{{}, false, false, "simdjson_parser_uninitialized"};
  }

  ArenaJsonWriter out(chunk_arena, 8192);
  std::pmr::vector<char> restored_scratch(chunk_arena.resource());
  restored_scratch.reserve(2048);

  const auto* bytes = reinterpret_cast<const char*>(upstream_chunk.data());
  const std::size_t n = upstream_chunk.size();

  for (std::size_t i = 0; i < n; ++i) {
    const char c = bytes[i];
    if (c == '\n') {
      if (!line_overflowed_) {
        bool had_cr = false;
        std::size_t effective_len = line_len_;
        if (effective_len > 0 && line_buf_[effective_len - 1] == '\r') {
          had_cr = true;
          --effective_len;
        }
        process_sse_line(std::string_view(line_buf_.data(), effective_len),
                         had_cr, true, chunk_arena, restored_scratch, out);
      } else {
        out.append_char('\n');
      }
      line_len_ = 0;
      line_overflowed_ = false;
    } else {
      if (!line_overflowed_) {
        if (line_len_ < kMaxSseLineBytes) {
          line_buf_[line_len_++] = c;
        } else {
          // Fail-open on lines > 16KB: flush buffered prefix verbatim and stream tail.
          flush_all_channels(out);
          emit_pending_anthropic_delta_event(out);
          out.append_raw(std::string_view(line_buf_.data(), line_len_));
          out.append_char(c);
          line_len_ = 0;
          line_overflowed_ = true;
        }
      } else {
        out.append_char(c);
      }
    }
  }

  return TransformResult{out.as_byte_span(), true, true, {}};
}

TransformResult HoldBackRestorer::finish(core::ChunkArena& chunk_arena) noexcept {
  ArenaJsonWriter out(chunk_arena, 1024);
  std::pmr::vector<char> restored_scratch(chunk_arena.resource());
  restored_scratch.reserve(512);

  if (!line_overflowed_ && line_len_ > 0) {
    bool had_cr = false;
    std::size_t effective_len = line_len_;
    if (effective_len > 0 && line_buf_[effective_len - 1] == '\r') {
      had_cr = true;
      --effective_len;
    }
    process_sse_line(std::string_view(line_buf_.data(), effective_len),
                     had_cr, false, chunk_arena, restored_scratch, out);
    line_len_ = 0;
  }
  line_overflowed_ = false;

  flush_all_channels(out);
  emit_pending_anthropic_delta_event(out);
  return TransformResult{out.as_byte_span(), !out.empty(), true, {}};
}

}  // namespace lexweir::pipeline
