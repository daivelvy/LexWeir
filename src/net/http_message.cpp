#include "net/http_message.hpp"

#include <array>
#include <charconv>

namespace lexweir::net {
namespace {

[[nodiscard]] char ascii_lower(char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] bool iequals(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (ascii_lower(a[i]) != ascii_lower(b[i])) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] std::string_view trim_ows(std::string_view s) noexcept {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
    s.remove_prefix(1);
  }
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
    s.remove_suffix(1);
  }
  return s;
}

void collect_connection_nominated_tokens(
    std::span<const HttpHeader> headers,
    std::vector<std::string_view>& out_tokens) {
  for (const auto& h : headers) {
    if (!iequals(h.name, "connection")) {
      continue;
    }
    std::string_view rest = h.value;
    while (!rest.empty()) {
      const std::size_t comma = rest.find(',');
      const std::string_view tok =
          trim_ows(comma == std::string_view::npos ? rest : rest.substr(0, comma));
      if (!tok.empty() && !iequals(tok, "close") && !iequals(tok, "keep-alive")) {
        out_tokens.push_back(tok);
      }
      if (comma == std::string_view::npos) {
        break;
      }
      rest.remove_prefix(comma + 1);
    }
  }
}

[[nodiscard]] bool is_nominated_by_connection(
    std::string_view name,
    std::span<const std::string_view> nominated) noexcept {
  for (std::string_view tok : nominated) {
    if (iequals(name, tok)) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] std::string_view reason_phrase_for_status(std::uint16_t code) noexcept {
  switch (code) {
    case 200:
      return "OK";
    case 201:
      return "Created";
    case 204:
      return "No Content";
    case 400:
      return "Bad Request";
    case 401:
      return "Unauthorized";
    case 403:
      return "Forbidden";
    case 404:
      return "Not Found";
    case 429:
      return "Too Many Requests";
    case 500:
      return "Internal Server Error";
    case 502:
      return "Bad Gateway";
    case 503:
      return "Service Unavailable";
    case 504:
      return "Gateway Timeout";
    default:
      return "OK";
  }
}

void append_u64(std::string& out, std::uint64_t val) {
  std::array<char, 24> buf{};
  auto [ptr, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), val);
  if (ec == std::errc{}) {
    out.append(buf.data(), static_cast<std::size_t>(ptr - buf.data()));
  } else {
    out.push_back('0');
  }
}

}  // namespace

bool is_hop_by_hop_header(std::string_view header_name) noexcept {
  static constexpr std::array<std::string_view, 8> kHopHeaders = {
      "connection",
      "keep-alive",
      "proxy-authenticate",
      "proxy-authorization",
      "te",
      "trailer",
      "transfer-encoding",
      "upgrade",
  };
  for (std::string_view h : kHopHeaders) {
    if (iequals(header_name, h)) {
      return true;
    }
  }
  return false;
}

// ------------------------------------------------------------------------------
// HttpRequestParser
// ------------------------------------------------------------------------------
HttpRequestParser::HttpRequestParser() noexcept {
  llhttp_settings_init(&settings_);
  settings_.on_method = &HttpRequestParser::on_method;
  settings_.on_url = &HttpRequestParser::on_url;
  settings_.on_header_field = &HttpRequestParser::on_header_field;
  settings_.on_header_value = &HttpRequestParser::on_header_value;
  settings_.on_headers_complete = &HttpRequestParser::on_headers_complete;
  settings_.on_body = &HttpRequestParser::on_body;
  settings_.on_message_complete = &HttpRequestParser::on_message_complete;
  reset();
}

void HttpRequestParser::reset() noexcept {
  llhttp_init(&parser_, HTTP_REQUEST, &settings_);
  parser_.data = this;
  req_ = ParsedHttpRequest{};
  cur_field_.clear();
  cur_value_.clear();
  last_was_value_ = false;
  headers_complete_ = false;
  message_complete_ = false;
  error_reason_.clear();
}

void HttpRequestParser::commit_pending_header() {
  if (!cur_field_.empty()) {
    req_.headers.push_back(HttpHeader{std::move(cur_field_), std::move(cur_value_)});
    cur_field_.clear();
    cur_value_.clear();
  }
}

bool HttpRequestParser::feed(std::span<const std::byte> data) {
  if (data.empty()) {
    return true;
  }
  const llhttp_errno_t err = llhttp_execute(
      &parser_, reinterpret_cast<const char*>(data.data()), data.size());
  if (err != HPE_OK) {
    error_reason_ = llhttp_errno_name(err);
    return false;
  }
  return true;
}

int HttpRequestParser::on_method(llhttp_t* p, const char* at, std::size_t len) {
  auto* self = static_cast<HttpRequestParser*>(p->data);
  self->req_.method.append(at, len);
  return 0;
}

int HttpRequestParser::on_url(llhttp_t* p, const char* at, std::size_t len) {
  auto* self = static_cast<HttpRequestParser*>(p->data);
  self->req_.target.append(at, len);
  return 0;
}

int HttpRequestParser::on_header_field(llhttp_t* p, const char* at, std::size_t len) {
  auto* self = static_cast<HttpRequestParser*>(p->data);
  if (self->last_was_value_) {
    self->commit_pending_header();
    self->last_was_value_ = false;
  }
  self->cur_field_.append(at, len);
  return 0;
}

int HttpRequestParser::on_header_value(llhttp_t* p, const char* at, std::size_t len) {
  auto* self = static_cast<HttpRequestParser*>(p->data);
  self->last_was_value_ = true;
  self->cur_value_.append(at, len);
  return 0;
}

int HttpRequestParser::on_headers_complete(llhttp_t* p) {
  auto* self = static_cast<HttpRequestParser*>(p->data);
  self->commit_pending_header();
  if (self->req_.method.empty()) {
    const char* m = llhttp_method_name(static_cast<llhttp_method_t>(p->method));
    if (m != nullptr) {
      self->req_.method = m;
    }
  }
  self->req_.keep_alive = (llhttp_should_keep_alive(p) != 0);
  self->headers_complete_ = true;
  return 0;
}

int HttpRequestParser::on_body(llhttp_t* p, const char* at, std::size_t len) {
  auto* self = static_cast<HttpRequestParser*>(p->data);
  self->req_.body.append(at, len);
  return 0;
}

int HttpRequestParser::on_message_complete(llhttp_t* p) {
  auto* self = static_cast<HttpRequestParser*>(p->data);
  self->message_complete_ = true;
  return 0;
}

// ------------------------------------------------------------------------------
// HttpResponseStreamParser
// ------------------------------------------------------------------------------
HttpResponseStreamParser::HttpResponseStreamParser(BodyChunkCallback body_cb,
                                                   void* body_cb_ctx) noexcept {
  llhttp_settings_init(&settings_);
  settings_.on_header_field = &HttpResponseStreamParser::on_header_field;
  settings_.on_header_value = &HttpResponseStreamParser::on_header_value;
  settings_.on_headers_complete = &HttpResponseStreamParser::on_headers_complete;
  settings_.on_body = &HttpResponseStreamParser::on_body;
  settings_.on_message_complete = &HttpResponseStreamParser::on_message_complete;
  reset(body_cb, body_cb_ctx);
}

void HttpResponseStreamParser::reset(BodyChunkCallback body_cb,
                                     void* body_cb_ctx) noexcept {
  llhttp_init(&parser_, HTTP_RESPONSE, &settings_);
  parser_.data = this;
  body_cb_ = body_cb;
  body_cb_ctx_ = body_cb_ctx;
  status_code_ = 0;
  headers_.clear();
  cur_field_.clear();
  cur_value_.clear();
  last_was_value_ = false;
  headers_complete_ = false;
  message_complete_ = false;
  upstream_keep_alive_ = false;
  error_reason_.clear();
}

void HttpResponseStreamParser::commit_pending_header() {
  if (!cur_field_.empty()) {
    headers_.push_back(HttpHeader{std::move(cur_field_), std::move(cur_value_)});
    cur_field_.clear();
    cur_value_.clear();
  }
}

bool HttpResponseStreamParser::feed(std::span<const std::byte> data) {
  if (data.empty()) {
    return true;
  }
  const llhttp_errno_t err = llhttp_execute(
      &parser_, reinterpret_cast<const char*>(data.data()), data.size());
  if (err != HPE_OK) {
    error_reason_ = llhttp_errno_name(err);
    return false;
  }
  return true;
}

bool HttpResponseStreamParser::finish_eof() {
  const llhttp_errno_t err = llhttp_finish(&parser_);
  if (err != HPE_OK) {
    error_reason_ = llhttp_errno_name(err);
    return false;
  }
  return true;
}

int HttpResponseStreamParser::on_header_field(llhttp_t* p,
                                              const char* at,
                                              std::size_t len) {
  auto* self = static_cast<HttpResponseStreamParser*>(p->data);
  if (self->last_was_value_) {
    self->commit_pending_header();
    self->last_was_value_ = false;
  }
  self->cur_field_.append(at, len);
  return 0;
}

int HttpResponseStreamParser::on_header_value(llhttp_t* p,
                                              const char* at,
                                              std::size_t len) {
  auto* self = static_cast<HttpResponseStreamParser*>(p->data);
  self->last_was_value_ = true;
  self->cur_value_.append(at, len);
  return 0;
}

int HttpResponseStreamParser::on_headers_complete(llhttp_t* p) {
  auto* self = static_cast<HttpResponseStreamParser*>(p->data);
  self->commit_pending_header();
  self->status_code_ = static_cast<std::uint16_t>(p->status_code);
  self->upstream_keep_alive_ = (llhttp_should_keep_alive(p) != 0);
  self->headers_complete_ = true;
  return 0;
}

int HttpResponseStreamParser::on_body(llhttp_t* p,
                                      const char* at,
                                      std::size_t len) {
  auto* self = static_cast<HttpResponseStreamParser*>(p->data);
  if (len == 0 || self->body_cb_ == nullptr) {
    return 0;
  }
  const std::span<const std::byte> slice(
      reinterpret_cast<const std::byte*>(at), len);
  return self->body_cb_(self->body_cb_ctx_, slice);
}

int HttpResponseStreamParser::on_message_complete(llhttp_t* p) {
  auto* self = static_cast<HttpResponseStreamParser*>(p->data);
  self->upstream_keep_alive_ = (llhttp_should_keep_alive(p) != 0);
  self->message_complete_ = true;
  return 0;
}

// ------------------------------------------------------------------------------
// Header Sanitization & Serialization
// ------------------------------------------------------------------------------
std::string build_sanitized_upstream_request_head(
    std::string_view method,
    std::string_view target_path_and_query,
    std::span<const HttpHeader> client_headers,
    std::string_view upstream_host,
    std::uint16_t upstream_port,
    bool upstream_tls,
    std::size_t body_length) {
  std::vector<std::string_view> nominated;
  nominated.reserve(4);
  collect_connection_nominated_tokens(client_headers, nominated);

  std::string out;
  out.reserve(512);
  out.append(method.empty() ? "POST" : method);
  out.push_back(' ');
  out.append(target_path_and_query.empty() ? "/" : target_path_and_query);
  out.append(" HTTP/1.1\r\n");

  // 1. Mandatory Host rewrite aligned verbatim with TLS SNI
  out.append("Host: ");
  out.append(upstream_host);
  const std::uint16_t default_port = upstream_tls ? 443 : 80;
  if (upstream_port != 0 && upstream_port != default_port) {
    out.push_back(':');
    append_u64(out, upstream_port);
  }
  out.append("\r\n");

  // 2. Mandatory compression suppression so L1A always inspects plain UTF-8 JSON/SSE
  out.append("Accept-Encoding: identity\r\n");
  out.append("Connection: keep-alive\r\n");
  out.append("Content-Length: ");
  append_u64(out, body_length);
  out.append("\r\n");

  // 3. Forward remaining safe end-to-end headers
  for (const auto& h : client_headers) {
    if (iequals(h.name, "host") || iequals(h.name, "accept-encoding") ||
        iequals(h.name, "content-length") || is_hop_by_hop_header(h.name) ||
        is_nominated_by_connection(h.name, nominated)) {
      continue;
    }
    out.append(h.name);
    out.append(": ");
    out.append(h.value);
    out.append("\r\n");
  }

  out.append("\r\n");
  return out;
}

std::string build_chunked_downstream_response_head(
    std::uint16_t status_code,
    std::span<const HttpHeader> upstream_headers,
    bool downstream_keep_alive) {
  std::vector<std::string_view> nominated;
  nominated.reserve(4);
  collect_connection_nominated_tokens(upstream_headers, nominated);

  std::string out;
  out.reserve(512);
  out.append("HTTP/1.1 ");
  append_u64(out, status_code);
  out.push_back(' ');
  out.append(reason_phrase_for_status(status_code));
  out.append("\r\n");

  for (const auto& h : upstream_headers) {
    if (iequals(h.name, "content-length") || is_hop_by_hop_header(h.name) ||
        is_nominated_by_connection(h.name, nominated)) {
      continue;
    }
    out.append(h.name);
    out.append(": ");
    out.append(h.value);
    out.append("\r\n");
  }

  out.append("Transfer-Encoding: chunked\r\n");
  out.append(downstream_keep_alive ? "Connection: keep-alive\r\n\r\n"
                                   : "Connection: close\r\n\r\n");
  return out;
}

}  // namespace lexweir::net
