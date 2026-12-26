#include "core/arena.hpp"
#include "guard_test_harness.hpp"
#include "pipeline/tool_prompt_shim.hpp"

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

TEST(PromptToolShimTest, InjectsNonceToolSchemaStripsToolsFieldsAndFoldsHistory) {
  using namespace lexweir::pipeline;

  static constexpr std::string_view kReq = R"({
    "model": "gemini-2.5-pro-web",
    "stream": true,
    "messages": [
      {"role": "user", "content": "Run ctest"},
      {
        "role": "assistant",
        "content": "Running tests.",
        "tool_calls": [
          {"id": "call_1", "type": "function", "function": {"name": "bash", "arguments": "{\"cmd\":\"ctest\"}"}}
        ]
      },
      {"role": "tool", "tool_call_id": "call_1", "content": "100% tests passed"}
    ],
    "tools": [
      {"type": "function", "function": {"name": "bash", "description": "Run shell", "parameters": {"type": "object"}}}
    ],
    "tool_choice": "auto",
    "parallel_tool_calls": true
  })";

  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  PromptToolShimHook shim({'a', '7', 'f', '2'});

  const auto res = shim.on_request_body(as_bytes(kReq), sa, ca);
  ASSERT_TRUE(res.ok);
  ASSERT_TRUE(res.modified);
  const std::string out = as_string(res.output_bytes);

  simdjson::dom::parser p;
  simdjson::dom::element doc;
  ASSERT_EQ(p.parse(out).get(doc), simdjson::SUCCESS);

  // Top-level tools, tool_choice, and parallel_tool_calls MUST be stripped
  simdjson::dom::element dummy;
  EXPECT_TRUE(doc["tools"].get(dummy) != simdjson::SUCCESS);
  EXPECT_TRUE(doc["tool_choice"].get(dummy) != simdjson::SUCCESS);
  EXPECT_TRUE(doc["parallel_tool_calls"].get(dummy) != simdjson::SUCCESS);

  EXPECT_TRUE(out.find("<lexw_call_a7f2>") != std::string::npos);
  EXPECT_TRUE(out.find("<lexw_result_a7f2 id=\\\"call_1\\\">100% tests passed</lexw_result_a7f2>") !=
              std::string::npos);
}

TEST(PromptToolShimTest, PreservesCppTemplateBracketsInterceptsSplitXmlToolAndZeroHeap) {
  using namespace lexweir::pipeline;

  // Split across multiple OpenAI SSE delta.content frames AND sliced in 1..17B TCP chunks!
  static constexpr std::string_view kSidecarSse =
      "data: {\"id\":\"c1\",\"model\":\"gemini-web\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"#include <iostream>\\nstd::vector<std::pair<int, std::string>> v;\\n<lexw_ca\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"c1\",\"model\":\"gemini-web\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"ll_a7f2>{\\\"name\\\":\\\"bash\\\",\\\"arguments\\\":{\\\"command\\\":\\\"ctest --output-on-failure\\\"}}</lexw_\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"c1\",\"model\":\"gemini-web\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"call_a7f2>\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"c1\",\"model\":\"gemini-web\",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"
      "data: [DONE]\n\n";

  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  PromptToolShimHook shim({'a', '7', 'f', '2'});

  constexpr std::array<std::size_t, 5> kSteps = {4096, 1, 7, 13, 17};
  for (std::size_t step : kSteps) {
    shim.reset_stream_state();
    std::string raw_out;

    {
      ScopedZeroHeapCheck zero_heap;
      for (std::size_t pos = 0; pos < kSidecarSse.size(); pos += step) {
        const std::size_t n = std::min(step, kSidecarSse.size() - pos);
        const auto r = shim.on_response_chunk(as_bytes(kSidecarSse.substr(pos, n)), sa, ca);
        ASSERT_TRUE(r.ok);
        if (!r.output_bytes.empty()) {
          g_track_heap = false;
          raw_out.append(reinterpret_cast<const char*>(r.output_bytes.data()), r.output_bytes.size());
          g_track_heap = true;
        }
        ca.reset_chunk();
      }
      const auto tail = shim.on_response_end(sa, ca);
      ASSERT_TRUE(tail.ok);
      if (!tail.output_bytes.empty()) {
        g_track_heap = false;
        raw_out.append(reinterpret_cast<const char*>(tail.output_bytes.data()), tail.output_bytes.size());
        g_track_heap = true;
      }
      ca.reset_chunk();

      EXPECT_EQ(zero_heap.count(), 0u)
          << "PromptToolShim leaked global heap allocations at chunk step=" << step;
    }

    // Parse all emitted SSE frames and verify exact text, tool_calls, and finish_reason!
    simdjson::dom::parser parser;
    std::string assembled_text;
    std::string tool_name;
    std::string tool_args;
    std::string finish_reason;

    std::size_t cur = 0;
    while (cur < raw_out.size()) {
      const std::size_t nl = raw_out.find('\n', cur);
      const std::string_view line = (nl == std::string::npos)
                                        ? std::string_view(raw_out).substr(cur)
                                        : std::string_view(raw_out).substr(cur, nl - cur);
      cur = (nl == std::string::npos) ? raw_out.size() : (nl + 1);
      if (line.rfind("data: ", 0) != 0 || line == "data: [DONE]") {
        continue;
      }
      const std::string_view jline = line.substr(6);
      simdjson::dom::element ev;
      ASSERT_EQ(parser.parse(jline.data(), jline.size()).get(ev), simdjson::SUCCESS);
      simdjson::dom::element c0 = ev["choices"].at(0);

      std::string_view txt{};
      if (c0["delta"]["content"].get_string().get(txt) == simdjson::SUCCESS) {
        assembled_text.append(txt);
      }
      simdjson::dom::array tcs;
      if (c0["delta"]["tool_calls"].get_array().get(tcs) == simdjson::SUCCESS &&
          tcs.size() > 0) {
        std::string_view tn{}, ta{};
        (void)tcs.at(0)["function"]["name"].get_string().get(tn);
        (void)tcs.at(0)["function"]["arguments"].get_string().get(ta);
        tool_name.assign(tn);
        tool_args.assign(ta);
      }
      std::string_view fr{};
      if (c0["finish_reason"].get_string().get(fr) == simdjson::SUCCESS && !fr.empty()) {
        finish_reason.assign(fr);
      }
    }

    EXPECT_EQ(
        assembled_text,
        "#include <iostream>\nstd::vector<std::pair<int, std::string>> v;\n");
    EXPECT_EQ(tool_name, "bash");
    EXPECT_EQ(tool_args, "{\"command\":\"ctest --output-on-failure\"}");
    EXPECT_EQ(finish_reason, "tool_calls");
  }
}

TEST(PromptToolShimTest, FlushesTruncatedTagAtEofAndDowngradesMalformedToolJsonSafely) {
  using namespace lexweir::pipeline;

  // Case A: Truncated <lexw_ca at abrupt stream EOF -> MUST flush "<lexw_ca" verbatim!
  {
    static constexpr std::string_view kTruncated =
        "data: {\"id\":\"c2\",\"model\":\"gemini-web\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Hello <lexw_ca\"},\"finish_reason\":null}]}\n\n";
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    PromptToolShimHook shim({'a', '7', 'f', '2'});

    std::string out;
    const auto r1 = shim.on_response_chunk(as_bytes(kTruncated), sa, ca);
    out.append(as_string(r1.output_bytes));
    ca.reset_chunk();
    const auto r2 = shim.on_response_end(sa, ca);
    out.append(as_string(r2.output_bytes));
    ca.reset_chunk();

    EXPECT_TRUE(out.find("<lexw_ca") != std::string::npos)
        << "Truncated <lexw_ca prefix was silently swallowed on stream EOF!";
  }

  // Case B: Broken JSON inside <lexw_call_a7f2>{"name":"bash"</lexw_call_a7f2> -> fail-safe text fallback!
  {
    static constexpr std::string_view kBrokenJson =
        "data: {\"id\":\"c3\",\"model\":\"gemini-web\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"<lexw_call_a7f2>{\\\"name\\\":\\\"bash\\\"</lexw_call_a7f2>\"},\"finish_reason\":\"stop\"}]}\n\n";
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    PromptToolShimHook shim({'a', '7', 'f', '2'});

    const auto r = shim.on_response_chunk(as_bytes(kBrokenJson), sa, ca);
    ASSERT_TRUE(r.ok);
    const std::string out = as_string(r.output_bytes);
    EXPECT_EQ(shim.shimmed_tool_call_count(), 0u);
    EXPECT_TRUE(out.find("<lexw_call_a7f2>") != std::string::npos);
    EXPECT_TRUE(out.find("\"finish_reason\":\"stop\"") != std::string::npos);
  }
}

TEST(PromptToolShimTest, OpenAiRequestRewriteMapsXhighEffortAndModelWithZeroCopyFastPath) {
  using namespace lexweir::pipeline;
  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  simdjson::dom::parser parser;

  // Case A: override_model + reasoning_model_suffix + reasoning_effort_max=high
  {
    OpenAiRequestRewriteOptions opts{};
    opts.override_model = "gemini-3.1-pro";
    opts.reasoning_model_suffix = "@think=high";
    opts.reasoning_effort_max = "high";
    OpenAiRequestRewriteHook hook(opts);

    // xhigh -> clamped to high + @think=high suffix appended
    static constexpr std::string_view kXhighReq =
        R"({"model":"gpt-4o","reasoning_effort":"xhigh","stream":true,"messages":[{"role":"user","content":"solve"}]})";
    const auto r1 = hook.on_request_body(as_bytes(kXhighReq), sa, ca);
    ASSERT_TRUE(r1.ok);
    ASSERT_TRUE(r1.modified);
    const std::string out1 = as_string(r1.output_bytes);
    simdjson::dom::element doc1;
    ASSERT_EQ(parser.parse(out1).get(doc1), simdjson::SUCCESS);
    EXPECT_EQ(std::string_view(doc1["model"].get_c_str().value()), "gemini-3.1-pro@think=high");
    EXPECT_EQ(std::string_view(doc1["reasoning_effort"].get_c_str().value()), "high");
    ca.reset_chunk();

    // medium -> not downgraded, still gets reasoning suffix
    static constexpr std::string_view kMedReq =
        R"({"model":"gpt-4o","reasoning_effort":"medium","messages":[{"role":"user","content":"hi"}]})";
    const auto r2 = hook.on_request_body(as_bytes(kMedReq), sa, ca);
    ASSERT_TRUE(r2.ok);
    ASSERT_TRUE(r2.modified);
    const std::string out2 = as_string(r2.output_bytes);
    simdjson::dom::element doc2;
    ASSERT_EQ(parser.parse(out2).get(doc2), simdjson::SUCCESS);
    EXPECT_EQ(std::string_view(doc2["model"].get_c_str().value()), "gemini-3.1-pro@think=high");
    EXPECT_EQ(std::string_view(doc2["reasoning_effort"].get_c_str().value()), "medium");
    ca.reset_chunk();

    // Ordinary request without reasoning_effort -> only override_model applies, no suffix
    static constexpr std::string_view kPlainReq =
        R"({"model":"gpt-4o","messages":[{"role":"user","content":"hi"}]})";
    const auto r3 = hook.on_request_body(as_bytes(kPlainReq), sa, ca);
    ASSERT_TRUE(r3.ok);
    ASSERT_TRUE(r3.modified);
    const std::string out3 = as_string(r3.output_bytes);
    simdjson::dom::element doc3;
    ASSERT_EQ(parser.parse(out3).get(doc3), simdjson::SUCCESS);
    EXPECT_EQ(std::string_view(doc3["model"].get_c_str().value()), "gemini-3.1-pro");
    ca.reset_chunk();
  }

  // Case B: reasoning_override_model only -> zero-copy fast path for plain requests
  {
    OpenAiRequestRewriteOptions opts{};
    opts.reasoning_override_model = "gemini-3.1-pro-thinking";
    opts.reasoning_effort_max = "high";
    OpenAiRequestRewriteHook hook(opts);

    static constexpr std::string_view kPlainReq =
        R"({"model":"gemini-3.1-pro","messages":[{"role":"user","content":"hi"}]})";
    const auto r_plain = hook.on_request_body(as_bytes(kPlainReq), sa, ca);
    ASSERT_TRUE(r_plain.ok);
    EXPECT_FALSE(r_plain.modified);

    static constexpr std::string_view kXhighReq =
        R"({"model":"gemini-3.1-pro","reasoning_effort":"xhigh","messages":[{"role":"user","content":"deep"}]})";
    const auto r_think = hook.on_request_body(as_bytes(kXhighReq), sa, ca);
    ASSERT_TRUE(r_think.ok);
    ASSERT_TRUE(r_think.modified);
    const std::string out_think = as_string(r_think.output_bytes);
    simdjson::dom::element doc;
    ASSERT_EQ(parser.parse(out_think).get(doc), simdjson::SUCCESS);
    EXPECT_EQ(std::string_view(doc["model"].get_c_str().value()), "gemini-3.1-pro-thinking");
    EXPECT_EQ(std::string_view(doc["reasoning_effort"].get_c_str().value()), "high");
    ca.reset_chunk();
  }
}

TEST(PromptToolShimTest, SseReasoningAndUsagePreservedAcrossToolShimWithZeroHeap) {
  using namespace lexweir::pipeline;

  static constexpr std::string_view kSseWithReasoning =
      "data: {\"id\":\"cmpl_r1\",\"model\":\"gemini-3.1-pro-thinking\",\"choices\":[{\"index\":0,\"delta\":{\"reasoning_content\":\"Step 1: check files. \"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"cmpl_r1\",\"model\":\"gemini-3.1-pro-thinking\",\"choices\":[{\"index\":0,\"delta\":{\"reasoning_content\":\"Step 2: invoke tool.\",\"content\":\"Running tool <lexw_call_a7f2>{\\\"name\\\":\\\"read_file\\\",\\\"arguments\\\":{\\\"path\\\":\\\"src/main.cpp\\\"}}</lexw_call_a7f2>\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"cmpl_r1\",\"model\":\"gemini-3.1-pro-thinking\",\"choices\":[{\"index\":0,\"delta\":{\"reasoning\":\"Done thinking.\"},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":42,\"completion_tokens_details\":{\"reasoning_tokens\":28}}}\n\n"
      "data: [DONE]\n\n";

  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  PromptToolShimHook shim({'a', '7', 'f', '2'});

  std::string raw_out;
  raw_out.reserve(8192);

  {
    ScopedZeroHeapCheck zero_heap;
    const auto r = shim.on_response_chunk(as_bytes(kSseWithReasoning), sa, ca);
    ASSERT_TRUE(r.ok);
    if (!r.output_bytes.empty()) {
      g_track_heap = false;
      raw_out.append(reinterpret_cast<const char*>(r.output_bytes.data()), r.output_bytes.size());
      g_track_heap = true;
    }
    ca.reset_chunk();
    const auto tail = shim.on_response_end(sa, ca);
    ASSERT_TRUE(tail.ok);
    if (!tail.output_bytes.empty()) {
      g_track_heap = false;
      raw_out.append(reinterpret_cast<const char*>(tail.output_bytes.data()), tail.output_bytes.size());
      g_track_heap = true;
    }
    ca.reset_chunk();
    EXPECT_EQ(zero_heap.count(), 0u)
        << "Reasoning + ToolShim SSE path must remain 0 global heap allocations";
  }

  simdjson::dom::parser parser;
  std::string reasoning_content;
  std::string reasoning;
  std::string content;
  std::string tool_name;
  std::string finish_reason;
  std::uint64_t reasoning_tokens = 0;

  std::size_t cur = 0;
  while (cur < raw_out.size()) {
    const std::size_t nl = raw_out.find('\n', cur);
    const std::string_view line = (nl == std::string::npos)
                                      ? std::string_view(raw_out).substr(cur)
                                      : std::string_view(raw_out).substr(cur, nl - cur);
    cur = (nl == std::string::npos) ? raw_out.size() : (nl + 1);
    if (line.rfind("data: ", 0) != 0 || line == "data: [DONE]") {
      continue;
    }
    const std::string_view jline = line.substr(6);
    simdjson::dom::element ev;
    ASSERT_EQ(parser.parse(jline.data(), jline.size()).get(ev), simdjson::SUCCESS);
    simdjson::dom::array choices;
    if (ev["choices"].get_array().get(choices) == simdjson::SUCCESS && choices.size() > 0) {
      simdjson::dom::element c0 = choices.at(0);
      std::string_view sv{};
      if (c0["delta"]["reasoning_content"].get_string().get(sv) == simdjson::SUCCESS) {
        reasoning_content.append(sv);
      }
      if (c0["delta"]["reasoning"].get_string().get(sv) == simdjson::SUCCESS) {
        reasoning.append(sv);
      }
      if (c0["delta"]["content"].get_string().get(sv) == simdjson::SUCCESS) {
        content.append(sv);
      }
      simdjson::dom::array tcs;
      if (c0["delta"]["tool_calls"].get_array().get(tcs) == simdjson::SUCCESS && tcs.size() > 0) {
        std::string_view tn{};
        (void)tcs.at(0)["function"]["name"].get_string().get(tn);
        tool_name.assign(tn);
      }
      if (c0["finish_reason"].get_string().get(sv) == simdjson::SUCCESS && !sv.empty()) {
        finish_reason.assign(sv);
      }
    }
    std::uint64_t rt = 0;
    if (ev["usage"]["completion_tokens_details"]["reasoning_tokens"].get_uint64().get(rt) ==
        simdjson::SUCCESS) {
      reasoning_tokens = rt;
    }
  }

  EXPECT_EQ(reasoning_content, "Step 1: check files. Step 2: invoke tool.");
  EXPECT_EQ(reasoning, "Done thinking.");
  EXPECT_EQ(content, "Running tool ");
  EXPECT_EQ(tool_name, "read_file");
  EXPECT_EQ(finish_reason, "tool_calls");
  EXPECT_EQ(reasoning_tokens, 28u);
}

TEST(PromptToolShimTest, NonStreamJsonReasoningAndUsagePreservedWhenRewritingToolCalls) {
  using namespace lexweir::pipeline;

  static constexpr std::string_view kNonStreamJson = R"({
    "id":"cmpl_ns1",
    "object":"chat.completion",
    "model":"gemini-3.1-pro-thinking",
    "choices":[{
      "index":0,
      "message":{
        "role":"assistant",
        "reasoning_content":"Analyzing workspace layout first.",
        "reasoning":"Short trace.",
        "content":"Checking file <lexw_call_a7f2>{\"name\":\"bash\",\"arguments\":{\"command\":\"ls\"}}</lexw_call_a7f2>"
      },
      "finish_reason":"stop"
    }],
    "usage":{
      "prompt_tokens":12,
      "completion_tokens":80,
      "completion_tokens_details":{"reasoning_tokens":64}
    }
  })";

  // Mode 1: Non-stream JSON -> Non-stream JSON with tool_calls
  {
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    PromptToolShimHook shim({'a', '7', 'f', '2'}, 256 * 1024, false);

    ASSERT_TRUE(shim.on_response_chunk(as_bytes(kNonStreamJson), sa, ca).ok);
    ca.reset_chunk();
    const auto fin = shim.on_response_end(sa, ca);
    ASSERT_TRUE(fin.ok);
    const std::string out = as_string(fin.output_bytes);

    simdjson::dom::parser parser;
    simdjson::dom::element doc;
    ASSERT_EQ(parser.parse(out).get(doc), simdjson::SUCCESS);
    simdjson::dom::element msg = doc["choices"].at(0)["message"];
    EXPECT_EQ(std::string_view(msg["reasoning_content"].get_c_str().value()),
              "Analyzing workspace layout first.");
    EXPECT_EQ(std::string_view(msg["reasoning"].get_c_str().value()), "Short trace.");
    EXPECT_EQ(std::string_view(msg["content"].get_c_str().value()), "Checking file ");
    EXPECT_EQ(std::string_view(msg["tool_calls"].at(0)["function"]["name"].get_c_str().value()),
              "bash");
    EXPECT_EQ(std::string_view(doc["choices"].at(0)["finish_reason"].get_c_str().value()),
              "tool_calls");
    EXPECT_EQ(doc["usage"]["completion_tokens_details"]["reasoning_tokens"].get_uint64().value(),
              64u);
  }

  // Mode 2: Non-stream JSON -> Synthetic SSE (chained ahead of ProtocolBridgeHook)
  {
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    PromptToolShimHook shim({'a', '7', 'f', '2'}, 256 * 1024, true);

    ASSERT_TRUE(shim.on_response_chunk(as_bytes(kNonStreamJson), sa, ca).ok);
    ca.reset_chunk();
    const auto fin = shim.on_response_end(sa, ca);
    ASSERT_TRUE(fin.ok);
    const std::string out = as_string(fin.output_bytes);

    EXPECT_TRUE(out.find("\"reasoning_content\":\"Analyzing workspace layout first.\"") !=
                std::string::npos);
    EXPECT_TRUE(out.find("\"reasoning\":\"Short trace.\"") != std::string::npos);
    EXPECT_TRUE(out.find("\"name\":\"bash\"") != std::string::npos);
    EXPECT_TRUE(out.find("\"reasoning_tokens\":64") != std::string::npos);
  }
}

TEST(PromptToolShimTest, DrainsPostToolHallucinationPreservesParallelCallsAndZeroHeap) {
  using namespace lexweir::pipeline;

  // Streaming SSE: two whitespace-separated parallel tool calls followed by
  // hallucinated <lexw_result_...> and self-talk across multiple frames.
  static constexpr std::string_view kParallelHallucinationSse =
      "data: {\"id\":\"c4\",\"model\":\"gemini-web\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Checking files.\\n<lexw_call_a7f2>{\\\"name\\\":\\\"read_file\\\",\\\"arguments\\\":{\\\"path\\\":\\\"a.cpp\\\"}}</lexw_call_a7f2>\\n  <lexw_call_a7f2>{\\\"name\\\":\\\"read_file\\\",\\\"arguments\\\":{\\\"path\\\":\\\"b.cpp\\\"}}</lexw_call_a7f2>\\n<lexw_result_a7f2 id=\\\"call_1\\\">fake</lexw_result_a7f2> Wait - I should NOT fabricate!\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"c4\",\"model\":\"gemini-web\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"More hallucinated prose after tool close.\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"c4\",\"model\":\"gemini-web\",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"
      "data: [DONE]\n\n";

  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  PromptToolShimHook shim({'a', '7', 'f', '2'});

  constexpr std::array<std::size_t, 5> kSteps = {4096, 1, 7, 13, 17};
  for (std::size_t step : kSteps) {
    shim.reset_stream_state();
    std::string raw_out;

    {
      ScopedZeroHeapCheck zero_heap;
      for (std::size_t pos = 0; pos < kParallelHallucinationSse.size(); pos += step) {
        const std::size_t n = std::min(step, kParallelHallucinationSse.size() - pos);
        const auto r =
            shim.on_response_chunk(as_bytes(kParallelHallucinationSse.substr(pos, n)), sa, ca);
        ASSERT_TRUE(r.ok);
        if (!r.output_bytes.empty()) {
          g_track_heap = false;
          raw_out.append(reinterpret_cast<const char*>(r.output_bytes.data()), r.output_bytes.size());
          g_track_heap = true;
        }
        ca.reset_chunk();
      }
      const auto tail = shim.on_response_end(sa, ca);
      ASSERT_TRUE(tail.ok);
      if (!tail.output_bytes.empty()) {
        g_track_heap = false;
        raw_out.append(reinterpret_cast<const char*>(tail.output_bytes.data()), tail.output_bytes.size());
        g_track_heap = true;
      }
      ca.reset_chunk();

      EXPECT_EQ(zero_heap.count(), 0u)
          << "Post-tool drain leaked global heap allocations at chunk step=" << step;
    }

    simdjson::dom::parser parser;
    std::string assembled_text;
    std::vector<std::string> tool_names;
    std::vector<std::string> tool_args;
    std::string finish_reason;

    std::size_t cur = 0;
    while (cur < raw_out.size()) {
      const std::size_t nl = raw_out.find('\n', cur);
      const std::string_view line = (nl == std::string::npos)
                                        ? std::string_view(raw_out).substr(cur)
                                        : std::string_view(raw_out).substr(cur, nl - cur);
      cur = (nl == std::string::npos) ? raw_out.size() : (nl + 1);
      if (line.rfind("data: ", 0) != 0 || line == "data: [DONE]") {
        continue;
      }
      const std::string_view jline = line.substr(6);
      simdjson::dom::element ev;
      ASSERT_EQ(parser.parse(jline.data(), jline.size()).get(ev), simdjson::SUCCESS);
      simdjson::dom::element c0 = ev["choices"].at(0);

      std::string_view txt{};
      if (c0["delta"]["content"].get_string().get(txt) == simdjson::SUCCESS) {
        assembled_text.append(txt);
      }
      simdjson::dom::array tcs;
      if (c0["delta"]["tool_calls"].get_array().get(tcs) == simdjson::SUCCESS) {
        for (simdjson::dom::element tc : tcs) {
          std::string_view tn{}, ta{};
          (void)tc["function"]["name"].get_string().get(tn);
          (void)tc["function"]["arguments"].get_string().get(ta);
          tool_names.emplace_back(tn);
          tool_args.emplace_back(ta);
        }
      }
      std::string_view fr{};
      if (c0["finish_reason"].get_string().get(fr) == simdjson::SUCCESS && !fr.empty()) {
        finish_reason.assign(fr);
      }
    }

    EXPECT_EQ(assembled_text, "Checking files.\n");
    ASSERT_EQ(tool_names.size(), 2u);
    EXPECT_EQ(tool_names[0], "read_file");
    EXPECT_EQ(tool_args[0], "{\"path\":\"a.cpp\"}");
    EXPECT_EQ(tool_names[1], "read_file");
    EXPECT_EQ(tool_args[1], "{\"path\":\"b.cpp\"}");
    EXPECT_TRUE(assembled_text.find("lexw_result") == std::string::npos);
    EXPECT_TRUE(assembled_text.find("fabricate") == std::string::npos);
    EXPECT_TRUE(assembled_text.find("hallucinated") == std::string::npos);
    EXPECT_EQ(finish_reason, "tool_calls");
  }

  // Non-streaming JSON: parallel calls preserved and trailing hallucination drained.
  {
    static constexpr std::string_view kNonStreamHallucination =
        "{\"id\":\"c5\",\"object\":\"chat.completion\",\"model\":\"gemini-web\","
        "\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\","
        "\"content\":\"Running.\\n<lexw_call_a7f2>{\\\"name\\\":\\\"bash\\\",\\\"arguments\\\":{\\\"cmd\\\":\\\"ls\\\"}}</lexw_call_a7f2>\\n"
        "<lexw_call_a7f2>{\\\"name\\\":\\\"bash\\\",\\\"arguments\\\":{\\\"cmd\\\":\\\"pwd\\\"}}</lexw_call_a7f2>\\n"
        "<lexw_result_a7f2 id=\\\"call_1\\\">fake</lexw_result_a7f2> Wait - I should NOT fabricate!\"},"
        "\"finish_reason\":\"stop\"}]}";
    shim.reset_stream_state();
    const auto r1 = shim.on_response_chunk(as_bytes(kNonStreamHallucination), sa, ca);
    ASSERT_TRUE(r1.ok);
    ca.reset_chunk();
    const auto r2 = shim.on_response_end(sa, ca);
    ASSERT_TRUE(r2.ok);
    const std::string json_out = as_string(r2.output_bytes);
    ca.reset_chunk();

    simdjson::dom::parser parser;
    simdjson::dom::element doc;
    ASSERT_EQ(parser.parse(json_out).get(doc), simdjson::SUCCESS);
    std::string_view msg_content{};
    ASSERT_EQ(doc["choices"].at(0)["message"]["content"].get_string().get(msg_content),
              simdjson::SUCCESS);
    EXPECT_EQ(msg_content, "Running.\n");
    simdjson::dom::array tcs;
    ASSERT_EQ(doc["choices"].at(0)["message"]["tool_calls"].get_array().get(tcs),
              simdjson::SUCCESS);
    ASSERT_EQ(tcs.size(), 2u);
    std::string_view fr{};
    ASSERT_EQ(doc["choices"].at(0)["finish_reason"].get_string().get(fr), simdjson::SUCCESS);
    EXPECT_EQ(fr, "tool_calls");
  }
}

TEST(PromptToolShimTest, DerivesSessionStableSipHashNonceAcrossTurnsAndKeys) {
  using namespace lexweir::pipeline;

  constexpr std::uint64_t k0 = 0x0706050403020100ULL;
  constexpr std::uint64_t k1 = 0x0f0e0d0c0b0a0908ULL;

  static constexpr std::string_view kTurn1 = R"({
    "model": "gemini-web",
    "messages": [
      {"role": "system", "content": "You are a coding assistant."},
      {"role": "user", "content": "Inspect src/policy/agent_router.cpp"}
    ]
  })";
  static constexpr std::string_view kTurn2 = R"({
    "model": "gemini-web",
    "messages": [
      {"role": "system", "content": "You are a coding assistant."},
      {"role": "user", "content": "Inspect src/policy/agent_router.cpp"},
      {"role": "assistant", "content": "Reading file.", "tool_calls": [{"id":"call_1","type":"function","function":{"name":"read_file","arguments":"{}"}}]},
      {"role": "tool", "tool_call_id": "call_1", "content": "file contents"}
    ]
  })";
  static constexpr std::string_view kTurn3 = R"({
    "model": "gemini-web",
    "messages": [
      {"role": "system", "content": "You are a coding assistant."},
      {"role": "user", "content": "Inspect src/policy/agent_router.cpp"},
      {"role": "assistant", "content": "Reading file."},
      {"role": "tool", "tool_call_id": "call_1", "content": "file contents"},
      {"role": "user", "content": "Now check tests/policy/agent_router_test.cpp"}
    ]
  })";
  static constexpr std::string_view kOtherSession = R"({
    "model": "gemini-web",
    "messages": [
      {"role": "system", "content": "You are a coding assistant."},
      {"role": "user", "content": "Refactor src/core/arena.cpp"}
    ]
  })";

  std::array<char, 4> n1{};
  std::array<char, 4> n2{};
  std::array<char, 4> n3{};
  std::array<char, 4> n_other{};
  std::array<char, 4> n_diff_key{};
  {
    ScopedZeroHeapCheck zero_heap;
    n1 = derive_session_tool_nonce(k0, k1, kTurn1);
    n2 = derive_session_tool_nonce(k0, k1, kTurn2);
    n3 = derive_session_tool_nonce(k0, k1, kTurn3);
    n_other = derive_session_tool_nonce(k0, k1, kOtherSession);
    n_diff_key = derive_session_tool_nonce(k0 ^ 0x123456789abcdef0ULL, k1, kTurn1);
    EXPECT_EQ(zero_heap.count(), 0u);
  }

  auto is_lower_hex = [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  };
  for (char c : n1) {
    EXPECT_TRUE(is_lower_hex(c));
  }

  EXPECT_EQ(std::string_view(n1.data(), 4), std::string_view(n2.data(), 4));
  EXPECT_EQ(std::string_view(n1.data(), 4), std::string_view(n3.data(), 4));
  EXPECT_TRUE(std::string_view(n1.data(), 4) != std::string_view(n_other.data(), 4));
  EXPECT_TRUE(std::string_view(n1.data(), 4) != std::string_view(n_diff_key.data(), 4));
}

int main() {
  return lexweir::guards::harness::run_all_tests();
}
