#include "net/proxy_session.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstring>

namespace lexweir::net {
namespace {

[[nodiscard]] constexpr bool is_json_ws(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

template <std::size_t N>
void copy_fixed_str(std::array<char, N>& dst, std::string_view src) noexcept {
  dst.fill('\0');
  const std::size_t n = std::min(src.size(), N - 1);
  if (n > 0) {
    std::memcpy(dst.data(), src.data(), n);
  }
}

void skip_ws(std::string_view sv, std::size_t& pos) noexcept {
  while (pos < sv.size() && is_json_ws(sv[pos])) {
    ++pos;
  }
}

[[nodiscard]] bool read_json_str(std::string_view sv,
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

[[nodiscard]] bool skip_json_val(std::string_view sv, std::size_t& pos) noexcept {
  skip_ws(sv, pos);
  if (pos >= sv.size()) {
    return false;
  }
  const char c0 = sv[pos];
  if (c0 == '"') {
    std::string_view unused;
    return read_json_str(sv, pos, unused);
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
    if (is_json_ws(c) || c == ',' || c == '}' || c == ']') {
      return true;
    }
    ++pos;
  }
  return true;
}

void extract_rewritten_model_and_effort(
    std::string_view body,
    std::array<char, 96>& model_out,
    std::array<char, 24>& effort_out) noexcept {
  std::size_t pos = 0;
  skip_ws(body, pos);
  if (pos >= body.size() || body[pos] != '{') {
    return;
  }
  ++pos;
  while (pos < body.size()) {
    skip_ws(body, pos);
    if (pos >= body.size() || body[pos] == '}') {
      break;
    }
    std::string_view key;
    if (!read_json_str(body, pos, key)) {
      break;
    }
    skip_ws(body, pos);
    if (pos >= body.size() || body[pos] != ':') {
      break;
    }
    ++pos;
    skip_ws(body, pos);
    if (key == "model" && pos < body.size() && body[pos] == '"') {
      std::string_view val;
      if (read_json_str(body, pos, val)) {
        copy_fixed_str(model_out, val);
      }
    } else if (key == "reasoning_effort" && pos < body.size() && body[pos] == '"') {
      std::string_view val;
      if (read_json_str(body, pos, val)) {
        copy_fixed_str(effort_out, val);
      }
    } else if (key == "reasoning" && pos < body.size() && body[pos] == '{') {
      const std::size_t obj_start = pos;
      if (!skip_json_val(body, pos)) {
        break;
      }
      const std::string_view sub = body.substr(obj_start, pos - obj_start);
      std::size_t sp = 1;
      while (sp < sub.size()) {
        skip_ws(sub, sp);
        if (sp >= sub.size() || sub[sp] == '}') {
          break;
        }
        std::string_view sk;
        if (!read_json_str(sub, sp, sk)) {
          break;
        }
        skip_ws(sub, sp);
        if (sp >= sub.size() || sub[sp] != ':') {
          break;
        }
        ++sp;
        skip_ws(sub, sp);
        if (sk == "effort" && sp < sub.size() && sub[sp] == '"') {
          std::string_view ev;
          if (read_json_str(sub, sp, ev)) {
            copy_fixed_str(effort_out, ev);
          }
        } else if (!skip_json_val(sub, sp)) {
          break;
        }
        skip_ws(sub, sp);
        if (sp < sub.size() && sub[sp] == ',') {
          ++sp;
        }
      }
    } else if (!skip_json_val(body, pos)) {
      break;
    }
    skip_ws(body, pos);
    if (pos < body.size() && body[pos] == ',') {
      ++pos;
    }
  }
}

// Stack-only, zero-heap incremental sniffer extracting upstream SSE / JSON usage
// counters (OpenAI Chat, OpenAI Responses, Anthropic Messages, Gemini) across
// arbitrary chunk boundaries.
class ZeroHeapUsageSniffer {
 public:
  std::uint64_t prompt_tokens{0};
  std::uint64_t completion_tokens{0};
  std::uint64_t reasoning_tokens{0};
  std::uint64_t cache_read_tokens{0};
  std::uint64_t total_tokens{0};

  void feed(std::span<const std::byte> slice) noexcept {
    for (std::byte b : slice) {
      feed_char(static_cast<char>(b));
    }
  }

  void finalize() noexcept {
    if (total_tokens == 0 && (prompt_tokens > 0 || completion_tokens > 0)) {
      total_tokens = prompt_tokens + completion_tokens;
    }
  }

 private:
  enum class State : std::uint8_t {
    kScan = 0,
    kWaitColon = 1,
    kWaitOpenBrace = 2,
    kCaptureObj = 3,
  };

  void feed_char(char c) noexcept {
    switch (state_) {
      case State::kScan: {
        if (tail_len_ < tail_.size()) {
          tail_[tail_len_++] = c;
        } else {
          std::memmove(tail_.data(), tail_.data() + 1, tail_.size() - 1);
          tail_[tail_.size() - 1] = c;
        }
        if (c == '"' && matches_unescaped_key_tail()) {
          state_ = State::kWaitColon;
        }
        return;
      }
      case State::kWaitColon: {
        if (is_json_ws(c)) {
          return;
        }
        if (c == ':') {
          state_ = State::kWaitOpenBrace;
        } else {
          reset_to_scan_with_char(c);
        }
        return;
      }
      case State::kWaitOpenBrace: {
        if (is_json_ws(c)) {
          return;
        }
        if (c == '{') {
          state_ = State::kCaptureObj;
          depth_ = 1;
          in_str_ = false;
          escaped_ = false;
          obj_len_ = 0;
          obj_buf_[obj_len_++] = '{';
        } else {
          reset_to_scan_with_char(c);
        }
        return;
      }
      case State::kCaptureObj: {
        if (obj_len_ >= obj_buf_.size()) {
          reset_to_scan_with_char(c);
          return;
        }
        obj_buf_[obj_len_++] = c;
        if (in_str_) {
          if (escaped_) {
            escaped_ = false;
          } else if (c == '\\') {
            escaped_ = true;
          } else if (c == '"') {
            in_str_ = false;
          }
          return;
        }
        if (c == '"') {
          in_str_ = true;
        } else if (c == '{') {
          ++depth_;
        } else if (c == '}') {
          if (depth_ > 0) {
            --depth_;
          }
          if (depth_ == 0) {
            parse_usage_object(std::string_view(obj_buf_.data(), obj_len_));
            state_ = State::kScan;
            tail_len_ = 0;
          }
        }
        return;
      }
    }
  }

  void reset_to_scan_with_char(char c) noexcept {
    state_ = State::kScan;
    tail_len_ = 1;
    tail_[0] = c;
  }

  [[nodiscard]] bool matches_unescaped_key_tail() const noexcept {
    const std::string_view tv(tail_.data(), tail_len_);
    auto check_key = [&](std::string_view key) noexcept -> bool {
      if (tv.size() < key.size()) {
        return false;
      }
      if (tv.compare(tv.size() - key.size(), key.size(), key) != 0) {
        return false;
      }
      if (tv.size() > key.size()) {
        const char prev = tv[tv.size() - key.size() - 1];
        if (prev == '\\') {
          return false;
        }
      }
      return true;
    };
    return check_key("\"usage\"") || check_key("\"usageMetadata\"");
  }

  void parse_usage_object(std::string_view obj) noexcept {
    std::size_t pos = 0;
    while (pos < obj.size()) {
      if (obj[pos] != '"') {
        ++pos;
        continue;
      }
      std::string_view key;
      if (!read_json_str(obj, pos, key)) {
        return;
      }
      skip_ws(obj, pos);
      if (pos >= obj.size() || obj[pos] != ':') {
        continue;
      }
      ++pos;
      skip_ws(obj, pos);
      if (pos >= obj.size()) {
        return;
      }
      if (obj[pos] == '"') {
        std::string_view unused_str;
        if (!read_json_str(obj, pos, unused_str)) {
          return;
        }
      } else if (obj[pos] >= '0' && obj[pos] <= '9') {
        const std::size_t num_start = pos;
        while (pos < obj.size() && obj[pos] >= '0' && obj[pos] <= '9') {
          ++pos;
        }
        std::uint64_t val = 0;
        auto [ptr, ec] =
            std::from_chars(obj.data() + num_start, obj.data() + pos, val);
        if (ec == std::errc{} && ptr == obj.data() + pos) {
          apply_metric_field(key, val);
        }
      }
    }
  }

  void apply_metric_field(std::string_view key, std::uint64_t val) noexcept {
    if (key == "prompt_tokens" || key == "input_tokens" ||
        key == "promptTokenCount") {
      if (val > prompt_tokens) {
        prompt_tokens = val;
      }
    } else if (key == "completion_tokens" || key == "output_tokens" ||
               key == "candidatesTokenCount") {
      if (val > completion_tokens) {
        completion_tokens = val;
      }
    } else if (key == "reasoning_tokens" || key == "thoughtsTokenCount") {
      if (val > reasoning_tokens) {
        reasoning_tokens = val;
      }
    } else if (key == "cached_tokens" || key == "cache_read_input_tokens" ||
               key == "cachedContentTokenCount") {
      if (val > cache_read_tokens) {
        cache_read_tokens = val;
      }
    } else if (key == "total_tokens" || key == "totalTokenCount") {
      if (val > total_tokens) {
        total_tokens = val;
      }
    }
  }

  State state_{State::kScan};
  std::array<char, 20> tail_{};
  std::size_t tail_len_{0};
  std::array<char, 1024> obj_buf_{};
  std::size_t obj_len_{0};
  std::size_t depth_{0};
  bool in_str_{false};
  bool escaped_{false};
};

struct StreamRelayContext {
  int downstream_fd{-1};
  int io_timeout_ms{5000};
  pipeline::PipelineHook* hook{nullptr};
  core::SessionArena* session_arena{nullptr};
  core::ChunkArena* chunk_arena{nullptr};
  ZeroHeapUsageSniffer* usage_sniffer{nullptr};
  bool downstream_write_failed{false};
  bool hook_failed{false};
  std::size_t body_bytes_written{0};
  std::size_t chunks_flushed{0};
};

// Writes a single HTTP/1.1 chunk (`<hex>\r\n<payload>\r\n`) using stack-only
// framing buffers so the steady-state SSE streaming loop performs 0 heap allocations!
[[nodiscard]] bool write_http_chunk_zero_heap(int fd,
                                              std::span<const std::byte> payload,
                                              int timeout_ms) noexcept {
  if (payload.empty()) {
    return true;
  }
  std::array<char, 24> hex_head{};
  auto [ptr, ec] = std::to_chars(
      hex_head.data(), hex_head.data() + hex_head.size() - 2, payload.size(), 16);
  if (ec != std::errc{}) {
    return false;
  }
  *ptr++ = '\r';
  *ptr++ = '\n';
  const std::size_t head_len = static_cast<std::size_t>(ptr - hex_head.data());

  if (write_all_raw_fd(
          fd,
          std::span<const std::byte>(
              reinterpret_cast<const std::byte*>(hex_head.data()), head_len),
          timeout_ms) != StreamIoStatus::kOk) {
    return false;
  }
  if (write_all_raw_fd(fd, payload, timeout_ms) != StreamIoStatus::kOk) {
    return false;
  }
  static constexpr std::array<char, 2> kCrLf = {'\r', '\n'};
  return write_all_raw_fd(
             fd,
             std::span<const std::byte>(
                 reinterpret_cast<const std::byte*>(kCrLf.data()), kCrLf.size()),
             timeout_ms) == StreamIoStatus::kOk;
}

int on_upstream_body_slice(void* raw_ctx,
                           std::span<const std::byte> body_slice) noexcept {
  auto* ctx = static_cast<StreamRelayContext*>(raw_ctx);
  if (ctx->usage_sniffer != nullptr && !body_slice.empty()) {
    ctx->usage_sniffer->feed(body_slice);
  }
  const auto transformed = ctx->hook->on_response_chunk(
      body_slice, *ctx->session_arena, *ctx->chunk_arena);
  if (!transformed.ok) {
    ctx->hook_failed = true;
    ctx->chunk_arena->reset_chunk();
    return -1;
  }
  if (!transformed.output_bytes.empty()) {
    if (!write_http_chunk_zero_heap(
            ctx->downstream_fd, transformed.output_bytes, ctx->io_timeout_ms)) {
      ctx->downstream_write_failed = true;
      ctx->chunk_arena->reset_chunk();
      return -1;  // Abort llhttp execution immediately -> upstream socket discarded!
    }
    ctx->body_bytes_written += transformed.output_bytes.size();
    ++ctx->chunks_flushed;
  }
  // Mandatory per-frame reset so multi-minute SSE streams maintain flat RSS and 0 heap!
  ctx->chunk_arena->reset_chunk();
  return 0;
}

[[nodiscard]] bool parse_retry_after_seconds(
    std::span<const HttpHeader> headers,
    std::uint32_t& seconds_out) noexcept {
  auto ascii_iequals = [](std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
      return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
      const char ca = (a[i] >= 'A' && a[i] <= 'Z')
                          ? static_cast<char>(a[i] - 'A' + 'a')
                          : a[i];
      const char cb = (b[i] >= 'A' && b[i] <= 'Z')
                          ? static_cast<char>(b[i] - 'A' + 'a')
                          : b[i];
      if (ca != cb) {
        return false;
      }
    }
    return true;
  };
  for (const auto& h : headers) {
    if (!ascii_iequals(h.name, "retry-after")) {
      continue;
    }
    std::string_view v = h.value;
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) {
      v.remove_prefix(1);
    }
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) {
      v.remove_suffix(1);
    }
    if (v.empty()) {
      return false;
    }
    std::uint32_t parsed = 0;
    auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), parsed);
    if (ec == std::errc{} && ptr == v.data() + v.size()) {
      seconds_out = (parsed > 86400u) ? 86400u : parsed;
      return true;
    }
    return false;
  }
  return false;
}

}  // namespace

std::string format_fail_closed_502_response(
    pipeline::IngressProto ingress_proto,
    std::string_view reason) {
  std::string body;
  body.reserve(192);
  if (ingress_proto == pipeline::IngressProto::kAnthropicMessages) {
    body.append("{\"type\":\"error\",\"error\":{\"type\":\"api_error\",\"message\":\"lexweir fail_closed: ");
    body.append(reason);
    body.append("\"}}");
  } else {
    body.append("{\"error\":{\"message\":\"lexweir fail_closed: ");
    body.append(reason);
    body.append("\",\"type\":\"upstream_unavailable\"}}");
  }

  std::string resp;
  resp.reserve(160 + body.size());
  resp.append("HTTP/1.1 502 Bad Gateway\r\n");
  resp.append("Content-Type: application/json\r\n");
  resp.append("Connection: close\r\n");
  resp.append("Content-Length: ");
  resp.append(std::to_string(body.size()));
  resp.append("\r\n\r\n");
  resp.append(body);
  return resp;
}

ProxyTransactionStats forward_parsed_http_transaction(
    int downstream_fd,
    const ParsedHttpRequest& req,
    const UpstreamTargetSpec& target_upstream,
    std::string_view target_path_override,
    pipeline::IngressProto ingress_proto,
    pipeline::PipelineHook& hook,
    UpstreamPool& pool,
    core::SessionArena& session_arena,
    core::ChunkArena& chunk_arena,
    int io_timeout_ms) {
  ProxyTransactionStats stats{};
  configure_stream_fd_nonblocking_nosigpipe(downstream_fd);
  std::array<std::byte, 8192> io_buf{};

  const std::span<const std::byte> raw_req_body(
      reinterpret_cast<const std::byte*>(req.body.data()), req.body.size());

  // 1. Transform request body via L1A PipelineHook
  const auto req_tx = hook.on_request_body(raw_req_body, session_arena, chunk_arena);
  if (!req_tx.ok) {
    chunk_arena.reset_chunk();
    return stats;
  }
  const std::span<const std::byte> upstream_body =
      req_tx.modified ? req_tx.output_bytes : raw_req_body;
  stats.request_body_modified = req_tx.modified;
  if (req_tx.modified && !upstream_body.empty()) {
    extract_rewritten_model_and_effort(
        std::string_view(reinterpret_cast<const char*>(upstream_body.data()),
                         upstream_body.size()),
        stats.rewritten_model,
        stats.rewritten_effort);
  }

  // 2. Acquire upstream Keep-Alive connection (or fail_closed 502)
  const auto t_acquire_start = std::chrono::steady_clock::now();
  auto acq = pool.acquire(target_upstream, io_timeout_ms);
  stats.upstream_wait_us += static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - t_acquire_start)
          .count());
  if (!acq.conn.valid()) {
    chunk_arena.reset_chunk();
    const std::string err_resp =
        format_fail_closed_502_response(ingress_proto, acq.error_reason);
    (void)write_all_raw_fd(
        downstream_fd,
        std::span<const std::byte>(
            reinterpret_cast<const std::byte*>(err_resp.data()), err_resp.size()),
        io_timeout_ms);
    stats.status_code = 502;
    stats.fail_closed_502_emitted = true;
    return stats;
  }
  stats.reused_upstream_connection = acq.reused_from_pool;

  // 3. Serialize & send sanitized upstream request headers + body
  const std::string_view effective_path =
      target_path_override.empty() ? std::string_view(req.target) : target_path_override;
  const std::string req_head = build_sanitized_upstream_request_head(
      req.method,
      effective_path,
      req.headers,
      target_upstream.host,
      target_upstream.port,
      target_upstream.use_tls,
      upstream_body.size());

  const auto t_request_sent = std::chrono::steady_clock::now();
  if (acq.conn.write_all(
          std::span<const std::byte>(
              reinterpret_cast<const std::byte*>(req_head.data()), req_head.size()),
          io_timeout_ms) != StreamIoStatus::kOk ||
      (!upstream_body.empty() &&
       acq.conn.write_all(upstream_body, io_timeout_ms) != StreamIoStatus::kOk)) {
    chunk_arena.reset_chunk();
    return stats;  // acq.conn destructor closes broken upstream socket
  }
  chunk_arena.reset_chunk();

  // 4. Stream upstream HTTP response headers + body chunks with 0 full-body buffering!
  ZeroHeapUsageSniffer usage_sniffer;
  StreamRelayContext relay_ctx{};
  relay_ctx.downstream_fd = downstream_fd;
  relay_ctx.io_timeout_ms = io_timeout_ms;
  relay_ctx.hook = &hook;
  relay_ctx.session_arena = &session_arena;
  relay_ctx.chunk_arena = &chunk_arena;
  relay_ctx.usage_sniffer = &usage_sniffer;

  HttpResponseStreamParser resp_parser;
  struct DeferredBodyTrampoline {
    HttpResponseStreamParser* parser{nullptr};
    StreamRelayContext* relay{nullptr};
    bool downstream_keep_alive{true};
    bool flushed_response_head{false};
    std::chrono::steady_clock::time_point t_sent{};
    std::uint64_t* ttft_us_out{nullptr};

    void ensure_head_flushed() {
      if (flushed_response_head || !parser->headers_complete()) {
        return;
      }
      flushed_response_head = true;
      const auto now = std::chrono::steady_clock::now();
      *ttft_us_out = static_cast<std::uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(now - t_sent).count());

      const std::string resp_head = build_chunked_downstream_response_head(
          parser->status_code(), parser->headers(), downstream_keep_alive);
      if (write_all_raw_fd(
              relay->downstream_fd,
              std::span<const std::byte>(
                  reinterpret_cast<const std::byte*>(resp_head.data()),
                  resp_head.size()),
              relay->io_timeout_ms) != StreamIoStatus::kOk) {
        relay->downstream_write_failed = true;
      }
    }

    static int cb(void* ctx_ptr, std::span<const std::byte> body_slice) noexcept {
      auto* self = static_cast<DeferredBodyTrampoline*>(ctx_ptr);
      self->ensure_head_flushed();
      if (self->relay->downstream_write_failed) {
        return -1;
      }
      if (self->parser->status_code() >= 400) {
        if (!body_slice.empty()) {
          if (!write_http_chunk_zero_heap(
                  self->relay->downstream_fd, body_slice, self->relay->io_timeout_ms)) {
            self->relay->downstream_write_failed = true;
            return -1;
          }
          self->relay->body_bytes_written += body_slice.size();
          ++self->relay->chunks_flushed;
        }
        return 0;
      }
      return on_upstream_body_slice(self->relay, body_slice);
    }
  };

  DeferredBodyTrampoline tramp{
      &resp_parser, &relay_ctx, req.keep_alive, false, t_request_sent, &stats.ttft_us};
  resp_parser.reset(&DeferredBodyTrampoline::cb, &tramp);

  while (!resp_parser.message_complete()) {
    const auto t_rd_start = std::chrono::steady_clock::now();
    const auto rd = acq.conn.read_some(io_buf, io_timeout_ms);
    stats.upstream_wait_us += static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - t_rd_start)
            .count());
    if (rd.status == StreamIoStatus::kOk) {
      const bool parse_ok = resp_parser.feed(
          std::span<const std::byte>(io_buf.data(), rd.bytes_transferred));
      tramp.ensure_head_flushed();
      if (!parse_ok || relay_ctx.downstream_write_failed || relay_ctx.hook_failed) {
        return stats;
      }
      continue;
    }
    if (rd.status == StreamIoStatus::kEof) {
      (void)resp_parser.finish_eof();
      break;
    }
    return stats;
  }

  tramp.ensure_head_flushed();
  if (!resp_parser.message_complete() || relay_ctx.downstream_write_failed ||
      relay_ctx.hook_failed) {
    return stats;
  }

  // 5. Flush trailing FSM bytes (e.g. closing Anthropic message_stop) + 0\r\n\r\n terminator
  if (resp_parser.status_code() < 400) {
    const auto tail = hook.on_response_end(session_arena, chunk_arena);
    if (!tail.ok) {
      chunk_arena.reset_chunk();
      return stats;
    }
    if (!tail.output_bytes.empty()) {
      if (!write_http_chunk_zero_heap(downstream_fd, tail.output_bytes, io_timeout_ms)) {
        chunk_arena.reset_chunk();
        return stats;
      }
      relay_ctx.body_bytes_written += tail.output_bytes.size();
      ++relay_ctx.chunks_flushed;
    }
    chunk_arena.reset_chunk();
  }

  static constexpr std::string_view kFinalChunk = "0\r\n\r\n";
  if (write_all_raw_fd(
          downstream_fd,
          std::span<const std::byte>(
              reinterpret_cast<const std::byte*>(kFinalChunk.data()),
              kFinalChunk.size()),
          io_timeout_ms) != StreamIoStatus::kOk) {
    return stats;
  }

  stats.ok = true;
  stats.status_code = resp_parser.status_code();
  if (stats.status_code == 429) {
    std::uint32_t retry_sec = 0;
    if (parse_retry_after_seconds(resp_parser.headers(), retry_sec)) {
      stats.has_retry_after = true;
      stats.retry_after_sec = retry_sec;
    }
  }
  stats.downstream_body_bytes = relay_ctx.body_bytes_written;
  stats.downstream_chunks_flushed = relay_ctx.chunks_flushed;
  usage_sniffer.finalize();
  stats.prompt_tokens = usage_sniffer.prompt_tokens;
  stats.completion_tokens = usage_sniffer.completion_tokens;
  stats.reasoning_tokens = usage_sniffer.reasoning_tokens;
  stats.cache_read_tokens = usage_sniffer.cache_read_tokens;
  stats.total_tokens = usage_sniffer.total_tokens;

  // 6. Return upstream connection to Keep-Alive pool ONLY on clean message_complete!
  if (resp_parser.upstream_keep_alive()) {
    pool.release(target_upstream, std::move(acq.conn));
    stats.returned_upstream_to_pool = true;
  }
  return stats;
}

ProxyTransactionStats forward_single_http_transaction(
    int downstream_fd,
    const UpstreamTargetSpec& target_upstream,
    std::string_view target_path_override,
    pipeline::IngressProto ingress_proto,
    pipeline::PipelineHook& hook,
    UpstreamPool& pool,
    core::SessionArena& session_arena,
    core::ChunkArena& chunk_arena,
    int io_timeout_ms) {
  configure_stream_fd_nonblocking_nosigpipe(downstream_fd);
  HttpRequestParser req_parser;
  std::array<std::byte, 8192> io_buf{};
  while (!req_parser.message_complete()) {
    const auto rd = read_some_raw_fd(downstream_fd, io_buf, io_timeout_ms);
    if (rd.status != StreamIoStatus::kOk) {
      return ProxyTransactionStats{};
    }
    if (!req_parser.feed(std::span<const std::byte>(io_buf.data(), rd.bytes_transferred))) {
      return ProxyTransactionStats{};
    }
  }
  return forward_parsed_http_transaction(
      downstream_fd,
      req_parser.request(),
      target_upstream,
      target_path_override,
      ingress_proto,
      hook,
      pool,
      session_arena,
      chunk_arena,
      io_timeout_ms);
}

}  // namespace lexweir::net
