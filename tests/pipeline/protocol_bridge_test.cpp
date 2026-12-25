#include "core/arena.hpp"
#include "guard_test_harness.hpp"
#include "pipeline/protocol_bridge.hpp"

#include <simdjson.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <memory_resource>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(__GNUC__) || defined(__clang__)
#define LEXWEIR_NOINLINE [[gnu::noinline]]
#define LEXWEIR_EXPORT_NEW __attribute__((visibility("default")))
#else
#define LEXWEIR_NOINLINE
#define LEXWEIR_EXPORT_NEW
#endif

namespace {

thread_local bool g_track_heap = false;
thread_local std::size_t g_heap_alloc_count = 0;

void* tracked_alloc(std::size_t size, std::size_t alignment) {
  if (g_track_heap) {
    ++g_heap_alloc_count;
  }
  if (size == 0) {
    size = 1;
  }
  if (alignment <= alignof(std::max_align_t)) {
    if (void* p = std::malloc(size)) {
      return p;
    }
    throw std::bad_alloc{};
  }
  void* p = nullptr;
  if (posix_memalign(&p, std::max(alignment, sizeof(void*)), size) == 0 && p != nullptr) {
    return p;
  }
  throw std::bad_alloc{};
}

class TrackingPmr final : public std::pmr::memory_resource {
 public:
  explicit TrackingPmr(std::pmr::memory_resource* up) noexcept : up_(up) {}

 private:
  void* do_allocate(std::size_t b, std::size_t a) override {
    if (g_track_heap) {
      ++g_heap_alloc_count;
    }
    return up_->allocate(b, a);
  }
  void do_deallocate(void* p, std::size_t b, std::size_t a) override {
    up_->deallocate(p, b, a);
  }
  bool do_is_equal(const std::pmr::memory_resource& o) const noexcept override {
    return this == &o;
  }
  std::pmr::memory_resource* up_;
};

struct ScopedZeroHeapCheck {
  ScopedZeroHeapCheck() noexcept
      : prev_(std::pmr::get_default_resource()), hook_(prev_) {
    std::pmr::set_default_resource(&hook_);
    g_heap_alloc_count = 0;
    g_track_heap = true;
  }
  ~ScopedZeroHeapCheck() noexcept {
    g_track_heap = false;
    std::pmr::set_default_resource(prev_);
  }
  [[nodiscard]] std::size_t count() const noexcept { return g_heap_alloc_count; }

 private:
  std::pmr::memory_resource* prev_;
  TrackingPmr hook_;
};

std::span<const std::byte> as_bytes(std::string_view sv) noexcept {
  return std::span<const std::byte>(
      reinterpret_cast<const std::byte*>(sv.data()), sv.size());
}

std::string as_string(std::span<const std::byte> sp) {
  return std::string(reinterpret_cast<const char*>(sp.data()), sp.size());
}

}  // namespace

LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void* operator new(std::size_t s) {
  return tracked_alloc(s, alignof(std::max_align_t));
}
LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void* operator new[](std::size_t s) {
  return tracked_alloc(s, alignof(std::max_align_t));
}
LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void* operator new(std::size_t s, std::align_val_t al) {
  return tracked_alloc(s, static_cast<std::size_t>(al));
}
LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void* operator new[](std::size_t s, std::align_val_t al) {
  return tracked_alloc(s, static_cast<std::size_t>(al));
}
LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete(void* p) noexcept { std::free(p); }
LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete(void* p, std::size_t) noexcept { std::free(p); }
LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete[](void* p) noexcept { std::free(p); }
LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete(void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }
LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete[](void* p, std::align_val_t) noexcept { std::free(p); }
LEXWEIR_EXPORT_NEW LEXWEIR_NOINLINE void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }

TEST(ProtocolBridgeTest, ZeroParseFastPathWhenIngressEqualsEgress) {
  using namespace lexweir::pipeline;
  EXPECT_FALSE(requires_protocol_bridge(
      IngressProto::kAnthropicMessages, EgressProto::kAnthropicMessages, ToolMode::kNative));
  EXPECT_FALSE(requires_protocol_bridge(
      IngressProto::kOpenAiChat, EgressProto::kOpenAiChat, ToolMode::kNative));
  EXPECT_TRUE(requires_protocol_bridge(
      IngressProto::kAnthropicMessages, EgressProto::kOpenAiChat, ToolMode::kNative));
  EXPECT_TRUE(requires_protocol_bridge(
      IngressProto::kOpenAiChat, EgressProto::kOpenAiChat, ToolMode::kXmlShim));
}

TEST(ProtocolBridgeTest, RewritesAnthropicRequestStripsThinkingAndSplitsOneToManyToolResults) {
  using namespace lexweir::pipeline;

  static constexpr std::string_view kAnthropicReq = R"({
    "model": "claude-sonnet-4-5",
    "max_tokens": 4096,
    "stream": true,
    "system": [
      {"type": "text", "text": "You are a C++20 coding agent.", "cache_control": {"type": "ephemeral"}},
      {"type": "text", "text": "Follow AGENTS.md."}
    ],
    "messages": [
      {
        "role": "assistant",
        "content": [
          {"type": "thinking", "thinking": "Let me inspect arena.hpp", "signature": "sig_secret_123"},
          {"type": "text", "text": "Checking files."},
          {"type": "tool_use", "id": "toolu_01", "name": "read_file", "input": {"path": "src/core/arena.hpp"}},
          {"type": "tool_use", "id": "toolu_02", "name": "run_cmd", "input": {"cmd": "ctest"}}
        ]
      },
      {
        "role": "user",
        "content": [
          {"type": "tool_result", "tool_use_id": "toolu_01", "content": "#pragma once"},
          {"type": "tool_result", "tool_use_id": "toolu_02", "is_error": true, "content": [{"type": "text", "text": "1 test failed"}]},
          {"type": "text", "text": "Fix the failing test now."}
        ]
      }
    ],
    "tools": [
      {
        "name": "read_file",
        "description": "Read a file",
        "input_schema": {"type": "object", "properties": {"path": {"type": "string"}}}
      }
    ],
    "tool_choice": {"type": "any"}
  })";

  lexweir::core::SessionArena session_arena;
  lexweir::core::ChunkArena chunk_arena;
  ProtocolBridgeHook bridge(
      IngressProto::kAnthropicMessages, EgressProto::kOpenAiChat, "glm-5.4");

  const auto res = bridge.on_request_body(as_bytes(kAnthropicReq), session_arena, chunk_arena);
  ASSERT_TRUE(res.ok);
  ASSERT_TRUE(res.modified);

  const std::string out_json = as_string(res.output_bytes);
  // Historical signature and cache_control MUST be completely stripped
  EXPECT_EQ(out_json.find("sig_secret_123"), std::string::npos);
  EXPECT_EQ(out_json.find("cache_control"), std::string::npos);

  simdjson::dom::parser verifier;
  simdjson::dom::element doc;
  ASSERT_EQ(verifier.parse(out_json).get(doc), simdjson::SUCCESS);

  std::string_view model{};
  ASSERT_EQ(doc["model"].get_string().get(model), simdjson::SUCCESS);
  EXPECT_EQ(model, "glm-5.4");

  bool include_usage = false;
  ASSERT_EQ(doc["stream_options"]["include_usage"].get_bool().get(include_usage), simdjson::SUCCESS);
  EXPECT_TRUE(include_usage);

  std::string_view tc_mode{};
  ASSERT_EQ(doc["tool_choice"].get_string().get(tc_mode), simdjson::SUCCESS);
  EXPECT_EQ(tc_mode, "required");

  // Messages must be: [0] system, [1] assistant (2 tool_calls), [2] tool #1, [3] tool #2 (with [Tool Error]), [4] user text
  simdjson::dom::array msgs;
  ASSERT_EQ(doc["messages"].get_array().get(msgs), simdjson::SUCCESS);
  ASSERT_EQ(msgs.size(), 5u);

  std::string_view r0{}, r1{}, r2{}, r3{}, r4{}, err_content{};
  (void)msgs.at(0)["role"].get_string().get(r0);
  (void)msgs.at(1)["role"].get_string().get(r1);
  (void)msgs.at(2)["role"].get_string().get(r2);
  (void)msgs.at(3)["role"].get_string().get(r3);
  (void)msgs.at(4)["role"].get_string().get(r4);
  (void)msgs.at(3)["content"].get_string().get(err_content);

  EXPECT_EQ(r0, "system");
  EXPECT_EQ(r1, "assistant");
  EXPECT_EQ(r2, "tool");
  EXPECT_EQ(r3, "tool");
  EXPECT_EQ(r4, "user");
  EXPECT_EQ(err_content, "[Tool Error] 1 test failed");
}

TEST(ProtocolBridgeTest, ChunkSplitEquivalenceAndZeroHeapAcrossOneToSeventeenByteSlices) {
  using namespace lexweir::pipeline;

  // Mixed OpenAI SSE stream: initial empty content "", reasoning_content, UTF-8 + escaped quotes text,
  // 2 tool calls (one with escaped quotes JSON args across chunks, one parameterless empty-arg tool!),
  // finish_reason: "tool_calls", usage, and [DONE].
  static constexpr std::string_view kOpenAiStream =
      "data: {\"id\":\"chatcmpl-99\",\"model\":\"glm-5.4\",\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\",\"content\":\"\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"chatcmpl-99\",\"model\":\"glm-5.4\",\"choices\":[{\"index\":0,\"delta\":{\"reasoning_content\":\"分析 C++20 内存池...\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"chatcmpl-99\",\"model\":\"glm-5.4\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"准备执行 \\\"ctest\\\" 检查。\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"chatcmpl-99\",\"model\":\"glm-5.4\",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_a1\",\"type\":\"function\",\"function\":{\"name\":\"run_bash\",\"arguments\":\"{\\\"cmd\\\":\"}}]},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"chatcmpl-99\",\"model\":\"glm-5.4\",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"\\\"ctest -V\\\"}\"}}]},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"chatcmpl-99\",\"model\":\"glm-5.4\",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":1,\"id\":\"call_b2\",\"type\":\"function\",\"function\":{\"name\":\"git_status\",\"arguments\":\"\"}}]},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"chatcmpl-99\",\"model\":\"glm-5.4\",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"tool_calls\"}],\"usage\":{\"prompt_tokens\":320,\"completion_tokens\":48}}\n\n"
      "data: [DONE]\n\n";

  lexweir::core::SessionArena session_arena;
  lexweir::core::ChunkArena chunk_arena;
  ProtocolBridgeHook bridge(IngressProto::kAnthropicMessages, EgressProto::kOpenAiChat);

  std::string baseline_output;
  constexpr std::array<std::size_t, 5> kStepSizes = {4096, 1, 7, 13, 17};

  for (std::size_t step : kStepSizes) {
    bridge.reset_stream_state();
    std::string run_output;
    run_output.reserve(4096);

    // Enforce 0 steady-state global heap allocations inside the chunk streaming loop!
    {
      ScopedZeroHeapCheck zero_heap;
      for (std::size_t pos = 0; pos < kOpenAiStream.size(); pos += step) {
        const std::size_t n = std::min(step, kOpenAiStream.size() - pos);
        const auto res = bridge.on_response_chunk(
            as_bytes(kOpenAiStream.substr(pos, n)), session_arena, chunk_arena);
        ASSERT_TRUE(res.ok);
        if (!res.output_bytes.empty()) {
          // Copy out before reset_chunk() just like async_write flushing to socket
          g_track_heap = false;
          run_output.append(
              reinterpret_cast<const char*>(res.output_bytes.data()),
              res.output_bytes.size());
          g_track_heap = true;
        }
        chunk_arena.reset_chunk();
      }
      const auto tail = bridge.on_response_end(session_arena, chunk_arena);
      ASSERT_TRUE(tail.ok);
      if (!tail.output_bytes.empty()) {
        g_track_heap = false;
        run_output.append(
            reinterpret_cast<const char*>(tail.output_bytes.data()),
            tail.output_bytes.size());
        g_track_heap = true;
      }
      chunk_arena.reset_chunk();

      EXPECT_EQ(zero_heap.count(), 0u)
          << "Steady-state SSE protocol bridge leaked global heap allocations at chunk step="
          << step;
    }

    if (baseline_output.empty()) {
      baseline_output = run_output;
    } else {
      EXPECT_EQ(run_output, baseline_output)
          << "Anthropic SSE stream output diverged under arbitrary chunk split step=" << step;
    }
  }

  // Parse every emitted "data: {...}" JSON line in baseline_output and verify
  // block bracketing, empty-arg "{}" fallback, and red-line stop_reason == "tool_use"!
  simdjson::dom::parser parser;
  std::string tool0_args;
  std::string tool1_args;
  std::string final_stop_reason;
  std::size_t starts = 0;
  std::size_t stops = 0;

  std::size_t cursor = 0;
  while (cursor < baseline_output.size()) {
    const std::size_t nl = baseline_output.find('\n', cursor);
    const std::string_view line = (nl == std::string::npos)
                                      ? std::string_view(baseline_output).substr(cursor)
                                      : std::string_view(baseline_output).substr(cursor, nl - cursor);
    cursor = (nl == std::string::npos) ? baseline_output.size() : (nl + 1);

    if (line.rfind("data: ", 0) != 0) {
      continue;
    }
    const std::string_view json_line = line.substr(6);
    simdjson::dom::element ev;
    ASSERT_EQ(parser.parse(json_line.data(), json_line.size()).get(ev), simdjson::SUCCESS);

    std::string_view ev_type{};
    ASSERT_EQ(ev["type"].get_string().get(ev_type), simdjson::SUCCESS);
    if (ev_type == "content_block_start") {
      ++starts;
    } else if (ev_type == "content_block_stop") {
      ++stops;
    } else if (ev_type == "content_block_delta") {
      std::uint64_t idx = 0;
      (void)ev["index"].get_uint64().get(idx);
      std::string_view dtype{};
      (void)ev["delta"]["type"].get_string().get(dtype);
      if (dtype == "input_json_delta") {
        std::string_view pj{};
        ASSERT_EQ(ev["delta"]["partial_json"].get_string().get(pj), simdjson::SUCCESS);
        if (idx == 2) {
          tool0_args.append(pj);
        } else if (idx == 3) {
          tool1_args.append(pj);
        }
      }
    } else if (ev_type == "message_delta") {
      std::string_view sr{};
      ASSERT_EQ(ev["delta"]["stop_reason"].get_string().get(sr), simdjson::SUCCESS);
      final_stop_reason.assign(sr);
    }
  }

  // Expect exactly 4 blocks: [0] thinking, [1] text, [2] tool_use #0, [3] tool_use #1 (empty-arg)
  EXPECT_EQ(starts, 4u);
  EXPECT_EQ(stops, 4u);
  EXPECT_EQ(tool0_args, "{\"cmd\":\"ctest -V\"}");
  EXPECT_EQ(tool1_args, "{}");
  EXPECT_EQ(final_stop_reason, "tool_use");
}

int main() {
  return lexweir::guards::harness::run_all_tests();
}
