#include "pipeline/protocol_bridge.hpp"

#include <algorithm>
#include <cstring>
#include <memory_resource>
#include <vector>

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

// Copies raw JSON bytes into ChunkArena with 64-byte SIMDJSON_PADDING zeroed
// at the tail so simdjson::dom::parser::parse(..., /*realloc_if_needed=*/false)
// runs completely inside ChunkArena with 0 global heap allocations.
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

// Serializes an arbitrary simdjson::dom::element directly into an ArenaJsonWriter
// without allocating temporary std::string instances on the global heap.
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

void extract_text_from_tool_result_content(simdjson::dom::element content_elem,
                                           bool is_error,
                                           std::pmr::vector<char>& scratch) {
  if (is_error) {
    static constexpr std::string_view kErrPrefix = "[Tool Error] ";
    scratch.insert(scratch.end(), kErrPrefix.begin(), kErrPrefix.end());
  }
  if (content_elem.type() == simdjson::dom::element_type::STRING) {
    std::string_view sv{};
    if (content_elem.get_string().get(sv) == simdjson::SUCCESS) {
      scratch.insert(scratch.end(), sv.begin(), sv.end());
    }
    return;
  }
  if (content_elem.type() == simdjson::dom::element_type::ARRAY) {
    bool first = true;
    for (simdjson::dom::element item : simdjson::dom::array(content_elem)) {
      std::string_view btype{};
      if (item["type"].get_string().get(btype) == simdjson::SUCCESS && btype == "text") {
        std::string_view txt{};
        if (item["text"].get_string().get(txt) == simdjson::SUCCESS) {
          if (!first) {
            scratch.push_back('\n');
          }
          first = false;
          scratch.insert(scratch.end(), txt.begin(), txt.end());
        }
      }
    }
  }
}

[[nodiscard]] std::string_view map_openai_finish_reason(std::string_view oai_reason) noexcept {
  if (oai_reason == "tool_calls" || oai_reason == "function_call") {
    return "tool_use";
  }
  if (oai_reason == "length") {
    return "max_tokens";
  }
  if (oai_reason == "content_filter") {
    return "refusal";
  }
  return "end_turn";
}

[[nodiscard]] std::string_view map_anthropic_stop_reason(std::string_view anth_reason) noexcept {
  if (anth_reason == "tool_use") {
    return "tool_calls";
  }
  if (anth_reason == "max_tokens") {
    return "length";
  }
  if (anth_reason == "refusal") {
    return "content_filter";
  }
  return "stop";
}

}  // namespace

void OpenAiToAnthropicStreamFsm::set_stop_reason(std::string_view reason) noexcept {
  const std::size_t n = std::min(reason.size(), mapped_stop_reason.size());
  if (n > 0) {
    std::memcpy(mapped_stop_reason.data(), reason.data(), n);
  }
  mapped_stop_reason_len = n;
}

ProtocolBridgeHook::ProtocolBridgeHook(IngressProto ingress,
                                       EgressProto egress,
                                       std::string_view override_model,
                                       std::size_t max_json_document_bytes)
    : ingress_(ingress), egress_(egress) {
  override_model_len_ = std::min(override_model.size(), override_model_buf_.size());
  if (override_model_len_ > 0) {
    std::memcpy(override_model_buf_.data(), override_model.data(), override_model_len_);
  }
  if (parser_.allocate(max_json_document_bytes) == simdjson::SUCCESS &&
      doc_.allocate(max_json_document_bytes) == simdjson::SUCCESS) {
    // Eagerly warm up simdjson's internal SIMD implementation object once during
    // hook construction so even the very first SSE chunk parse performs 0 heap allocs.
    alignas(64) std::array<std::uint8_t, 2 + simdjson::SIMDJSON_PADDING> warmup{};
    warmup[0] = static_cast<std::uint8_t>('{');
    warmup[1] = static_cast<std::uint8_t>('}');
    simdjson::dom::element dummy;
    parser_ready_ =
        (parser_.parse_into_document(doc_, warmup.data(), 2, /*realloc_if_needed=*/false)
             .get(dummy) == simdjson::SUCCESS);
  }
}

TransformResult ProtocolBridgeHook::on_request_body(
    std::span<const std::byte> request_body,
    core::SessionArena& /*session_arena*/,
    core::ChunkArena& chunk_arena) noexcept {
  reset_stream_state();

  if (!requires_protocol_bridge(ingress_, egress_)) {
    return TransformResult{request_body, false, true, {}};
  }
  if (!parser_ready_) {
    return TransformResult{{}, false, false, "simdjson_parser_uninitialized"};
  }

  if (ingress_ == IngressProto::kAnthropicMessages &&
      egress_ == EgressProto::kOpenAiChat) {
    return rewrite_anthropic_to_openai_request(request_body, chunk_arena);
  }
  if (ingress_ == IngressProto::kOpenAiChat &&
      egress_ == EgressProto::kAnthropicMessages) {
    return rewrite_openai_to_anthropic_request(request_body, chunk_arena);
  }
  return TransformResult{request_body, false, true, {}};
}

TransformResult ProtocolBridgeHook::rewrite_anthropic_to_openai_request(
    std::span<const std::byte> request_body,
    core::ChunkArena& chunk_arena) noexcept {
  const std::string_view raw_sv(
      reinterpret_cast<const char*>(request_body.data()), request_body.size());
  const std::uint8_t* padded = stage_padded_in_arena(raw_sv, chunk_arena);

  simdjson::dom::element root;
  if (parser_.parse_into_document(doc_, padded, raw_sv.size(), /*realloc_if_needed=*/false).get(root) !=
      simdjson::SUCCESS ||
      root.type() != simdjson::dom::element_type::OBJECT) {
    return TransformResult{{}, false, false, "invalid_anthropic_request_json"};
  }

  ArenaJsonWriter out(chunk_arena, std::max<std::size_t>(4096, raw_sv.size() + 512));
  out.append_char('{');

  // 1. Model (override_model takes precedence over request model)
  out.append_raw("\"model\":");
  if (override_model_len_ > 0) {
    out.append_escaped_string(
        std::string_view(override_model_buf_.data(), override_model_len_));
  } else {
    std::string_view req_model{"gpt-4o"};
    (void)root["model"].get_string().get(req_model);
    out.append_escaped_string(req_model);
  }

  // 2. Stream + stream_options.include_usage
  bool is_stream = false;
  if (root["stream"].get_bool().get(is_stream) == simdjson::SUCCESS) {
    out.append_raw(",\"stream\":");
    out.append_bool(is_stream);
    if (is_stream) {
      out.append_raw(",\"stream_options\":{\"include_usage\":true}");
    }
  }

  // 3. Sampling & max_tokens / stop_sequences
  std::uint64_t max_tokens = 0;
  if (root["max_tokens"].get_uint64().get(max_tokens) == simdjson::SUCCESS) {
    out.append_raw(",\"max_tokens\":");
    out.append_uint64(max_tokens);
  }
  double temperature = 0.0;
  if (root["temperature"].get_double().get(temperature) == simdjson::SUCCESS) {
    out.append_raw(",\"temperature\":");
    out.append_double(temperature);
  }
  double top_p = 0.0;
  if (root["top_p"].get_double().get(top_p) == simdjson::SUCCESS) {
    out.append_raw(",\"top_p\":");
    out.append_double(top_p);
  }
  simdjson::dom::element stop_seq;
  if (root["stop_sequences"].get(stop_seq) == simdjson::SUCCESS &&
      stop_seq.type() == simdjson::dom::element_type::ARRAY) {
    out.append_raw(",\"stop\":");
    write_dom_element(stop_seq, out);
  }

  // 4. Messages (system normalization + thinking stripping + 1-to-N tool_result split)
  out.append_raw(",\"messages\":[");
  bool first_msg = true;
  auto emit_msg_comma = [&]() {
    if (!first_msg) {
      out.append_char(',');
    }
    first_msg = false;
  };

  simdjson::dom::element sys_elem;
  if (root["system"].get(sys_elem) == simdjson::SUCCESS) {
    if (sys_elem.type() == simdjson::dom::element_type::STRING) {
      std::string_view sys_str{};
      if (sys_elem.get_string().get(sys_str) == simdjson::SUCCESS && !sys_str.empty()) {
        emit_msg_comma();
        out.append_raw("{\"role\":\"system\",\"content\":");
        out.append_escaped_string(sys_str);
        out.append_char('}');
      }
    } else if (sys_elem.type() == simdjson::dom::element_type::ARRAY) {
      std::pmr::vector<char> merged_sys(chunk_arena.resource());
      merged_sys.reserve(1024);
      bool first_part = true;
      for (simdjson::dom::element blk : simdjson::dom::array(sys_elem)) {
        std::string_view txt{};
        if (blk["text"].get_string().get(txt) == simdjson::SUCCESS && !txt.empty()) {
          if (!first_part) {
            merged_sys.push_back('\n');
          }
          first_part = false;
          merged_sys.insert(merged_sys.end(), txt.begin(), txt.end());
        }
      }
      if (!merged_sys.empty()) {
        emit_msg_comma();
        out.append_raw("{\"role\":\"system\",\"content\":");
        out.append_escaped_string(
            std::string_view(merged_sys.data(), merged_sys.size()));
        out.append_char('}');
      }
    }
  }

  simdjson::dom::array messages_arr;
  if (root["messages"].get_array().get(messages_arr) == simdjson::SUCCESS) {
    for (simdjson::dom::element msg : messages_arr) {
      std::string_view role{};
      if (msg["role"].get_string().get(role) != simdjson::SUCCESS) {
        continue;
      }
      simdjson::dom::element content_elem;
      if (msg["content"].get(content_elem) != simdjson::SUCCESS) {
        continue;
      }

      if (content_elem.type() == simdjson::dom::element_type::STRING) {
        std::string_view content_str{};
        (void)content_elem.get_string().get(content_str);
        emit_msg_comma();
        out.append_raw("{\"role\":");
        out.append_escaped_string(role);
        out.append_raw(",\"content\":");
        out.append_escaped_string(content_str);
        out.append_char('}');
        continue;
      }

      if (content_elem.type() != simdjson::dom::element_type::ARRAY) {
        continue;
      }

      if (role == "assistant") {
        // Strip historical thinking & redacted_thinking blocks; merge text + tool_use
        std::pmr::vector<char> merged_text(chunk_arena.resource());
        merged_text.reserve(512);
        std::pmr::vector<simdjson::dom::element> tool_uses(chunk_arena.resource());
        tool_uses.reserve(8);

        for (simdjson::dom::element blk : simdjson::dom::array(content_elem)) {
          std::string_view btype{};
          if (blk["type"].get_string().get(btype) != simdjson::SUCCESS) {
            continue;
          }
          if (btype == "thinking" || btype == "redacted_thinking") {
            continue;
          }
          if (btype == "text") {
            std::string_view txt{};
            if (blk["text"].get_string().get(txt) == simdjson::SUCCESS) {
              merged_text.insert(merged_text.end(), txt.begin(), txt.end());
            }
          } else if (btype == "tool_use") {
            tool_uses.push_back(blk);
          }
        }

        emit_msg_comma();
        out.append_raw("{\"role\":\"assistant\",\"content\":");
        if (merged_text.empty() && !tool_uses.empty()) {
          out.append_raw("null");
        } else {
          out.append_escaped_string(
              std::string_view(merged_text.data(), merged_text.size()));
        }

        if (!tool_uses.empty()) {
          out.append_raw(",\"tool_calls\":[");
          for (std::size_t i = 0; i < tool_uses.size(); ++i) {
            if (i > 0) {
              out.append_char(',');
            }
            std::string_view tid{"call_0"};
            std::string_view tname{"unknown"};
            (void)tool_uses[i]["id"].get_string().get(tid);
            (void)tool_uses[i]["name"].get_string().get(tname);

            ArenaJsonWriter input_json(chunk_arena, 256);
            simdjson::dom::element input_elem;
            if (tool_uses[i]["input"].get(input_elem) == simdjson::SUCCESS) {
              write_dom_element(input_elem, input_json);
            } else {
              input_json.append_raw("{}");
            }

            out.append_raw("{\"id\":");
            out.append_escaped_string(tid);
            out.append_raw(",\"type\":\"function\",\"function\":{\"name\":");
            out.append_escaped_string(tname);
            out.append_raw(",\"arguments\":");
            out.append_escaped_string(input_json.as_string_view());
            out.append_raw("}}");
          }
          out.append_char(']');
        }
        out.append_char('}');
      } else if (role == "user") {
        // 1-to-N split: emit each tool_result as an individual role:"tool" message first,
        // then emit any remaining text/image blocks as a trailing role:"user" message.
        std::pmr::vector<simdjson::dom::element> remaining_user_blocks(chunk_arena.resource());
        remaining_user_blocks.reserve(8);
        bool has_image_block = false;

        for (simdjson::dom::element blk : simdjson::dom::array(content_elem)) {
          std::string_view btype{};
          if (blk["type"].get_string().get(btype) != simdjson::SUCCESS) {
            continue;
          }
          if (btype == "tool_result") {
            std::string_view tool_use_id{};
            (void)blk["tool_use_id"].get_string().get(tool_use_id);
            bool is_error = false;
            (void)blk["is_error"].get_bool().get(is_error);

            std::pmr::vector<char> result_text(chunk_arena.resource());
            result_text.reserve(512);
            simdjson::dom::element tr_content;
            if (blk["content"].get(tr_content) == simdjson::SUCCESS) {
              extract_text_from_tool_result_content(tr_content, is_error, result_text);
            } else if (is_error) {
              static constexpr std::string_view kErrOnly = "[Tool Error]";
              result_text.insert(result_text.end(), kErrOnly.begin(), kErrOnly.end());
            }

            emit_msg_comma();
            out.append_raw("{\"role\":\"tool\",\"tool_call_id\":");
            out.append_escaped_string(tool_use_id);
            out.append_raw(",\"content\":");
            out.append_escaped_string(
                std::string_view(result_text.data(), result_text.size()));
            out.append_char('}');
          } else if (btype == "text" || btype == "image") {
            if (btype == "image") {
              has_image_block = true;
            }
            remaining_user_blocks.push_back(blk);
          }
        }

        if (!remaining_user_blocks.empty()) {
          emit_msg_comma();
          out.append_raw("{\"role\":\"user\",\"content\":");
          if (!has_image_block) {
            std::pmr::vector<char> user_text(chunk_arena.resource());
            user_text.reserve(512);
            bool first_txt = true;
            for (simdjson::dom::element ublk : remaining_user_blocks) {
              std::string_view txt{};
              if (ublk["text"].get_string().get(txt) == simdjson::SUCCESS) {
                if (!first_txt) {
                  user_text.push_back('\n');
                }
                first_txt = false;
                user_text.insert(user_text.end(), txt.begin(), txt.end());
              }
            }
            out.append_escaped_string(
                std::string_view(user_text.data(), user_text.size()));
          } else {
            out.append_char('[');
            bool first_part = true;
            for (simdjson::dom::element ublk : remaining_user_blocks) {
              std::string_view btype{};
              (void)ublk["type"].get_string().get(btype);
              if (btype == "text") {
                std::string_view txt{};
                if (ublk["text"].get_string().get(txt) == simdjson::SUCCESS) {
                  if (!first_part) {
                    out.append_char(',');
                  }
                  first_part = false;
                  out.append_raw("{\"type\":\"text\",\"text\":");
                  out.append_escaped_string(txt);
                  out.append_char('}');
                }
              } else if (btype == "image") {
                simdjson::dom::element src;
                if (ublk["source"].get(src) == simdjson::SUCCESS) {
                  std::string_view media_type{"image/png"};
                  std::string_view b64_data{};
                  (void)src["media_type"].get_string().get(media_type);
                  if (src["data"].get_string().get(b64_data) == simdjson::SUCCESS) {
                    if (!first_part) {
                      out.append_char(',');
                    }
                    first_part = false;
                    std::pmr::vector<char> data_uri(chunk_arena.resource());
                    data_uri.reserve(media_type.size() + b64_data.size() + 16);
                    static constexpr std::string_view kDataPrefix = "data:";
                    static constexpr std::string_view kB64Sep = ";base64,";
                    data_uri.insert(data_uri.end(), kDataPrefix.begin(), kDataPrefix.end());
                    data_uri.insert(data_uri.end(), media_type.begin(), media_type.end());
                    data_uri.insert(data_uri.end(), kB64Sep.begin(), kB64Sep.end());
                    data_uri.insert(data_uri.end(), b64_data.begin(), b64_data.end());

                    out.append_raw("{\"type\":\"image_url\",\"image_url\":{\"url\":");
                    out.append_escaped_string(
                        std::string_view(data_uri.data(), data_uri.size()));
                    out.append_raw("}}");
                  }
                }
              }
            }
            out.append_char(']');
          }
          out.append_char('}');
        }
      }
    }
  }
  out.append_char(']');

  // 5. Tools & tool_choice schema mapping
  simdjson::dom::array tools_arr;
  if (root["tools"].get_array().get(tools_arr) == simdjson::SUCCESS) {
    out.append_raw(",\"tools\":[");
    bool first_tool = true;
    for (simdjson::dom::element tool : tools_arr) {
      std::string_view tname{};
      if (tool["name"].get_string().get(tname) != simdjson::SUCCESS) {
        continue;
      }
      if (!first_tool) {
        out.append_char(',');
      }
      first_tool = false;
      out.append_raw("{\"type\":\"function\",\"function\":{\"name\":");
      out.append_escaped_string(tname);
      std::string_view tdesc{};
      if (tool["description"].get_string().get(tdesc) == simdjson::SUCCESS) {
        out.append_raw(",\"description\":");
        out.append_escaped_string(tdesc);
      }
      out.append_raw(",\"parameters\":");
      simdjson::dom::element schema;
      if (tool["input_schema"].get(schema) == simdjson::SUCCESS) {
        write_dom_element(schema, out);
      } else {
        out.append_raw("{\"type\":\"object\",\"properties\":{}}");
      }
      out.append_raw("}}");
    }
    out.append_char(']');
  }

  simdjson::dom::element tc_elem;
  if (root["tool_choice"].get(tc_elem) == simdjson::SUCCESS &&
      tc_elem.type() == simdjson::dom::element_type::OBJECT) {
    std::string_view tc_type{};
    if (tc_elem["type"].get_string().get(tc_type) == simdjson::SUCCESS) {
      if (tc_type == "auto") {
        out.append_raw(",\"tool_choice\":\"auto\"");
      } else if (tc_type == "any") {
        out.append_raw(",\"tool_choice\":\"required\"");
      } else if (tc_type == "none") {
        out.append_raw(",\"tool_choice\":\"none\"");
      } else if (tc_type == "tool") {
        std::string_view chosen_name{};
        if (tc_elem["name"].get_string().get(chosen_name) == simdjson::SUCCESS) {
          out.append_raw(",\"tool_choice\":{\"type\":\"function\",\"function\":{\"name\":");
          out.append_escaped_string(chosen_name);
          out.append_raw("}}");
        }
      }
    }
  }

  out.append_char('}');
  return TransformResult{out.as_byte_span(), true, true, {}};
}

TransformResult ProtocolBridgeHook::rewrite_openai_to_anthropic_request(
    std::span<const std::byte> request_body,
    core::ChunkArena& chunk_arena) noexcept {
  const std::string_view raw_sv(
      reinterpret_cast<const char*>(request_body.data()), request_body.size());
  const std::uint8_t* padded = stage_padded_in_arena(raw_sv, chunk_arena);

  simdjson::dom::element root;
  if (parser_.parse_into_document(doc_, padded, raw_sv.size(), /*realloc_if_needed=*/false).get(root) !=
      simdjson::SUCCESS ||
      root.type() != simdjson::dom::element_type::OBJECT) {
    return TransformResult{{}, false, false, "invalid_openai_request_json"};
  }

  ArenaJsonWriter out(chunk_arena, std::max<std::size_t>(4096, raw_sv.size() + 512));
  out.append_char('{');

  out.append_raw("\"model\":");
  if (override_model_len_ > 0) {
    out.append_escaped_string(
        std::string_view(override_model_buf_.data(), override_model_len_));
  } else {
    std::string_view req_model{"claude-sonnet-4-5"};
    (void)root["model"].get_string().get(req_model);
    out.append_escaped_string(req_model);
  }

  std::uint64_t max_tokens = 4096;
  (void)root["max_tokens"].get_uint64().get(max_tokens);
  out.append_raw(",\"max_tokens\":");
  out.append_uint64(max_tokens);

  bool is_stream = false;
  if (root["stream"].get_bool().get(is_stream) == simdjson::SUCCESS) {
    out.append_raw(",\"stream\":");
    out.append_bool(is_stream);
  }

  // Extract system messages & coalesce consecutive role:"tool" into single user tool_result turn
  std::pmr::vector<char> system_merged(chunk_arena.resource());
  system_merged.reserve(512);
  std::pmr::vector<simdjson::dom::element> non_sys_msgs(chunk_arena.resource());
  non_sys_msgs.reserve(16);

  simdjson::dom::array msgs;
  if (root["messages"].get_array().get(msgs) == simdjson::SUCCESS) {
    for (simdjson::dom::element m : msgs) {
      std::string_view role{};
      if (m["role"].get_string().get(role) != simdjson::SUCCESS) {
        continue;
      }
      if (role == "system") {
        std::string_view sc{};
        if (m["content"].get_string().get(sc) == simdjson::SUCCESS && !sc.empty()) {
          if (!system_merged.empty()) {
            system_merged.push_back('\n');
          }
          system_merged.insert(system_merged.end(), sc.begin(), sc.end());
        }
      } else {
        non_sys_msgs.push_back(m);
      }
    }
  }

  if (!system_merged.empty()) {
    out.append_raw(",\"system\":");
    out.append_escaped_string(
        std::string_view(system_merged.data(), system_merged.size()));
  }

  out.append_raw(",\"messages\":[");
  bool first_out = true;
  for (std::size_t i = 0; i < non_sys_msgs.size();) {
    std::string_view role{};
    (void)non_sys_msgs[i]["role"].get_string().get(role);

    if (role == "tool") {
      if (!first_out) {
        out.append_char(',');
      }
      first_out = false;
      out.append_raw("{\"role\":\"user\",\"content\":[");
      bool first_tr = true;
      while (i < non_sys_msgs.size()) {
        std::string_view next_role{};
        (void)non_sys_msgs[i]["role"].get_string().get(next_role);
        if (next_role != "tool") {
          break;
        }
        if (!first_tr) {
          out.append_char(',');
        }
        first_tr = false;
        std::string_view tc_id{};
        std::string_view tc_content{};
        (void)non_sys_msgs[i]["tool_call_id"].get_string().get(tc_id);
        (void)non_sys_msgs[i]["content"].get_string().get(tc_content);
        out.append_raw("{\"type\":\"tool_result\",\"tool_use_id\":");
        out.append_escaped_string(tc_id);
        out.append_raw(",\"content\":");
        out.append_escaped_string(tc_content);
        out.append_char('}');
        ++i;
      }
      out.append_raw("]}");
      continue;
    }

    if (!first_out) {
      out.append_char(',');
    }
    first_out = false;

    if (role == "assistant") {
      out.append_raw("{\"role\":\"assistant\",\"content\":[");
      bool first_blk = true;
      std::string_view content_str{};
      if (non_sys_msgs[i]["content"].get_string().get(content_str) == simdjson::SUCCESS &&
          !content_str.empty()) {
        first_blk = false;
        out.append_raw("{\"type\":\"text\",\"text\":");
        out.append_escaped_string(content_str);
        out.append_char('}');
      }
      simdjson::dom::array tcs;
      if (non_sys_msgs[i]["tool_calls"].get_array().get(tcs) == simdjson::SUCCESS) {
        simdjson::dom::parser arg_parser;
        const bool arg_parser_ok = (arg_parser.allocate(16 * 1024) == simdjson::SUCCESS);
        for (simdjson::dom::element tc : tcs) {
          if (!first_blk) {
            out.append_char(',');
          }
          first_blk = false;
          std::string_view tid{"call_0"};
          std::string_view tname{"unknown"};
          std::string_view targs{"{}"};
          (void)tc["id"].get_string().get(tid);
          (void)tc["function"]["name"].get_string().get(tname);
          (void)tc["function"]["arguments"].get_string().get(targs);

          out.append_raw("{\"type\":\"tool_use\",\"id\":");
          out.append_escaped_string(tid);
          out.append_raw(",\"name\":");
          out.append_escaped_string(tname);
          out.append_raw(",\"input\":");

          simdjson::dom::element parsed_args;
          if (arg_parser_ok && !targs.empty()) {
            const std::uint8_t* arg_pad = stage_padded_in_arena(targs, chunk_arena);
            if (arg_parser.parse(arg_pad, targs.size(), /*realloc_if_needed=*/false)
                        .get(parsed_args) == simdjson::SUCCESS &&
                parsed_args.type() == simdjson::dom::element_type::OBJECT) {
              write_dom_element(parsed_args, out);
            } else {
              out.append_raw("{}");
            }
          } else {
            out.append_raw("{}");
          }
          out.append_char('}');
        }
      }
      out.append_raw("]}");
    } else {
      std::string_view ucontent{};
      (void)non_sys_msgs[i]["content"].get_string().get(ucontent);
      out.append_raw("{\"role\":\"user\",\"content\":");
      out.append_escaped_string(ucontent);
      out.append_char('}');
    }
    ++i;
  }
  out.append_char(']');

  simdjson::dom::array oai_tools;
  if (root["tools"].get_array().get(oai_tools) == simdjson::SUCCESS) {
    out.append_raw(",\"tools\":[");
    bool first_t = true;
    for (simdjson::dom::element t : oai_tools) {
      simdjson::dom::element fn;
      if (t["function"].get(fn) != simdjson::SUCCESS) {
        continue;
      }
      std::string_view name{};
      if (fn["name"].get_string().get(name) != simdjson::SUCCESS) {
        continue;
      }
      if (!first_t) {
        out.append_char(',');
      }
      first_t = false;
      out.append_raw("{\"name\":");
      out.append_escaped_string(name);
      std::string_view desc{};
      if (fn["description"].get_string().get(desc) == simdjson::SUCCESS) {
        out.append_raw(",\"description\":");
        out.append_escaped_string(desc);
      }
      out.append_raw(",\"input_schema\":");
      simdjson::dom::element params;
      if (fn["parameters"].get(params) == simdjson::SUCCESS) {
        write_dom_element(params, out);
      } else {
        out.append_raw("{\"type\":\"object\",\"properties\":{}}");
      }
      out.append_char('}');
    }
    out.append_char(']');
  }

  out.append_char('}');
  return TransformResult{out.as_byte_span(), true, true, {}};
}

void ProtocolBridgeHook::close_active_anthropic_block(ArenaJsonWriter& out) noexcept {
  if (oai_to_anth_.active_kind == OpenAiToAnthropicStreamFsm::BlockKind::kNone) {
    return;
  }

  if (oai_to_anth_.active_kind == OpenAiToAnthropicStreamFsm::BlockKind::kThinking) {
    out.append_raw("event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":");
    out.append_uint64(oai_to_anth_.active_block_idx);
    out.append_raw(",\"delta\":{\"type\":\"signature_delta\",\"signature\":\"lexweir_bridged\"}}\n\n");
  } else if (oai_to_anth_.active_kind == OpenAiToAnthropicStreamFsm::BlockKind::kToolUse) {
    if (oai_to_anth_.active_tool_slot >= 0 &&
        static_cast<std::size_t>(oai_to_anth_.active_tool_slot) <
            OpenAiToAnthropicStreamFsm::kMaxToolSlots &&
        !oai_to_anth_.tool_slots[static_cast<std::size_t>(oai_to_anth_.active_tool_slot)]
             .saw_non_empty_args) {
      // Auto-emit empty object "{}" so parameterless tools never trigger
      // JSON.parse("") syntax crashes in Claude Code!
      out.append_raw("event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":");
      out.append_uint64(oai_to_anth_.active_block_idx);
      out.append_raw(",\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{}\"}}\n\n");
      oai_to_anth_.tool_slots[static_cast<std::size_t>(oai_to_anth_.active_tool_slot)]
          .saw_non_empty_args = true;
    }
  }

  out.append_raw("event: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":");
  out.append_uint64(oai_to_anth_.active_block_idx);
  out.append_raw("}\n\n");

  oai_to_anth_.active_kind = OpenAiToAnthropicStreamFsm::BlockKind::kNone;
  oai_to_anth_.active_tool_slot = -1;
}

void ProtocolBridgeHook::emit_anthropic_stream_close(ArenaJsonWriter& out) noexcept {
  if (!oai_to_anth_.message_started || oai_to_anth_.message_stopped) {
    return;
  }
  close_active_anthropic_block(out);

  out.append_raw("event: message_delta\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":");
  out.append_escaped_string(oai_to_anth_.stop_reason_view());
  out.append_raw(",\"stop_sequence\":null},\"usage\":{\"output_tokens\":");
  out.append_uint64(oai_to_anth_.output_tokens);
  out.append_raw("}}\n\n");

  out.append_raw("event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n");
  oai_to_anth_.message_stopped = true;
}

void ProtocolBridgeHook::process_openai_sse_line(
    std::string_view raw_line,
    core::ChunkArena& chunk_arena,
    ArenaJsonWriter& out) noexcept {
  const std::string_view line = trim_cr_and_spaces(raw_line);
  if (line.empty() || line.front() == ':') {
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
    emit_anthropic_stream_close(out);
    return;
  }

  const std::uint8_t* padded = stage_padded_in_arena(payload, chunk_arena);
  simdjson::dom::element chunk;
  if (parser_.parse_into_document(doc_, padded, payload.size(), /*realloc_if_needed=*/false).get(chunk) !=
          simdjson::SUCCESS ||
      chunk.type() != simdjson::dom::element_type::OBJECT) {
    return;
  }

  // Capture usage tokens whenever present (including trailing usage-only chunks)
  simdjson::dom::element usage_elem;
  if (chunk["usage"].get(usage_elem) == simdjson::SUCCESS) {
    std::uint64_t pt = 0;
    std::uint64_t ct = 0;
    if (usage_elem["prompt_tokens"].get_uint64().get(pt) == simdjson::SUCCESS) {
      oai_to_anth_.input_tokens = pt;
    }
    if (usage_elem["completion_tokens"].get_uint64().get(ct) == simdjson::SUCCESS) {
      oai_to_anth_.output_tokens = ct;
    }
  }

  if (!oai_to_anth_.message_started) {
    std::string_view msg_id{"msg_lexw_01"};
    std::string_view model_name{"lexweir-bridged"};
    (void)chunk["id"].get_string().get(msg_id);
    (void)chunk["model"].get_string().get(model_name);

    out.append_raw("event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"id\":");
    out.append_escaped_string(msg_id);
    out.append_raw(",\"type\":\"message\",\"role\":\"assistant\",\"content\":[],\"model\":");
    out.append_escaped_string(model_name);
    out.append_raw(",\"stop_reason\":null,\"stop_sequence\":null,\"usage\":{\"input_tokens\":");
    out.append_uint64(oai_to_anth_.input_tokens);
    out.append_raw(",\"output_tokens\":0}}}\n\n");
    oai_to_anth_.message_started = true;
  }

  simdjson::dom::array choices;
  if (chunk["choices"].get_array().get(choices) != simdjson::SUCCESS) {
    return;
  }
  for (simdjson::dom::element choice : choices) {
    simdjson::dom::element delta;
    if (choice["delta"].get(delta) == simdjson::SUCCESS &&
        delta.type() == simdjson::dom::element_type::OBJECT) {
      // 1. Thinking / reasoning_content (or reasoning) delta
      std::string_view reasoning{};
      const bool has_reasoning =
          (delta["reasoning_content"].get_string().get(reasoning) == simdjson::SUCCESS &&
           !reasoning.empty()) ||
          (delta["reasoning"].get_string().get(reasoning) == simdjson::SUCCESS &&
           !reasoning.empty());
      if (has_reasoning) {
        if (oai_to_anth_.active_kind != OpenAiToAnthropicStreamFsm::BlockKind::kThinking) {
          close_active_anthropic_block(out);
          oai_to_anth_.active_block_idx = oai_to_anth_.next_block_idx++;
          oai_to_anth_.active_kind = OpenAiToAnthropicStreamFsm::BlockKind::kThinking;
          out.append_raw("event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":");
          out.append_uint64(oai_to_anth_.active_block_idx);
          out.append_raw(",\"content_block\":{\"type\":\"thinking\",\"thinking\":\"\"}}\n\n");
        }
        out.append_raw("event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":");
        out.append_uint64(oai_to_anth_.active_block_idx);
        out.append_raw(",\"delta\":{\"type\":\"thinking_delta\",\"thinking\":");
        out.append_escaped_string(reasoning);
        out.append_raw("}}\n\n");
      }

      // 2. Text content delta (strictly ignore empty initial "")
      std::string_view text_chunk{};
      if (delta["content"].get_string().get(text_chunk) == simdjson::SUCCESS &&
          !text_chunk.empty()) {
        if (oai_to_anth_.active_kind != OpenAiToAnthropicStreamFsm::BlockKind::kText) {
          close_active_anthropic_block(out);
          oai_to_anth_.active_block_idx = oai_to_anth_.next_block_idx++;
          oai_to_anth_.active_kind = OpenAiToAnthropicStreamFsm::BlockKind::kText;
          out.append_raw("event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":");
          out.append_uint64(oai_to_anth_.active_block_idx);
          out.append_raw(",\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n");
        }
        out.append_raw("event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":");
        out.append_uint64(oai_to_anth_.active_block_idx);
        out.append_raw(",\"delta\":{\"type\":\"text_delta\",\"text\":");
        out.append_escaped_string(text_chunk);
        out.append_raw("}}\n\n");
      }

      // 3. Tool calls delta
      simdjson::dom::array tcs;
      if (delta["tool_calls"].get_array().get(tcs) == simdjson::SUCCESS) {
        for (simdjson::dom::element tc : tcs) {
          std::uint64_t slot_u64 = 0;
          (void)tc["index"].get_uint64().get(slot_u64);
          if (slot_u64 >= OpenAiToAnthropicStreamFsm::kMaxToolSlots) {
            continue;
          }
          const auto slot = static_cast<std::size_t>(slot_u64);
          const auto slot_i32 = static_cast<std::int32_t>(slot);

          if (oai_to_anth_.tool_slots[slot].anthropic_idx == -1) {
            close_active_anthropic_block(out);
            const std::uint32_t new_idx = oai_to_anth_.next_block_idx++;
            oai_to_anth_.tool_slots[slot].anthropic_idx =
                static_cast<std::int32_t>(new_idx);
            oai_to_anth_.active_kind = OpenAiToAnthropicStreamFsm::BlockKind::kToolUse;
            oai_to_anth_.active_block_idx = new_idx;
            oai_to_anth_.active_tool_slot = slot_i32;

            std::string_view tc_id{"toolu_lexw_01"};
            std::string_view fn_name{"tool"};
            (void)tc["id"].get_string().get(tc_id);
            (void)tc["function"]["name"].get_string().get(fn_name);

            out.append_raw("event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":");
            out.append_uint64(new_idx);
            out.append_raw(",\"content_block\":{\"type\":\"tool_use\",\"id\":");
            out.append_escaped_string(tc_id);
            out.append_raw(",\"name\":");
            out.append_escaped_string(fn_name);
            out.append_raw(",\"input\":{}}}\n\n");
          }

          std::string_view args_delta{};
          if (tc["function"]["arguments"].get_string().get(args_delta) == simdjson::SUCCESS &&
              !args_delta.empty()) {
            oai_to_anth_.tool_slots[slot].saw_non_empty_args = true;
            const auto target_idx =
                static_cast<std::uint64_t>(oai_to_anth_.tool_slots[slot].anthropic_idx);
            out.append_raw("event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":");
            out.append_uint64(target_idx);
            out.append_raw(",\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":");
            out.append_escaped_string(args_delta);
            out.append_raw("}}\n\n");
          }
        }
      }
    }

    std::string_view finish_reason{};
    if (choice["finish_reason"].get_string().get(finish_reason) == simdjson::SUCCESS &&
        !finish_reason.empty()) {
      oai_to_anth_.set_stop_reason(map_openai_finish_reason(finish_reason));
    }
    break;  // Single-choice Coding Agent stream
  }
}

void ProtocolBridgeHook::process_anthropic_sse_line(
    std::string_view raw_line,
    core::ChunkArena& chunk_arena,
    ArenaJsonWriter& out) noexcept {
  const std::string_view line = trim_cr_and_spaces(raw_line);
  static constexpr std::string_view kDataPrefix = "data:";
  if (line.rfind(kDataPrefix, 0) != 0 || anth_to_oai_.stream_done) {
    return;
  }
  const std::string_view payload = trim_cr_and_spaces(line.substr(kDataPrefix.size()));
  if (payload.empty()) {
    return;
  }

  const std::uint8_t* padded = stage_padded_in_arena(payload, chunk_arena);
  simdjson::dom::element ev;
  if (parser_.parse_into_document(doc_, padded, payload.size(), /*realloc_if_needed=*/false).get(ev) !=
          simdjson::SUCCESS ||
      ev.type() != simdjson::dom::element_type::OBJECT) {
    return;
  }

  std::string_view ev_type{};
  if (ev["type"].get_string().get(ev_type) != simdjson::SUCCESS) {
    return;
  }

  if (ev_type == "message_start" && !anth_to_oai_.emitted_role) {
    anth_to_oai_.emitted_role = true;
    out.append_raw(
        "data: {\"id\":\"chatcmpl_lexw\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\"},\"finish_reason\":null}]}\n\n");
    return;
  }

  if (ev_type == "content_block_start") {
    simdjson::dom::element cb;
    if (ev["content_block"].get(cb) == simdjson::SUCCESS) {
      std::string_view cb_type{};
      if (cb["type"].get_string().get(cb_type) == simdjson::SUCCESS &&
          cb_type == "tool_use") {
        ++anth_to_oai_.current_tool_call_index;
        std::string_view tid{"call_lexw"};
        std::string_view tname{"tool"};
        (void)cb["id"].get_string().get(tid);
        (void)cb["name"].get_string().get(tname);

        out.append_raw(
            "data: {\"id\":\"chatcmpl_lexw\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":");
        out.append_int64(anth_to_oai_.current_tool_call_index);
        out.append_raw(",\"id\":");
        out.append_escaped_string(tid);
        out.append_raw(",\"type\":\"function\",\"function\":{\"name\":");
        out.append_escaped_string(tname);
        out.append_raw(",\"arguments\":\"\"}}]},\"finish_reason\":null}]}\n\n");
      }
    }
    return;
  }

  if (ev_type == "content_block_delta") {
    simdjson::dom::element delta;
    if (ev["delta"].get(delta) != simdjson::SUCCESS) {
      return;
    }
    std::string_view dtype{};
    (void)delta["type"].get_string().get(dtype);
    if (dtype == "thinking_delta") {
      std::string_view thinking{};
      if (delta["thinking"].get_string().get(thinking) == simdjson::SUCCESS &&
          !thinking.empty()) {
        out.append_raw(
            "data: {\"id\":\"chatcmpl_lexw\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{\"reasoning_content\":");
        out.append_escaped_string(thinking);
        out.append_raw("},\"finish_reason\":null}]}\n\n");
      }
    } else if (dtype == "text_delta") {
      std::string_view txt{};
      if (delta["text"].get_string().get(txt) == simdjson::SUCCESS && !txt.empty()) {
        out.append_raw(
            "data: {\"id\":\"chatcmpl_lexw\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{\"content\":");
        out.append_escaped_string(txt);
        out.append_raw("},\"finish_reason\":null}]}\n\n");
      }
    } else if (dtype == "input_json_delta") {
      std::string_view pjson{};
      if (delta["partial_json"].get_string().get(pjson) == simdjson::SUCCESS &&
          !pjson.empty() && anth_to_oai_.current_tool_call_index >= 0) {
        out.append_raw(
            "data: {\"id\":\"chatcmpl_lexw\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":");
        out.append_int64(anth_to_oai_.current_tool_call_index);
        out.append_raw(",\"function\":{\"arguments\":");
        out.append_escaped_string(pjson);
        out.append_raw("}}]},\"finish_reason\":null}]}\n\n");
      }
    }
    return;
  }

  if (ev_type == "message_delta") {
    std::string_view stop_reason{"end_turn"};
    (void)ev["delta"]["stop_reason"].get_string().get(stop_reason);
    const std::string_view mapped = map_anthropic_stop_reason(stop_reason);
    out.append_raw(
        "data: {\"id\":\"chatcmpl_lexw\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":");
    out.append_escaped_string(mapped);
    out.append_raw("}]}\n\ndata: [DONE]\n\n");
    anth_to_oai_.stream_done = true;
  }
}

TransformResult ProtocolBridgeHook::on_response_chunk(
    std::span<const std::byte> upstream_chunk,
    core::SessionArena& /*session_arena*/,
    core::ChunkArena& chunk_arena) noexcept {
  if (!requires_protocol_bridge(ingress_, egress_)) {
    return TransformResult{upstream_chunk, false, true, {}};
  }
  if (!parser_ready_) {
    return TransformResult{{}, false, false, "simdjson_parser_uninitialized"};
  }

  ArenaJsonWriter out(chunk_arena, 8192);
  const auto* bytes = reinterpret_cast<const char*>(upstream_chunk.data());
  const std::size_t n = upstream_chunk.size();

  const bool is_oai_to_anth =
      (ingress_ == IngressProto::kAnthropicMessages &&
       egress_ == EgressProto::kOpenAiChat);
  const bool is_anth_to_oai =
      (ingress_ == IngressProto::kOpenAiChat &&
       egress_ == EgressProto::kAnthropicMessages);

  if (!is_oai_to_anth && !is_anth_to_oai) {
    return TransformResult{upstream_chunk, false, true, {}};
  }

  char* line_buf = is_oai_to_anth ? oai_to_anth_.line_buf.data()
                                  : anth_to_oai_.line_buf.data();
  std::size_t& line_len = is_oai_to_anth ? oai_to_anth_.line_len
                                         : anth_to_oai_.line_len;
  bool& overflowed = is_oai_to_anth ? oai_to_anth_.line_overflowed
                                    : anth_to_oai_.line_overflowed;
  const std::size_t max_line = OpenAiToAnthropicStreamFsm::kMaxLineBytes;

  for (std::size_t i = 0; i < n; ++i) {
    const char c = bytes[i];
    if (c == '\n') {
      if (!overflowed && line_len > 0) {
        const std::string_view full_line(line_buf, line_len);
        if (is_oai_to_anth) {
          process_openai_sse_line(full_line, chunk_arena, out);
        } else {
          process_anthropic_sse_line(full_line, chunk_arena, out);
        }
      }
      line_len = 0;
      overflowed = false;
    } else {
      if (line_len < max_line) {
        line_buf[line_len++] = c;
      } else {
        overflowed = true;
      }
    }
  }

  return TransformResult{out.as_byte_span(), true, true, {}};
}

TransformResult ProtocolBridgeHook::on_response_end(
    core::SessionArena& /*session_arena*/,
    core::ChunkArena& chunk_arena) noexcept {
  if (!requires_protocol_bridge(ingress_, egress_)) {
    return TransformResult{{}, false, true, {}};
  }

  ArenaJsonWriter out(chunk_arena, 1024);
  if (ingress_ == IngressProto::kAnthropicMessages &&
      egress_ == EgressProto::kOpenAiChat) {
    if (!oai_to_anth_.line_overflowed && oai_to_anth_.line_len > 0) {
      process_openai_sse_line(
          std::string_view(oai_to_anth_.line_buf.data(), oai_to_anth_.line_len),
          chunk_arena,
          out);
      oai_to_anth_.line_len = 0;
    }
    emit_anthropic_stream_close(out);
    return TransformResult{out.as_byte_span(), true, true, {}};
  }

  if (ingress_ == IngressProto::kOpenAiChat &&
      egress_ == EgressProto::kAnthropicMessages) {
    if (!anth_to_oai_.line_overflowed && anth_to_oai_.line_len > 0) {
      process_anthropic_sse_line(
          std::string_view(anth_to_oai_.line_buf.data(), anth_to_oai_.line_len),
          chunk_arena,
          out);
      anth_to_oai_.line_len = 0;
    }
    if (anth_to_oai_.emitted_role && !anth_to_oai_.stream_done) {
      out.append_raw(
          "data: {\"id\":\"chatcmpl_lexw\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n");
      anth_to_oai_.stream_done = true;
    }
    return TransformResult{out.as_byte_span(), true, true, {}};
  }

  return TransformResult{{}, false, true, {}};
}

}  // namespace lexweir::pipeline
