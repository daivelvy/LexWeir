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

int main() {
  return lexweir::guards::harness::run_all_tests();
}
