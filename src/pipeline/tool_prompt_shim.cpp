#include "pipeline/tool_prompt_shim.hpp"

#include <algorithm>
#include <cstring>
#include <memory_resource>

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

}  // namespace

void XmlToolTagInterceptFsm::configure_nonce(std::array<char, 4> hex_nonce) noexcept {
  // "<lexw_call_xxxx>" (16 bytes) and "</lexw_call_xxxx>" (17 bytes)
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
                                       std::size_t max_json_document_bytes)
    : nonce_(session_hex_nonce),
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
}

TransformResult PromptToolShimHook::on_request_body(
    std::span<const std::byte> request_body,
    core::SessionArena& /*session_arena*/,
    core::ChunkArena& chunk_arena) noexcept {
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

  // Compile tools array into a compact nonce-guarded system prompt suffix
  ArenaJsonWriter tool_prompt(chunk_arena, 2048);
  simdjson::dom::array tools_arr;
  const bool has_tools =
      (root["tools"].get_array().get(tools_arr) == simdjson::SUCCESS &&
       tools_arr.size() > 0);

  if (has_tools) {
    tool_prompt.append_raw("\n\n[LexWeir Tool Execution Protocol]\n");
    tool_prompt.append_raw("To invoke a tool, wrap strict JSON {\"name\":\"<tool_name>\",\"arguments\":{...}} inside ");
    tool_prompt.append_raw(open_tag_view());
    tool_prompt.append_raw("...");
    tool_prompt.append_raw(close_tag_view());
    tool_prompt.append_raw(". Write normal prose outside these tags. Available tools:\n");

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
      if (fn["description"].get_string().get(tdesc) == simdjson::SUCCESS && !tdesc.empty()) {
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

  ArenaJsonWriter out(chunk_arena, std::max<std::size_t>(4096, raw_sv.size() + 1024));
  out.append_char('{');
  bool first_top = true;

  // Copy all safe top-level fields EXCEPT tools, tool_choice, parallel_tool_calls, and messages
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
    write_dom_element(field.value, out);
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
    // Check if any message has role == "system"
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
        std::string_view sc{};
        (void)m["content"].get_string().get(sc);
        std::pmr::vector<char> combined(chunk_arena.resource());
        combined.reserve(sc.size() + tool_prompt.size());
        combined.insert(combined.end(), sc.begin(), sc.end());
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
        // Fold historical tool_calls into <lexw_call_xxxx> blocks in plain-text content
        std::pmr::vector<char> folded(chunk_arena.resource());
        folded.reserve(512);
        std::string_view ac{};
        if (m["content"].get_string().get(ac) == simdjson::SUCCESS && !ac.empty()) {
          folded.insert(folded.end(), ac.begin(), ac.end());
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
        // Fold role:"tool" into plain-text user message <lexw_result_xxxx id="...">...</lexw_result_xxxx>
        std::string_view tc_id{"call_0"};
        std::string_view tc_out{};
        (void)m["tool_call_id"].get_string().get(tc_id);
        (void)m["content"].get_string().get(tc_out);

        ArenaJsonWriter res_blk(chunk_arena, tc_out.size() + 64);
        res_blk.append_raw("<lexw_result_");
        res_blk.append_raw(nonce_sv);
        res_blk.append_raw(" id=\"");
        res_blk.append_raw(tc_id);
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

      // Preserve standard user messages
      emit_comma();
      write_dom_element(m, out);
    }
  }

  out.append_raw("]}");
  return TransformResult{out.as_byte_span(), true, true, {}};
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
  if (fsm_.state == XmlToolTagInterceptFsm::State::kMatchingOpenTag &&
      fsm_.hold_len > 0) {
    emit_openai_text_chunk(
        chunk_id,
        model_name,
        std::string_view(fsm_.hold_buf.data(), fsm_.hold_len),
        out);
    fsm_.hold_len = 0;
    fsm_.state = XmlToolTagInterceptFsm::State::kStreamingText;
  } else if (fsm_.state == XmlToolTagInterceptFsm::State::kCapturingToolPayload) {
    // Unclosed <lexw_call_xxxx> at stream EOF: fail-safe flush verbatim so zero bytes vanish!
    ArenaJsonWriter fallback(out);
    (void)fallback;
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
  fsm_.flushed_eof_residuals = true;
}

void PromptToolShimHook::feed_content_text(
    std::string_view chunk_id,
    std::string_view model_name,
    std::string_view delta_text,
    core::ChunkArena& chunk_arena,
    ArenaJsonWriter& out) noexcept {
  std::pmr::vector<char> safe_text(chunk_arena.resource());
  safe_text.reserve(delta_text.size() + 32);

  const std::string_view open_sv = open_tag_view();
  const std::string_view close_sv = close_tag_view();

  for (std::size_t i = 0; i < delta_text.size(); ++i) {
    const char c = delta_text[i];

  reprocess_char:
    if (fsm_.state == XmlToolTagInterceptFsm::State::kStreamingText) {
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
          // Matched complete 16-byte <lexw_call_xxxx>!
          // Flush preceding safe prose before entering tool JSON capture state.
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
        // Mismatch (e.g. `#include <iostream>` or `std::vector<std::pair<int, ...>>`):
        // Flush held prefix verbatim, reset to kStreamingText, and re-evaluate `c`!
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
        // >64KB cap exceeded: fail-safe downgrade back to plain text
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

      // Sliding suffix match against 17-byte "</lexw_call_xxxx>"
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
        } else {
          // Malformed tool JSON -> Fail-Safe plain-text fallback without crashing client!
          safe_text.insert(safe_text.end(), open_sv.begin(), open_sv.end());
          safe_text.insert(safe_text.end(), raw_tool_json.begin(), raw_tool_json.end());
          safe_text.insert(safe_text.end(), close_sv.begin(), close_sv.end());
        }

        payload_len_ = 0;
        fsm_.state = XmlToolTagInterceptFsm::State::kStreamingText;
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
    flush_residual_buffers_as_text("chatcmpl_lexw_shim", "gemini-web", out);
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
  (void)chunk["id"].get_string().get(chunk_id);
  (void)chunk["model"].get_string().get(model_name);

  simdjson::dom::array choices;
  if (chunk["choices"].get_array().get(choices) != simdjson::SUCCESS ||
      choices.size() == 0) {
    out.append_raw("data: ");
    out.append_raw(payload);
    out.append_raw("\n\n");
    return;
  }

  simdjson::dom::element c0 = choices.at(0);
  std::string_view delta_content{};
  const bool has_content =
      (c0["delta"]["content"].get_string().get(delta_content) == simdjson::SUCCESS &&
       !delta_content.empty());

  if (has_content) {
    feed_content_text(chunk_id, model_name, delta_content, chunk_arena, out);
  }

  std::string_view finish_reason{};
  const bool has_finish =
      (c0["finish_reason"].get_string().get(finish_reason) == simdjson::SUCCESS &&
       !finish_reason.empty());

  if (has_finish) {
    // Flush any incomplete hold_buf_ before emitting the finish_reason frame!
    flush_residual_buffers_as_text(chunk_id, model_name, out);

    // Red-line override: if any XML tool call was shimmed in this turn, rewrite
    // "stop" -> "tool_calls" so ZCode / Claude Code executes the tool automatically!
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

  if (!has_content) {
    out.append_raw("data: ");
    out.append_raw(payload);
    out.append_raw("\n\n");
  }
}

TransformResult PromptToolShimHook::on_response_chunk(
    std::span<const std::byte> upstream_chunk,
    core::SessionArena& /*session_arena*/,
    core::ChunkArena& chunk_arena) noexcept {
  if (!parsers_ready_) {
    return TransformResult{{}, false, false, "simdjson_parser_uninitialized"};
  }

  ArenaJsonWriter out(chunk_arena, 8192);
  const auto* bytes = reinterpret_cast<const char*>(upstream_chunk.data());
  const std::size_t n = upstream_chunk.size();

  for (std::size_t i = 0; i < n; ++i) {
    const char c = bytes[i];
    if (c == '\n') {
      if (!fsm_.sse_line_overflowed && fsm_.sse_line_len > 0) {
        process_sse_line(
            std::string_view(fsm_.sse_line_buf.data(), fsm_.sse_line_len),
            chunk_arena,
            out);
      }
      fsm_.sse_line_len = 0;
      fsm_.sse_line_overflowed = false;
    } else {
      if (fsm_.sse_line_len < XmlToolTagInterceptFsm::kMaxSseLineBytes) {
        fsm_.sse_line_buf[fsm_.sse_line_len++] = c;
      } else {
        fsm_.sse_line_overflowed = true;
      }
    }
  }

  return TransformResult{out.as_byte_span(), true, true, {}};
}

TransformResult PromptToolShimHook::on_response_end(
    core::SessionArena& /*session_arena*/,
    core::ChunkArena& chunk_arena) noexcept {
  ArenaJsonWriter out(chunk_arena, 1024);
  if (!fsm_.sse_line_overflowed && fsm_.sse_line_len > 0) {
    process_sse_line(
        std::string_view(fsm_.sse_line_buf.data(), fsm_.sse_line_len),
        chunk_arena,
        out);
    fsm_.sse_line_len = 0;
  }
  flush_residual_buffers_as_text("chatcmpl_lexw_shim", "gemini-web", out);
  return TransformResult{out.as_byte_span(), true, true, {}};
}

}  // namespace lexweir::pipeline
