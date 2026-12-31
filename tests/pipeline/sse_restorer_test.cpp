#include "core/arena.hpp"
#include "guard_test_harness.hpp"
#include "pipeline/secret_vault.hpp"
#include "pipeline/sse_restorer.hpp"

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

#if defined(__SANITIZE_ADDRESS__)
#define LEXWEIR_RUNNING_UNDER_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define LEXWEIR_RUNNING_UNDER_ASAN 1
#endif
#endif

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

template <typename T>
inline void escape_to_optimizer(const T* ptr) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  asm volatile("" : : "r"(ptr) : "memory");
#else
  volatile const void* sink = ptr;
  (void)sink;
#endif
}

#if !defined(LEXWEIR_RUNNING_UNDER_ASAN)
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
#endif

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

std::string feed_all_chunks(lexweir::pipeline::HoldBackRestorer& restorer,
                            std::string_view wire,
                            std::size_t chunk_size,
                            lexweir::core::ChunkArena& chunk_arena) {
  std::string collected;
  collected.reserve(wire.size() + 256);

  for (std::size_t off = 0; off < wire.size(); off += chunk_size) {
    const std::size_t len = std::min(chunk_size, wire.size() - off);
    const auto res = restorer.process_chunk(as_bytes(wire.substr(off, len)), chunk_arena);
    if (!res.ok) {
      return {};
    }
    collected.append(reinterpret_cast<const char*>(res.output_bytes.data()),
                     res.output_bytes.size());
    chunk_arena.reset_chunk();
  }
  const auto end_res = restorer.finish(chunk_arena);
  if (!end_res.ok) {
    return {};
  }
  collected.append(reinterpret_cast<const char*>(end_res.output_bytes.data()),
                   end_res.output_bytes.size());
  chunk_arena.reset_chunk();
  return collected;
}

struct ParsedSseStreams {
  std::string anthropic_text;
  std::string anthropic_partial_json;
  std::string openai_content;
  std::string openai_function_args;
  std::string openai_reasoning;
  std::size_t data_frames_parsed{0};
  bool saw_done{false};
  bool saw_anthropic_block_stop_before_text_finish{false};
};

bool parse_sse_output(std::string_view sse, ParsedSseStreams& out) {
  simdjson::dom::parser parser;
  std::size_t pos = 0;
  bool anthropic_block0_stopped = false;
  while (pos < sse.size()) {
    const std::size_t nl = sse.find('\n', pos);
    const std::size_t end = (nl == std::string_view::npos) ? sse.size() : nl;
    std::string_view line = sse.substr(pos, end - pos);
    pos = (nl == std::string_view::npos) ? sse.size() : (nl + 1);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    if (line.size() < 5 || line.substr(0, 5) != "data:") {
      continue;
    }
    std::string_view payload = line.substr(5);
    while (!payload.empty() && (payload.front() == ' ' || payload.front() == '\t')) {
      payload.remove_prefix(1);
    }
    if (payload == "[DONE]") {
      out.saw_done = true;
      continue;
    }
    simdjson::dom::element doc;
    if (parser.parse(payload).get(doc) != simdjson::SUCCESS) {
      return false;
    }
    ++out.data_frames_parsed;

    std::string_view anth_type{};
    if (doc["type"].get_string().get(anth_type) == simdjson::SUCCESS) {
      if (anth_type == "content_block_stop") {
        std::uint64_t idx = 0;
        if (doc["index"].get_uint64().get(idx) == simdjson::SUCCESS && idx == 0) {
          anthropic_block0_stopped = true;
        }
      } else if (anth_type == "content_block_delta") {
        std::uint64_t idx = 0;
        (void)doc["index"].get_uint64().get(idx);
        std::string_view dtype{};
        if (doc["delta"]["type"].get_string().get(dtype) == simdjson::SUCCESS) {
          if (dtype == "text_delta") {
            std::string_view txt{};
            if (doc["delta"]["text"].get_string().get(txt) == simdjson::SUCCESS) {
              if (idx == 0 && anthropic_block0_stopped && !txt.empty()) {
                out.saw_anthropic_block_stop_before_text_finish = true;
              }
              out.anthropic_text.append(txt);
            }
          } else if (dtype == "input_json_delta") {
            std::string_view pj{};
            if (doc["delta"]["partial_json"].get_string().get(pj) == simdjson::SUCCESS) {
              out.anthropic_partial_json.append(pj);
            }
          }
        }
      }
      continue;
    }

    simdjson::dom::array choices;
    if (doc["choices"].get_array().get(choices) == simdjson::SUCCESS) {
      for (simdjson::dom::element c : choices) {
        std::string_view content{};
        if (c["delta"]["content"].get_string().get(content) == simdjson::SUCCESS) {
          out.openai_content.append(content);
        }
        std::string_view r{};
        if (c["delta"]["reasoning_content"].get_string().get(r) == simdjson::SUCCESS) {
          out.openai_reasoning.append(r);
        }
        simdjson::dom::array tcs;
        if (c["delta"]["tool_calls"].get_array().get(tcs) == simdjson::SUCCESS) {
          for (simdjson::dom::element tc : tcs) {
            std::string_view arg{};
            if (tc["function"]["arguments"].get_string().get(arg) == simdjson::SUCCESS) {
              out.openai_function_args.append(arg);
            }
          }
        }
      }
    }
  }
  return true;
}

}  // namespace

#if !defined(LEXWEIR_RUNNING_UNDER_ASAN)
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
#endif

TEST(HoldBackRestorerTest, FuzzAllFourChannels1To17ByteChunksWithJsonEscapeSecrets) {
  using namespace lexweir::pipeline;

  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  SecretVault vault(sa);

  // Secret 1 contains embedded quotes, backslashes, newlines, and tabs!
  const std::string kSecretQuotesAndNewlines = "k\"ey\\line1\nline2\t\"end";
  const std::string kSecretApiKey =
      std::string("sk-") + "live-CANARY-99887766554433221100-SECRET";
  const std::string kSecretPem =
      std::string("-----BEGIN ") + "PRIVATE KEY-----\n" +
      "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcw\n" +
      "-----END " + "PRIVATE KEY-----";

  const auto p1 = vault.register_secret(kSecretQuotesAndNewlines);
  const auto p2 = vault.register_secret(kSecretApiKey);
  const auto p3 = vault.register_secret(kSecretPem);
  ASSERT_TRUE(p1.has_value() && p2.has_value() && p3.has_value());
  ASSERT_EQ(*p1, "__LEXW_SEC_0001_");
  ASSERT_EQ(*p2, "__LEXW_SEC_0002_");
  ASSERT_EQ(*p3, "__LEXW_SEC_0003_");

  // 1. Anthropic SSE: Channel 0 (text_delta) + Channel 1 (input_json_delta)
  // Placeholders intentionally split right across SSE frame boundaries too!
  const std::string anthropic_wire =
      "event: message_start\n"
      "data: {\"type\":\"message_start\",\"message\":{\"id\":\"msg_1\"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"Secret1=__LEXW_\"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"SEC_0001_ and __LEXW_SEC_000\"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"2_ done\"}}\n\n"
      "event: content_block_stop\n"
      "data: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"secret\\\":\\\"__LEXW_SEC_\"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"0001_\\\",\\\"pem\\\":\\\"__LEXW_\"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"SEC_0003_\\\"}\"}}\n\n"
      "event: content_block_stop\n"
      "data: {\"type\":\"content_block_stop\",\"index\":1}\n\n"
      "event: message_stop\n"
      "data: {\"type\":\"message_stop\"}\n\n";

  // 2. OpenAI SSE: Channel 2 (delta.content) + Channel 3 (function.arguments)
  const std::string openai_wire =
      "data: {\"id\":\"chatcmpl_1\",\"object\":\"chat.completion.chunk\",\"model\":\"gpt-4o\",\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\",\"reasoning_content\":\"thinking...\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"chatcmpl_1\",\"object\":\"chat.completion.chunk\",\"model\":\"gpt-4o\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Key=__LEXW_SEC_\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"chatcmpl_1\",\"object\":\"chat.completion.chunk\",\"model\":\"gpt-4o\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"0002_ raw=__LEXW_SEC_000\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"chatcmpl_1\",\"object\":\"chat.completion.chunk\",\"model\":\"gpt-4o\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"1_!\"},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"chatcmpl_1\",\"object\":\"chat.completion.chunk\",\"model\":\"gpt-4o\",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"type\":\"function\",\"function\":{\"name\":\"write_env\",\"arguments\":\"{\\\"k1\\\":\\\"__LEXW_\"}}]},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"chatcmpl_1\",\"object\":\"chat.completion.chunk\",\"model\":\"gpt-4o\",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"SEC_0001_\\\",\\\"k2\\\":\\\"__LEXW_SEC_00\"}}]},\"finish_reason\":null}]}\n\n"
      "data: {\"id\":\"chatcmpl_1\",\"object\":\"chat.completion.chunk\",\"model\":\"gpt-4o\",\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"02_\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"
      "data: [DONE]\n\n";

  HoldBackRestorer restorer(vault);
  ASSERT_TRUE(restorer.is_parser_ready());

  const std::string expected_anth_text =
      "Secret1=" + kSecretQuotesAndNewlines + " and " + kSecretApiKey + " done";
  const std::string expected_oai_content =
      "Key=" + kSecretApiKey + " raw=" + kSecretQuotesAndNewlines + "!";

  // Exhaustive chunk size sweep: every size 1..17B + larger boundaries
  const std::array<std::size_t, 20> kChunkSizes = {
      1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 23, 64, 4096};

  for (std::size_t csz : kChunkSizes) {
    // Verify Anthropic channels (text_delta + input_json_delta)
    restorer.reset();
    const std::string anth_out = feed_all_chunks(restorer, anthropic_wire, csz, ca);
    ASSERT_FALSE(anth_out.empty()) << "Failed Anthropic restore at chunk_size=" << csz;
    EXPECT_TRUE(anth_out.find("__LEXW_SEC_") == std::string::npos)
        << "Residual placeholder leaked in Anthropic output at chunk_size=" << csz;

    ParsedSseStreams anth_parsed;
    ASSERT_TRUE(parse_sse_output(anth_out, anth_parsed))
        << "Invalid SSE JSON in Anthropic output at chunk_size=" << csz;
    EXPECT_EQ(anth_parsed.anthropic_text, expected_anth_text)
        << "text_delta mismatch at chunk_size=" << csz;

    // Parse restored inner JSON from input_json_delta (MUST be valid RFC 8259 JSON!)
    simdjson::dom::parser inner_parser;
    simdjson::dom::element inner_doc;
    ASSERT_EQ(inner_parser.parse(anth_parsed.anthropic_partial_json).get(inner_doc),
              simdjson::SUCCESS)
        << "Invalid secondary-escaped input_json_delta at chunk_size=" << csz
        << " raw=" << anth_parsed.anthropic_partial_json;
    std::string_view got_s1{};
    std::string_view got_pem{};
    ASSERT_EQ(inner_doc["secret"].get_string().get(got_s1), simdjson::SUCCESS);
    ASSERT_EQ(inner_doc["pem"].get_string().get(got_pem), simdjson::SUCCESS);
    EXPECT_EQ(got_s1, kSecretQuotesAndNewlines);
    EXPECT_EQ(got_pem, kSecretPem);

    // Verify OpenAI channels (delta.content + function.arguments)
    restorer.reset();
    const std::string oai_out = feed_all_chunks(restorer, openai_wire, csz, ca);
    ASSERT_FALSE(oai_out.empty()) << "Failed OpenAI restore at chunk_size=" << csz;
    EXPECT_TRUE(oai_out.find("__LEXW_SEC_") == std::string::npos)
        << "Residual placeholder leaked in OpenAI output at chunk_size=" << csz;

    ParsedSseStreams oai_parsed;
    ASSERT_TRUE(parse_sse_output(oai_out, oai_parsed))
        << "Invalid SSE JSON in OpenAI output at chunk_size=" << csz;
    EXPECT_TRUE(oai_parsed.saw_done);
    EXPECT_EQ(oai_parsed.openai_reasoning, "thinking...");
    EXPECT_EQ(oai_parsed.openai_content, expected_oai_content)
        << "delta.content mismatch at chunk_size=" << csz;

    simdjson::dom::element oai_args_doc;
    ASSERT_EQ(inner_parser.parse(oai_parsed.openai_function_args).get(oai_args_doc),
              simdjson::SUCCESS)
        << "Invalid secondary-escaped function.arguments at chunk_size=" << csz
        << " raw=" << oai_parsed.openai_function_args;
    std::string_view got_k1{};
    std::string_view got_k2{};
    ASSERT_EQ(oai_args_doc["k1"].get_string().get(got_k1), simdjson::SUCCESS);
    ASSERT_EQ(oai_args_doc["k2"].get_string().get(got_k2), simdjson::SUCCESS);
    EXPECT_EQ(got_k1, kSecretQuotesAndNewlines);
    EXPECT_EQ(got_k2, kSecretApiKey);
  }
}

TEST(HoldBackRestorerTest, OverlappingPrefixesUnknownSlotAndTruncatedEofLossless) {
  using namespace lexweir::pipeline;

  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  SecretVault vault(sa);
  ASSERT_TRUE(vault.register_secret("SECRET_ALPHA_123456").has_value());

  const std::string wire =
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"___LEXW_SEC_0001_ and __LEXW_SEC___LEXW_SEC_0001_ and __LEXW_SEC_9999_ tail __LEXW_SEC_00\"}}\n\n"
      "event: content_block_stop\n"
      "data: {\"type\":\"content_block_stop\",\"index\":0}\n\n";

  HoldBackRestorer restorer(vault);
  const std::string out = feed_all_chunks(restorer, wire, 5, ca);

  ParsedSseStreams parsed;
  ASSERT_TRUE(parse_sse_output(out, parsed));
  EXPECT_FALSE(parsed.saw_anthropic_block_stop_before_text_finish)
      << "Held prefix bytes must flush BEFORE content_block_stop!";
  EXPECT_EQ(parsed.anthropic_text,
            "_SECRET_ALPHA_123456 and __LEXW_SEC_SECRET_ALPHA_123456 and __LEXW_SEC_9999_ tail __LEXW_SEC_00");
  EXPECT_EQ(restorer.channel_hold_len(RestoreChannel::kAnthropicTextDelta), 0u);

  // Also test raw EOF truncation without content_block_stop or trailing newline
  const std::string eof_wire =
      "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"model\":\"m1\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"partial __LEXW_SE\"},\"finish_reason\":null}]}";
  restorer.reset();
  const std::string eof_out = feed_all_chunks(restorer, eof_wire, 3, ca);
  ParsedSseStreams eof_parsed;
  ASSERT_TRUE(parse_sse_output(eof_out, eof_parsed));
  EXPECT_EQ(eof_parsed.openai_content, "partial __LEXW_SE");
  EXPECT_EQ(restorer.channel_hold_len(RestoreChannel::kOpenAiDeltaContent), 0u);
}

TEST(HoldBackRestorerTest,
     AnthropicEventHeaderAlignedWhenSwitchingChannelOrBlockIndexWithoutStop) {
  using namespace lexweir::pipeline;

  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  SecretVault vault(sa);
  ASSERT_TRUE(vault.register_secret("RESTORED_VAL_7788").has_value());

  // Synthetic/abnormal upstream Anthropic stream that switches directly from
  // index=0 text_delta (with held "__LEXW_SEC_" prefix) to index=1 input_json_delta
  // (also leaving held "__LEXW_"), and then directly to index=2 input_json_delta
  // WITHOUT emitting intermediate `event: content_block_stop` frames.
  const std::string wire =
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"head __LEXW_SEC_\"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"a\\\":\\\"__LEXW_SEC_0001_\\\",\\\"tail\\\":\\\"__LEXW_\"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":2,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"b\\\":1}\"}}\n\n"
      "event: message_stop\n"
      "data: {\"type\":\"message_stop\"}\n\n";

  HoldBackRestorer restorer(vault);
  for (std::size_t csz : {std::size_t{1}, std::size_t{3}, std::size_t{7},
                          std::size_t{16}, std::size_t{64}}) {
    restorer.reset();
    const std::string out = feed_all_chunks(restorer, wire, csz, ca);
    ASSERT_FALSE(out.empty()) << "Empty output at chunk_size=" << csz;

    // Validate strict SSE event framing: every non-empty event block separated by
    // "\n\n" MUST have exactly 1 `event:` header followed by 1 `data:` line.
    std::size_t pos = 0;
    std::size_t blocks_checked = 0;
    while (pos < out.size()) {
      const std::size_t sep = out.find("\n\n", pos);
      const std::size_t end = (sep == std::string::npos) ? out.size() : sep;
      const std::string_view block(out.data() + pos, end - pos);
      pos = (sep == std::string::npos) ? out.size() : (sep + 2);
      if (block.empty()) {
        continue;
      }
      ++blocks_checked;
      std::size_t event_lines = 0;
      std::size_t data_lines = 0;
      std::size_t lpos = 0;
      while (lpos < block.size()) {
        const std::size_t nl = block.find('\n', lpos);
        const std::size_t lend = (nl == std::string_view::npos) ? block.size() : nl;
        std::string_view line = block.substr(lpos, lend - lpos);
        if (!line.empty() && line.back() == '\r') {
          line.remove_suffix(1);
        }
        if (line.substr(0, 6) == "event:") {
          ++event_lines;
        } else if (line.substr(0, 5) == "data:") {
          ++data_lines;
        }
        lpos = (nl == std::string_view::npos) ? block.size() : (nl + 1);
      }
      EXPECT_EQ(event_lines, 1u)
          << "Duplicate or missing `event:` header at chunk_size=" << csz
          << " in SSE block:\n"
          << block;
      EXPECT_EQ(data_lines, 1u)
          << "Missing or merged `data:` line at chunk_size=" << csz
          << " in SSE block:\n"
          << block;
    }
    EXPECT_EQ(blocks_checked, 6u) << "Expected 5 delta frames (2 flushed + 3 live) + 1 stop";

    ParsedSseStreams parsed;
    ASSERT_TRUE(parse_sse_output(out, parsed));
    EXPECT_EQ(parsed.anthropic_text, "head __LEXW_SEC_");
    EXPECT_EQ(parsed.anthropic_partial_json,
              "{\"a\":\"RESTORED_VAL_7788\",\"tail\":\"__LEXW_{\"b\":1}");
  }
}

TEST(HoldBackRestorerTest, SteadyStateStreamingTenThousandFramesZeroGlobalHeapAllocations) {
  using namespace lexweir::pipeline;

  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  SecretVault vault(sa);
  ASSERT_TRUE(vault.register_secret("sk-live-ZEROHEAP-99887766554433221100").has_value());

  HoldBackRestorer restorer(vault);
  ASSERT_TRUE(restorer.is_parser_ready());

  static constexpr std::string_view kFrameA =
      "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"model\":\"gpt-4o\","
      "\"choices\":[{\"index\":0,\"delta\":{\"content\":\"token=__LEXW_SEC_\"},\"finish_reason\":null}]}\n\n";
  static constexpr std::string_view kFrameB =
      "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"model\":\"gpt-4o\","
      "\"choices\":[{\"index\":0,\"delta\":{\"content\":\"0001_ ok\\n\"},\"finish_reason\":null}]}\n\n";

  // Verify the heap trap itself catches escaped allocations (anti-false-green)
#if !defined(LEXWEIR_RUNNING_UNDER_ASAN)
  {
    ScopedZeroHeapCheck trap_self_test;
    std::string escaped(128, 'Z');
    escape_to_optimizer(escaped.data());
    ASSERT_TRUE(trap_self_test.count() >= 1u)
        << "Zero-heap trap failed to detect an escaped allocation!";
  }
#endif

  {
    ScopedZeroHeapCheck heap_guard;

    for (int i = 0; i < 5000; ++i) {
      // Feed split across 7B chunks (exercises both Layer-1 SSE splitter & Layer-2 24B hold_buf)
      for (std::size_t off = 0; off < kFrameA.size(); off += 7) {
        const auto len = std::min<std::size_t>(7, kFrameA.size() - off);
        const auto r = restorer.process_chunk(as_bytes(kFrameA.substr(off, len)), ca);
        ASSERT_TRUE(r.ok);
        escape_to_optimizer(r.output_bytes.data());
        ca.reset_chunk();
      }
      for (std::size_t off = 0; off < kFrameB.size(); off += 7) {
        const auto len = std::min<std::size_t>(7, kFrameB.size() - off);
        const auto r = restorer.process_chunk(as_bytes(kFrameB.substr(off, len)), ca);
        ASSERT_TRUE(r.ok);
        escape_to_optimizer(r.output_bytes.data());
        ca.reset_chunk();
      }
    }
    const auto fin = restorer.finish(ca);
    ASSERT_TRUE(fin.ok);
    escape_to_optimizer(fin.output_bytes.data());
    ca.reset_chunk();

    EXPECT_EQ(heap_guard.count(), 0u)
        << "HoldBackRestorer leaked global heap allocation(s) during steady-state SSE streaming!";
  }

  EXPECT_EQ(restorer.restored_placeholders_count(), 5000u);
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  return lexweir::guards::harness::run_all_tests();
}
