#pragma once

#include "core/arena.hpp"

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <string_view>
#include <vector>

namespace lexweir::pipeline {

// Zero-heap JSON & SSE frame builder backed exclusively by core::ChunkArena.
// Reserves contiguous inline PMR storage up front so steady-state SSE chunk
// rewrites perform zero global ::operator new / malloc calls.
class ArenaJsonWriter {
 public:
  explicit ArenaJsonWriter(core::ChunkArena& arena,
                           std::size_t initial_reserve = 8192)
      : buf_(arena.resource()) {
    buf_.reserve(initial_reserve);
  }

  void append_char(char c) { buf_.push_back(c); }

  void append_raw(std::string_view sv) {
    buf_.insert(buf_.end(), sv.begin(), sv.end());
  }

  void append_bool(bool v) { append_raw(v ? "true" : "false"); }

  void append_uint64(std::uint64_t v) {
    std::array<char, 24> tmp{};
    auto [ptr, ec] = std::to_chars(tmp.data(), tmp.data() + tmp.size(), v);
    if (ec == std::errc{}) {
      append_raw(std::string_view(tmp.data(), static_cast<std::size_t>(ptr - tmp.data())));
    } else {
      append_char('0');
    }
  }

  void append_int64(std::int64_t v) {
    std::array<char, 24> tmp{};
    auto [ptr, ec] = std::to_chars(tmp.data(), tmp.data() + tmp.size(), v);
    if (ec == std::errc{}) {
      append_raw(std::string_view(tmp.data(), static_cast<std::size_t>(ptr - tmp.data())));
    } else {
      append_char('0');
    }
  }

  void append_double(double v) {
    std::array<char, 32> tmp{};
    auto [ptr, ec] = std::to_chars(tmp.data(), tmp.data() + tmp.size(), v);
    if (ec == std::errc{}) {
      append_raw(std::string_view(tmp.data(), static_cast<std::size_t>(ptr - tmp.data())));
    } else {
      append_char('0');
    }
  }

  // Writes a quoted RFC 8259 JSON string ("..."), properly escaping embedded
  // quotes, backslashes, and control characters (< 0x20).
  void append_escaped_string(std::string_view raw) {
    static constexpr char kHex[] = "0123456789abcdef";
    buf_.push_back('"');
    for (unsigned char uc : raw) {
      switch (uc) {
        case '"':
          append_raw("\\\"");
          break;
        case '\\':
          append_raw("\\\\");
          break;
        case '\b':
          append_raw("\\b");
          break;
        case '\f':
          append_raw("\\f");
          break;
        case '\n':
          append_raw("\\n");
          break;
        case '\r':
          append_raw("\\r");
          break;
        case '\t':
          append_raw("\\t");
          break;
        default:
          if (uc < 0x20) {
            std::array<char, 6> esc = {'\\', 'u', '0', '0',
                                       kHex[(uc >> 4) & 0x0F], kHex[uc & 0x0F]};
            append_raw(std::string_view(esc.data(), esc.size()));
          } else {
            buf_.push_back(static_cast<char>(uc));
          }
          break;
      }
    }
    buf_.push_back('"');
  }

  [[nodiscard]] bool empty() const noexcept { return buf_.empty(); }
  [[nodiscard]] std::size_t size() const noexcept { return buf_.size(); }

  [[nodiscard]] std::string_view as_string_view() const noexcept {
    return std::string_view(buf_.data(), buf_.size());
  }

  [[nodiscard]] std::span<const std::byte> as_byte_span() const noexcept {
    return std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(buf_.data()), buf_.size());
  }

 private:
  std::pmr::vector<char> buf_;
};

}  // namespace lexweir::pipeline
