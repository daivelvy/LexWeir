#pragma once

#include <llhttp.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lexweir::net {

struct HttpHeader {
  std::string name;
  std::string value;
};

struct ParsedHttpRequest {
  std::string method;
  std::string target;
  std::vector<HttpHeader> headers;
  std::string body;
  bool keep_alive{true};
};

// Incremental llhttp HTTP/1.1 request parser for downstream Coding Agent traffic.
class HttpRequestParser {
 public:
  HttpRequestParser() noexcept;

  HttpRequestParser(const HttpRequestParser&) = delete;
  HttpRequestParser& operator=(const HttpRequestParser&) = delete;

  void reset() noexcept;

  [[nodiscard]] bool feed(std::span<const std::byte> data);
  [[nodiscard]] bool headers_complete() const noexcept { return headers_complete_; }
  [[nodiscard]] bool message_complete() const noexcept { return message_complete_; }
  [[nodiscard]] std::string_view error_reason() const noexcept { return error_reason_; }
  [[nodiscard]] const ParsedHttpRequest& request() const noexcept { return req_; }

 private:
  static int on_method(llhttp_t* p, const char* at, std::size_t len);
  static int on_url(llhttp_t* p, const char* at, std::size_t len);
  static int on_header_field(llhttp_t* p, const char* at, std::size_t len);
  static int on_header_value(llhttp_t* p, const char* at, std::size_t len);
  static int on_headers_complete(llhttp_t* p);
  static int on_body(llhttp_t* p, const char* at, std::size_t len);
  static int on_message_complete(llhttp_t* p);

  void commit_pending_header();

  llhttp_t parser_{};
  llhttp_settings_t settings_{};
  ParsedHttpRequest req_{};
  std::string cur_field_{};
  std::string cur_value_{};
  bool last_was_value_{false};
  bool headers_complete_{false};
  bool message_complete_{false};
  std::string error_reason_{};
};

// Zero-full-body-buffering incremental HTTP/1.1 response parser.
// Invokes BodyChunkCallback immediately on each decoded body/chunk slice using
// a non-owning span into the caller's stack read buffer (0 heap allocations in body loop).
class HttpResponseStreamParser {
 public:
  using BodyChunkCallback = int (*)(void* ctx, std::span<const std::byte> body_slice) noexcept;

  HttpResponseStreamParser(BodyChunkCallback body_cb = nullptr,
                           void* body_cb_ctx = nullptr) noexcept;

  HttpResponseStreamParser(const HttpResponseStreamParser&) = delete;
  HttpResponseStreamParser& operator=(const HttpResponseStreamParser&) = delete;

  void reset(BodyChunkCallback body_cb, void* body_cb_ctx) noexcept;

  [[nodiscard]] bool feed(std::span<const std::byte> data);
  [[nodiscard]] bool finish_eof();

  [[nodiscard]] bool headers_complete() const noexcept { return headers_complete_; }
  [[nodiscard]] bool message_complete() const noexcept { return message_complete_; }
  [[nodiscard]] bool upstream_keep_alive() const noexcept { return upstream_keep_alive_; }
  [[nodiscard]] std::uint16_t status_code() const noexcept { return status_code_; }
  [[nodiscard]] const std::vector<HttpHeader>& headers() const noexcept { return headers_; }
  [[nodiscard]] std::string_view error_reason() const noexcept { return error_reason_; }

 private:
  static int on_header_field(llhttp_t* p, const char* at, std::size_t len);
  static int on_header_value(llhttp_t* p, const char* at, std::size_t len);
  static int on_headers_complete(llhttp_t* p);
  static int on_body(llhttp_t* p, const char* at, std::size_t len);
  static int on_message_complete(llhttp_t* p);

  void commit_pending_header();

  llhttp_t parser_{};
  llhttp_settings_t settings_{};
  BodyChunkCallback body_cb_{nullptr};
  void* body_cb_ctx_{nullptr};
  std::uint16_t status_code_{0};
  std::vector<HttpHeader> headers_{};
  std::string cur_field_{};
  std::string cur_value_{};
  bool last_was_value_{false};
  bool headers_complete_{false};
  bool message_complete_{false};
  bool upstream_keep_alive_{false};
  std::string error_reason_{};
};

// Returns true if header_name is a standard RFC 9110 Hop-by-Hop transport header.
[[nodiscard]] bool is_hop_by_hop_header(std::string_view header_name) noexcept;

// Formats the upstream HTTP/1.1 request wire preamble:
// - Rewrites Host to match target_host[:target_port] (matching TLS SNI verbatim)
// - Forces Accept-Encoding: identity
// - Strips Hop-by-Hop headers + any extra headers nominated inside client's Connection header
// - Writes Connection: keep-alive and exact Content-Length
[[nodiscard]] std::string build_sanitized_upstream_request_head(
    std::string_view method,
    std::string_view target_path_and_query,
    std::span<const HttpHeader> client_headers,
    std::string_view upstream_host,
    std::uint16_t upstream_port,
    bool upstream_tls,
    std::size_t body_length);

// Formats the downstream HTTP/1.1 streaming response wire preamble using
// Transfer-Encoding: chunked while stripping upstream Hop-by-Hop headers.
[[nodiscard]] std::string build_chunked_downstream_response_head(
    std::uint16_t status_code,
    std::span<const HttpHeader> upstream_headers,
    bool downstream_keep_alive);

}  // namespace lexweir::net
