#include "audit/audit_chain.hpp"

#include "core/secure_zero.hpp"

#if defined(LEXWEIR_HAS_OPENSSL)
#include <openssl/evp.h>
#include <openssl/hmac.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>

namespace lexweir::audit {
namespace {

constexpr std::size_t kSha256DigestBytes = 32;
constexpr std::size_t kSha256BlockBytes = 64;

[[nodiscard]] std::string bytes_to_lower_hex(const std::uint8_t* data,
                                             std::size_t len) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (std::size_t i = 0; i < len; ++i) {
    out.push_back(kHex[(data[i] >> 4) & 0x0Fu]);
    out.push_back(kHex[data[i] & 0x0Fu]);
  }
  return out;
}

#if !defined(LEXWEIR_HAS_OPENSSL)
// Pure C++20 FIPS 180-4 SHA-256 (zero I/O, zero heap, secure_zero state scrub).
class PureSha256 {
 public:
  PureSha256() noexcept { reset(); }

  ~PureSha256() noexcept {
    core::secure_zero(h_.data(), h_.size() * sizeof(std::uint32_t));
    core::secure_zero(block_.data(), block_.size());
    block_len_ = 0;
    total_bytes_ = 0;
  }

  void reset() noexcept {
    h_ = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
          0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    block_.fill(0);
    block_len_ = 0;
    total_bytes_ = 0;
  }

  void update(const std::uint8_t* data, std::size_t len) noexcept {
    if (len == 0 || data == nullptr) {
      return;
    }
    total_bytes_ += static_cast<std::uint64_t>(len);
    std::size_t offset = 0;
    if (block_len_ > 0) {
      const std::size_t take = std::min(len, kSha256BlockBytes - block_len_);
      std::memcpy(block_.data() + block_len_, data, take);
      block_len_ += take;
      offset += take;
      if (block_len_ == kSha256BlockBytes) {
        compress(block_.data());
        block_len_ = 0;
      }
    }
    while (offset + kSha256BlockBytes <= len) {
      compress(data + offset);
      offset += kSha256BlockBytes;
    }
    if (offset < len) {
      block_len_ = len - offset;
      std::memcpy(block_.data(), data + offset, block_len_);
    }
  }

  void finalize(std::array<std::uint8_t, kSha256DigestBytes>& out) noexcept {
    const std::uint64_t total_bits = total_bytes_ * 8ULL;
    block_[block_len_++] = 0x80u;
    if (block_len_ > 56) {
      std::memset(block_.data() + block_len_, 0, kSha256BlockBytes - block_len_);
      compress(block_.data());
      block_len_ = 0;
    }
    std::memset(block_.data() + block_len_, 0, 56 - block_len_);
    for (std::size_t i = 0; i < 8; ++i) {
      block_[56 + i] = static_cast<std::uint8_t>((total_bits >> ((7 - i) * 8)) & 0xFFu);
    }
    compress(block_.data());

    for (std::size_t i = 0; i < 8; ++i) {
      out[i * 4 + 0] = static_cast<std::uint8_t>((h_[i] >> 24) & 0xFFu);
      out[i * 4 + 1] = static_cast<std::uint8_t>((h_[i] >> 16) & 0xFFu);
      out[i * 4 + 2] = static_cast<std::uint8_t>((h_[i] >> 8) & 0xFFu);
      out[i * 4 + 3] = static_cast<std::uint8_t>(h_[i] & 0xFFu);
    }
  }

 private:
  static constexpr std::uint32_t rotr(std::uint32_t x, std::uint32_t n) noexcept {
    return (x >> n) | (x << (32u - n));
  }

  void compress(const std::uint8_t* chunk) noexcept {
    static constexpr std::array<std::uint32_t, 64> kRoundConstants = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };

    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i) {
      w[i] = (static_cast<std::uint32_t>(chunk[i * 4 + 0]) << 24) |
             (static_cast<std::uint32_t>(chunk[i * 4 + 1]) << 16) |
             (static_cast<std::uint32_t>(chunk[i * 4 + 2]) << 8) |
             static_cast<std::uint32_t>(chunk[i * 4 + 3]);
    }
    for (std::size_t i = 16; i < 64; ++i) {
      const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    std::uint32_t a = h_[0];
    std::uint32_t b = h_[1];
    std::uint32_t c = h_[2];
    std::uint32_t d = h_[3];
    std::uint32_t e = h_[4];
    std::uint32_t f = h_[5];
    std::uint32_t g = h_[6];
    std::uint32_t h = h_[7];

    for (std::size_t i = 0; i < 64; ++i) {
      const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      const std::uint32_t ch = (e & f) ^ ((~e) & g);
      const std::uint32_t temp1 = h + s1 + ch + kRoundConstants[i] + w[i];
      const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const std::uint32_t temp2 = s0 + maj;

      h = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }

    h_[0] += a;
    h_[1] += b;
    h_[2] += c;
    h_[3] += d;
    h_[4] += e;
    h_[5] += f;
    h_[6] += g;
    h_[7] += h;

    core::secure_zero(w.data(), w.size() * sizeof(std::uint32_t));
  }

  std::array<std::uint32_t, 8> h_{};
  std::array<std::uint8_t, kSha256BlockBytes> block_{};
  std::size_t block_len_{0};
  std::uint64_t total_bytes_{0};
};
#endif

void sha256_raw(const std::uint8_t* data,
                std::size_t len,
                std::array<std::uint8_t, kSha256DigestBytes>& out) noexcept {
#if defined(LEXWEIR_HAS_OPENSSL)
  out.fill(0);
  unsigned int out_len = 0;
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  if (ctx != nullptr) {
    if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1 &&
        (len == 0 || EVP_DigestUpdate(ctx, data, len) == 1)) {
      (void)EVP_DigestFinal_ex(ctx, out.data(), &out_len);
    }
    EVP_MD_CTX_free(ctx);
  }
#else
  PureSha256 ctx;
  ctx.update(data, len);
  ctx.finalize(out);
#endif
}

void hmac_sha256_raw(std::span<const std::uint8_t> key,
                     const std::uint8_t* message,
                     std::size_t message_len,
                     std::array<std::uint8_t, kSha256DigestBytes>& out) noexcept {
#if defined(LEXWEIR_HAS_OPENSSL)
  out.fill(0);
  unsigned int out_len = 0;
  (void)HMAC(EVP_sha256(),
             key.data(),
             static_cast<int>(key.size()),
             message,
             message_len,
             out.data(),
             &out_len);
#else
  std::array<std::uint8_t, kSha256BlockBytes> key_block{};
  if (key.size() > kSha256BlockBytes) {
    std::array<std::uint8_t, kSha256DigestBytes> hashed_key{};
    sha256_raw(key.data(), key.size(), hashed_key);
    std::memcpy(key_block.data(), hashed_key.data(), hashed_key.size());
    core::secure_zero(hashed_key.data(), hashed_key.size());
  } else if (!key.empty()) {
    std::memcpy(key_block.data(), key.data(), key.size());
  }

  std::array<std::uint8_t, kSha256BlockBytes> ipad{};
  std::array<std::uint8_t, kSha256BlockBytes> opad{};
  for (std::size_t i = 0; i < kSha256BlockBytes; ++i) {
    ipad[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x36u);
    opad[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x5cu);
  }

  std::array<std::uint8_t, kSha256DigestBytes> inner_digest{};
  {
    PureSha256 inner;
    inner.update(ipad.data(), ipad.size());
    inner.update(message, message_len);
    inner.finalize(inner_digest);
  }
  {
    PureSha256 outer;
    outer.update(opad.data(), opad.size());
    outer.update(inner_digest.data(), inner_digest.size());
    outer.finalize(out);
  }

  core::secure_zero(key_block.data(), key_block.size());
  core::secure_zero(ipad.data(), ipad.size());
  core::secure_zero(opad.data(), opad.size());
  core::secure_zero(inner_digest.data(), inner_digest.size());
#endif
}

[[nodiscard]] bool is_valid_metadata_token(std::string_view sv,
                                           std::size_t max_len,
                                           bool allow_empty) noexcept {
  if (sv.empty()) {
    return allow_empty;
  }
  if (sv.size() > max_len) {
    return false;
  }
  for (unsigned char c : sv) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    if (!ok) {
      return false;
    }
  }
  return true;
}

void append_json_escaped_string(std::string& out, std::string_view sv) {
  static constexpr char kHex[] = "0123456789abcdef";
  out.push_back('"');
  for (unsigned char ch : sv) {
    switch (ch) {
      case '"':
        out.append("\\\"");
        break;
      case '\\':
        out.append("\\\\");
        break;
      case '\b':
        out.append("\\b");
        break;
      case '\f':
        out.append("\\f");
        break;
      case '\n':
        out.append("\\n");
        break;
      case '\r':
        out.append("\\r");
        break;
      case '\t':
        out.append("\\t");
        break;
      default:
        if (ch < 0x20) {
          out.append("\\u00");
          out.push_back(kHex[(ch >> 4) & 0x0Fu]);
          out.push_back(kHex[ch & 0x0Fu]);
        } else {
          out.push_back(static_cast<char>(ch));
        }
        break;
    }
  }
  out.push_back('"');
}

void append_uint64_decimal(std::string& out, std::uint64_t val) {
  char buf[32]{};
  auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), val);
  if (ec == std::errc{}) {
    out.append(buf, static_cast<std::size_t>(ptr - buf));
  }
}

void append_canonical_fields(std::string& out,
                             const AuditChainEntry& entry,
                             bool include_chain_hmacs) {
  out.push_back('{');
  out.append("\"agent\":");
  append_json_escaped_string(out, entry.agent);

  out.append(",\"chain_seq\":");
  append_uint64_decimal(out, entry.chain_seq);

  out.append(",\"decision\":");
  append_json_escaped_string(out, entry.decision);

  if (include_chain_hmacs) {
    out.append(",\"entry_hmac_hex\":");
    append_json_escaped_string(out, entry.entry_hmac_hex);
  }

  out.append(",\"gateway_overhead_us\":");
  append_uint64_decimal(out, entry.gateway_overhead_us);

  out.append(",\"http_status\":");
  append_uint64_decimal(out, entry.http_status);

  out.append(",\"policy_rev\":");
  append_uint64_decimal(out, entry.policy_rev);

  if (include_chain_hmacs) {
    out.append(",\"prev_hmac_hex\":");
    append_json_escaped_string(out, entry.prev_hmac_hex);
  }

  out.append(",\"reason_code\":");
  append_json_escaped_string(out, entry.reason_code);

  out.append(",\"request_sha256_hex\":");
  append_json_escaped_string(out, entry.request_sha256_hex);

  out.append(",\"routed_tier\":");
  append_uint64_decimal(out, audit_trust_tier_rank(entry.routed_tier));

  out.append(",\"routed_tier_label\":");
  append_json_escaped_string(out, audit_trust_tier_label(entry.routed_tier));

  out.append(",\"schema_version\":");
  append_uint64_decimal(out, entry.schema_version);

  out.append(",\"secrets_vaulted_count\":");
  append_uint64_decimal(out, entry.secrets_vaulted_count);

  out.append(",\"timestamp_unix_ms\":");
  append_uint64_decimal(out, entry.timestamp_unix_ms);

  out.append(",\"tokens_saved_estimate\":");
  append_uint64_decimal(out, entry.tokens_saved_estimate);

  out.append(",\"upstream_id\":");
  append_json_escaped_string(out, entry.upstream_id);
  out.push_back('}');
}

// Strict zero-dependency JSON parser for AuditChainEntry lines.
class StrictJsonLineParser {
 public:
  explicit StrictJsonLineParser(std::string_view input) noexcept : s_(input) {}

  void skip_ws() noexcept {
    while (pos_ < s_.size()) {
      const char c = s_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  [[nodiscard]] bool at_end() const noexcept { return pos_ == s_.size(); }

  [[nodiscard]] bool consume(char expected) noexcept {
    if (pos_ < s_.size() && s_[pos_] == expected) {
      ++pos_;
      return true;
    }
    return false;
  }

  [[nodiscard]] char peek() const noexcept {
    return (pos_ < s_.size()) ? s_[pos_] : '\0';
  }

  [[nodiscard]] bool parse_string(std::string& out, std::string& err) {
    out.clear();
    if (!consume('"')) {
      err = "expected JSON string opening quote";
      return false;
    }
    while (pos_ < s_.size()) {
      const unsigned char ch = static_cast<unsigned char>(s_[pos_++]);
      if (ch == '"') {
        return true;
      }
      if (ch < 0x20) {
        err = "unescaped control character in JSON string";
        return false;
      }
      if (ch != '\\') {
        out.push_back(static_cast<char>(ch));
        continue;
      }
      if (pos_ >= s_.size()) {
        err = "truncated escape sequence in JSON string";
        return false;
      }
      const char esc = s_[pos_++];
      switch (esc) {
        case '"':
          out.push_back('"');
          break;
        case '\\':
          out.push_back('\\');
          break;
        case '/':
          out.push_back('/');
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          if (pos_ + 4 > s_.size()) {
            err = "truncated \\uXXXX escape in JSON string";
            return false;
          }
          std::uint32_t cp = 0;
          for (std::size_t i = 0; i < 4; ++i) {
            const char h = s_[pos_++];
            std::uint32_t nib = 0;
            if (h >= '0' && h <= '9') {
              nib = static_cast<std::uint32_t>(h - '0');
            } else if (h >= 'a' && h <= 'f') {
              nib = static_cast<std::uint32_t>(10 + (h - 'a'));
            } else if (h >= 'A' && h <= 'F') {
              nib = static_cast<std::uint32_t>(10 + (h - 'A'));
            } else {
              err = "invalid hex digit in \\uXXXX escape";
              return false;
            }
            cp = (cp << 4) | nib;
          }
          if (cp >= 0xD800u && cp <= 0xDFFFu) {
            err = "unsupported surrogate code point in audit metadata string";
            return false;
          }
          if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
          } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
          } else {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
          }
          break;
        }
        default:
          err = "invalid escape character in JSON string";
          return false;
      }
    }
    err = "unterminated JSON string";
    return false;
  }

  [[nodiscard]] bool parse_uint64(std::uint64_t& val_out, std::string& err) {
    if (pos_ >= s_.size()) {
      err = "unexpected end of input while parsing integer";
      return false;
    }
    const std::size_t start = pos_;
    if (s_[pos_] == '0') {
      ++pos_;
      if (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
        err = "leading zeros are forbidden in JSON numbers";
        return false;
      }
    } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
      while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
        ++pos_;
      }
    } else {
      err = "expected unsigned JSON integer";
      return false;
    }

    if (pos_ < s_.size() &&
        (s_[pos_] == '.' || s_[pos_] == 'e' || s_[pos_] == 'E')) {
      err = "fractional or exponent numbers are forbidden for integer fields";
      return false;
    }

    std::uint64_t parsed = 0;
    const auto [ptr, ec] = std::from_chars(s_.data() + start, s_.data() + pos_, parsed);
    if (ec != std::errc{} || ptr != s_.data() + pos_) {
      err = "unsigned integer overflow in JSON number";
      return false;
    }
    val_out = parsed;
    return true;
  }

 private:
  std::string_view s_;
  std::size_t pos_{0};
};

}  // namespace

std::string sha256_hex(std::string_view data) {
  std::array<std::uint8_t, kSha256DigestBytes> digest{};
  sha256_raw(reinterpret_cast<const std::uint8_t*>(data.data()), data.size(), digest);
  std::string hex = bytes_to_lower_hex(digest.data(), digest.size());
  core::secure_zero(digest.data(), digest.size());
  return hex;
}

std::string hmac_sha256_hex(std::span<const std::uint8_t> key,
                            std::string_view message) {
  std::array<std::uint8_t, kSha256DigestBytes> mac{};
  hmac_sha256_raw(key,
                  reinterpret_cast<const std::uint8_t*>(message.data()),
                  message.size(),
                  mac);
  std::string hex = bytes_to_lower_hex(mac.data(), mac.size());
  core::secure_zero(mac.data(), mac.size());
  return hex;
}

bool constant_time_equal(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  unsigned char diff = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  }
  return diff == 0;
}

bool is_lowercase_hex_64(std::string_view sv) noexcept {
  if (sv.size() != 64) {
    return false;
  }
  for (char c : sv) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!ok) {
      return false;
    }
  }
  return true;
}

std::string format_audit_chain_seq_key(std::uint64_t chain_seq) {
  std::string out(kAuditMetaChainKeyPrefix);
  char digits[21]{};
  for (int i = 19; i >= 0; --i) {
    digits[i] = static_cast<char>('0' + (chain_seq % 10ULL));
    chain_seq /= 10ULL;
  }
  out.append(digits, 20);
  return out;
}

bool parse_audit_chain_seq_key(std::string_view key,
                               std::uint64_t& seq_out) noexcept {
  if (key.size() != kAuditMetaChainKeyPrefix.size() + 20 ||
      key.substr(0, kAuditMetaChainKeyPrefix.size()) != kAuditMetaChainKeyPrefix) {
    return false;
  }
  const std::string_view num = key.substr(kAuditMetaChainKeyPrefix.size());
  for (char c : num) {
    if (c < '0' || c > '9') {
      return false;
    }
  }
  std::uint64_t val = 0;
  const auto [ptr, ec] = std::from_chars(num.data(), num.data() + num.size(), val);
  if (ec != std::errc{} || ptr != num.data() + num.size()) {
    return false;
  }
  seq_out = val;
  return true;
}

bool validate_audit_chain_entry_metadata(const AuditChainEntry& entry,
                                         std::string& error_out) {
  if (entry.schema_version != kAuditChainSchemaVersion) {
    error_out = "unsupported audit schema_version (expected 1)";
    return false;
  }
  if (entry.chain_seq == 0) {
    error_out = "audit chain_seq must be >= 1";
    return false;
  }
  if (!is_valid_audit_trust_tier(audit_trust_tier_rank(entry.routed_tier))) {
    error_out = "routed_tier out of canonical 0..3 Trust-Tier range";
    return false;
  }
  if (!is_valid_metadata_token(entry.agent, 31, false)) {
    error_out = "invalid agent metadata identifier";
    return false;
  }
  if (!is_valid_metadata_token(entry.decision, 31, false)) {
    error_out = "invalid decision metadata identifier";
    return false;
  }
  if (!is_valid_metadata_token(entry.reason_code, 95, true)) {
    error_out = "invalid reason_code metadata identifier";
    return false;
  }
  if (!is_valid_metadata_token(entry.upstream_id, 127, true)) {
    error_out = "invalid upstream_id metadata identifier";
    return false;
  }
  if (!is_lowercase_hex_64(entry.request_sha256_hex)) {
    error_out = "request_sha256_hex must be 64 lowercase hex characters";
    return false;
  }
  return true;
}

AuditChainEntry make_audit_chain_entry(const AuditDecisionRecord& record,
                                       std::uint64_t chain_seq,
                                       std::string_view prev_hmac_hex) {
  AuditChainEntry entry;
  entry.schema_version = kAuditChainSchemaVersion;
  entry.chain_seq = chain_seq;
  entry.timestamp_unix_ms = record.timestamp_unix_ms;
  const std::string_view agent_sv = view_audit_fixed_string(record.agent);
  entry.agent = agent_sv.empty() ? "unknown" : std::string(agent_sv);
  const std::string_view decision_sv = view_audit_fixed_string(record.decision);
  entry.decision = decision_sv.empty() ? "allow" : std::string(decision_sv);
  entry.reason_code = std::string(view_audit_fixed_string(record.reason_code));
  entry.routed_tier = static_cast<AuditTrustTier>(record.routed_tier);
  entry.upstream_id = std::string(view_audit_fixed_string(record.upstream_id));
  entry.policy_rev = record.policy_rev;
  entry.gateway_overhead_us = record.gateway_overhead_us;
  entry.secrets_vaulted_count = record.secrets_vaulted_count;
  entry.tokens_saved_estimate = record.tokens_saved_estimate;
  entry.http_status = record.http_status;
  const std::string_view req_sha_sv = view_audit_fixed_string(record.request_sha256_hex);
  entry.request_sha256_hex =
      req_sha_sv.empty() ? std::string(kZeroSha256Hex) : std::string(req_sha_sv);
  entry.prev_hmac_hex = std::string(prev_hmac_hex);
  return entry;
}

std::string canonical_audit_record_json(const AuditChainEntry& entry) {
  std::string out;
  out.reserve(384);
  append_canonical_fields(out, entry, false);
  return out;
}

std::string compute_audit_entry_hmac_hex(std::span<const std::uint8_t> audit_key,
                                         const AuditChainEntry& entry) {
  const std::string canonical = canonical_audit_record_json(entry);
  std::string hmac_input;
  hmac_input.reserve(entry.prev_hmac_hex.size() + canonical.size());
  hmac_input.append(entry.prev_hmac_hex);
  hmac_input.append(canonical);
  return hmac_sha256_hex(audit_key, hmac_input);
}

bool sign_audit_chain_entry(std::span<const std::uint8_t> audit_key,
                            std::string_view prev_hmac_hex,
                            AuditChainEntry& entry,
                            std::string& error_out) {
  if (audit_key.size() != kAuditKeyBytes) {
    error_out = "audit HMAC key must be exactly 32 bytes";
    return false;
  }
  if (!is_lowercase_hex_64(prev_hmac_hex)) {
    error_out = "prev_hmac_hex must be 64 lowercase hex characters";
    return false;
  }
  if (!validate_audit_chain_entry_metadata(entry, error_out)) {
    return false;
  }
  entry.prev_hmac_hex.assign(prev_hmac_hex);
  entry.entry_hmac_hex = compute_audit_entry_hmac_hex(audit_key, entry);
  return true;
}

std::string serialize_audit_chain_entry_jsonl(const AuditChainEntry& entry) {
  std::string out;
  out.reserve(512);
  append_canonical_fields(out, entry, true);
  return out;
}

bool parse_audit_chain_entry_jsonl(std::string_view line,
                                   AuditChainEntry& entry_out,
                                   AuditVerifyFailure& failure_code_out,
                                   std::string& error_out) {
  entry_out = AuditChainEntry{};
  failure_code_out = AuditVerifyFailure::kOk;
  error_out.clear();

  if (line.empty()) {
    failure_code_out = AuditVerifyFailure::kMalformedJson;
    error_out = "empty JSONL line";
    return false;
  }

  StrictJsonLineParser p(line);
  p.skip_ws();
  if (!p.consume('{')) {
    failure_code_out = AuditVerifyFailure::kMalformedJson;
    error_out = "audit JSONL line must begin with '{'";
    return false;
  }

  constexpr std::uint32_t kBitAgent = 1u << 0;
  constexpr std::uint32_t kBitChainSeq = 1u << 1;
  constexpr std::uint32_t kBitDecision = 1u << 2;
  constexpr std::uint32_t kBitEntryHmac = 1u << 3;
  constexpr std::uint32_t kBitOverhead = 1u << 4;
  constexpr std::uint32_t kBitHttpStatus = 1u << 5;
  constexpr std::uint32_t kBitPolicyRev = 1u << 6;
  constexpr std::uint32_t kBitPrevHmac = 1u << 7;
  constexpr std::uint32_t kBitReasonCode = 1u << 8;
  constexpr std::uint32_t kBitReqSha = 1u << 9;
  constexpr std::uint32_t kBitRoutedTier = 1u << 10;
  constexpr std::uint32_t kBitRoutedTierLabel = 1u << 11;
  constexpr std::uint32_t kBitSchemaVersion = 1u << 12;
  constexpr std::uint32_t kBitSecretsCount = 1u << 13;
  constexpr std::uint32_t kBitTimestamp = 1u << 14;
  constexpr std::uint32_t kBitTokensSaved = 1u << 15;
  constexpr std::uint32_t kBitUpstreamId = 1u << 16;
  constexpr std::uint32_t kAllRequiredBits = (1u << 17) - 1u;

  std::uint32_t seen_mask = 0;
  std::uint64_t raw_routed_tier = 0;
  std::string routed_tier_label_str;

  p.skip_ws();
  if (p.peek() == '}') {
    failure_code_out = AuditVerifyFailure::kInvalidField;
    error_out = "empty JSON object missing required audit fields";
    return false;
  }

  for (;;) {
    p.skip_ws();
    std::string key;
    if (!p.parse_string(key, error_out)) {
      failure_code_out = AuditVerifyFailure::kMalformedJson;
      return false;
    }
    p.skip_ws();
    if (!p.consume(':')) {
      failure_code_out = AuditVerifyFailure::kMalformedJson;
      error_out = "expected ':' after JSON object key '" + key + "'";
      return false;
    }
    p.skip_ws();

    const auto mark_bit = [&](std::uint32_t bit) -> bool {
      if ((seen_mask & bit) != 0u) {
        failure_code_out = AuditVerifyFailure::kInvalidField;
        error_out = "duplicate JSON field '" + key + "'";
        return false;
      }
      seen_mask |= bit;
      return true;
    };

    if (key == "agent") {
      if (!mark_bit(kBitAgent)) return false;
      if (!p.parse_string(entry_out.agent, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else if (key == "chain_seq") {
      if (!mark_bit(kBitChainSeq)) return false;
      if (!p.parse_uint64(entry_out.chain_seq, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else if (key == "decision") {
      if (!mark_bit(kBitDecision)) return false;
      if (!p.parse_string(entry_out.decision, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else if (key == "entry_hmac_hex") {
      if (!mark_bit(kBitEntryHmac)) return false;
      if (!p.parse_string(entry_out.entry_hmac_hex, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else if (key == "gateway_overhead_us") {
      if (!mark_bit(kBitOverhead)) return false;
      if (!p.parse_uint64(entry_out.gateway_overhead_us, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else if (key == "http_status") {
      if (!mark_bit(kBitHttpStatus)) return false;
      std::uint64_t tmp = 0;
      if (!p.parse_uint64(tmp, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
      if (tmp > std::numeric_limits<std::uint16_t>::max()) {
        failure_code_out = AuditVerifyFailure::kInvalidField;
        error_out = "http_status exceeds uint16_t range";
        return false;
      }
      entry_out.http_status = static_cast<std::uint16_t>(tmp);
    } else if (key == "policy_rev") {
      if (!mark_bit(kBitPolicyRev)) return false;
      if (!p.parse_uint64(entry_out.policy_rev, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else if (key == "prev_hmac_hex") {
      if (!mark_bit(kBitPrevHmac)) return false;
      if (!p.parse_string(entry_out.prev_hmac_hex, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else if (key == "reason_code") {
      if (!mark_bit(kBitReasonCode)) return false;
      if (!p.parse_string(entry_out.reason_code, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else if (key == "request_sha256_hex") {
      if (!mark_bit(kBitReqSha)) return false;
      if (!p.parse_string(entry_out.request_sha256_hex, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else if (key == "routed_tier") {
      if (!mark_bit(kBitRoutedTier)) return false;
      if (!p.parse_uint64(raw_routed_tier, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else if (key == "routed_tier_label") {
      if (!mark_bit(kBitRoutedTierLabel)) return false;
      if (!p.parse_string(routed_tier_label_str, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else if (key == "schema_version") {
      if (!mark_bit(kBitSchemaVersion)) return false;
      std::uint64_t tmp = 0;
      if (!p.parse_uint64(tmp, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
      if (tmp > std::numeric_limits<std::uint32_t>::max()) {
        failure_code_out = AuditVerifyFailure::kInvalidField;
        error_out = "schema_version exceeds uint32_t range";
        return false;
      }
      entry_out.schema_version = static_cast<std::uint32_t>(tmp);
    } else if (key == "secrets_vaulted_count") {
      if (!mark_bit(kBitSecretsCount)) return false;
      std::uint64_t tmp = 0;
      if (!p.parse_uint64(tmp, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
      if (tmp > std::numeric_limits<std::uint32_t>::max()) {
        failure_code_out = AuditVerifyFailure::kInvalidField;
        error_out = "secrets_vaulted_count exceeds uint32_t range";
        return false;
      }
      entry_out.secrets_vaulted_count = static_cast<std::uint32_t>(tmp);
    } else if (key == "timestamp_unix_ms") {
      if (!mark_bit(kBitTimestamp)) return false;
      if (!p.parse_uint64(entry_out.timestamp_unix_ms, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else if (key == "tokens_saved_estimate") {
      if (!mark_bit(kBitTokensSaved)) return false;
      std::uint64_t tmp = 0;
      if (!p.parse_uint64(tmp, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
      if (tmp > std::numeric_limits<std::uint32_t>::max()) {
        failure_code_out = AuditVerifyFailure::kInvalidField;
        error_out = "tokens_saved_estimate exceeds uint32_t range";
        return false;
      }
      entry_out.tokens_saved_estimate = static_cast<std::uint32_t>(tmp);
    } else if (key == "upstream_id") {
      if (!mark_bit(kBitUpstreamId)) return false;
      if (!p.parse_string(entry_out.upstream_id, error_out)) {
        failure_code_out = AuditVerifyFailure::kMalformedJson;
        return false;
      }
    } else {
      failure_code_out = AuditVerifyFailure::kInvalidField;
      error_out = "unknown audit JSON field '" + key + "'";
      return false;
    }

    p.skip_ws();
    if (p.consume(',')) {
      continue;
    }
    if (p.consume('}')) {
      break;
    }
    failure_code_out = AuditVerifyFailure::kMalformedJson;
    error_out = "expected ',' or '}' in audit JSON object";
    return false;
  }

  p.skip_ws();
  if (!p.at_end()) {
    failure_code_out = AuditVerifyFailure::kMalformedJson;
    error_out = "unexpected trailing data after audit JSON object";
    return false;
  }

  if (seen_mask != kAllRequiredBits) {
    failure_code_out = AuditVerifyFailure::kInvalidField;
    error_out = "missing one or more required audit JSON fields";
    return false;
  }

  if (raw_routed_tier > 3u) {
    failure_code_out = AuditVerifyFailure::kInvalidField;
    error_out = "routed_tier out of canonical 0..3 range";
    return false;
  }
  entry_out.routed_tier = static_cast<AuditTrustTier>(raw_routed_tier);
  if (routed_tier_label_str != audit_trust_tier_label(entry_out.routed_tier)) {
    failure_code_out = AuditVerifyFailure::kInvalidField;
    error_out = "routed_tier_label '" + routed_tier_label_str +
                "' mismatches routed_tier " + std::to_string(raw_routed_tier);
    return false;
  }
  if (!is_lowercase_hex_64(entry_out.prev_hmac_hex)) {
    failure_code_out = AuditVerifyFailure::kInvalidField;
    error_out = "prev_hmac_hex must be 64 lowercase hex characters";
    return false;
  }
  if (!is_lowercase_hex_64(entry_out.entry_hmac_hex)) {
    failure_code_out = AuditVerifyFailure::kInvalidField;
    error_out = "entry_hmac_hex must be 64 lowercase hex characters";
    return false;
  }
  if (!validate_audit_chain_entry_metadata(entry_out, error_out)) {
    failure_code_out = AuditVerifyFailure::kInvalidField;
    return false;
  }
  return true;
}

AuditChainStreamVerifier::AuditChainStreamVerifier(
    std::span<const std::uint8_t> audit_key,
    const AuditChainVerifyOptions& options)
    : expected_seq_(options.expected_start_seq),
      expected_prev_hmac_(options.expected_initial_prev_hmac_hex) {
  if (audit_key.size() != kAuditKeyBytes) {
    failed_ = true;
    result_.chain_intact = false;
    result_.failure_code = AuditVerifyFailure::kInvalidKey;
    result_.failure_reason = "audit HMAC key must be exactly 32 bytes";
    return;
  }
  if (!is_lowercase_hex_64(expected_prev_hmac_)) {
    failed_ = true;
    result_.chain_intact = false;
    result_.failure_code = AuditVerifyFailure::kInvalidField;
    result_.failure_reason = "expected_initial_prev_hmac_hex must be 64 lowercase hex chars";
    return;
  }
  if (expected_seq_ == 0) {
    failed_ = true;
    result_.chain_intact = false;
    result_.failure_code = AuditVerifyFailure::kInvalidField;
    result_.failure_reason = "expected_start_seq must be >= 1";
    return;
  }
  std::memcpy(key_.data(), audit_key.data(), kAuditKeyBytes);
  key_valid_ = true;
  result_.chain_intact = true;
}

AuditChainStreamVerifier::~AuditChainStreamVerifier() {
  core::secure_zero(key_.data(), key_.size());
  key_valid_ = false;
}

bool AuditChainStreamVerifier::verify_line(std::string_view line) {
  if (failed_) {
    return false;
  }
  ++current_line_number_;

  AuditChainEntry entry;
  AuditVerifyFailure parse_code = AuditVerifyFailure::kOk;
  std::string parse_err;
  if (!parse_audit_chain_entry_jsonl(line, entry, parse_code, parse_err)) {
    failed_ = true;
    result_.chain_intact = false;
    result_.broken_line_number = current_line_number_;
    result_.broken_chain_seq = entry.chain_seq;
    result_.failure_code = parse_code;
    result_.failure_reason = parse_err;
    result_.expected_prev_hmac_hex = expected_prev_hmac_;
    result_.actual_prev_hmac_hex = entry.prev_hmac_hex;
    return false;
  }

  // Enforce strict canonical JSONL formatting so single-byte whitespace/key-order
  // mutations on any line are caught at the exact mutated line.
  const std::string canonical_line = serialize_audit_chain_entry_jsonl(entry);
  if (canonical_line != line) {
    failed_ = true;
    result_.chain_intact = false;
    result_.broken_line_number = current_line_number_;
    result_.broken_chain_seq = entry.chain_seq;
    result_.failure_code = AuditVerifyFailure::kNonCanonicalFormat;
    result_.failure_reason =
        "audit JSONL line deviates from canonical compact serialization";
    result_.expected_prev_hmac_hex = expected_prev_hmac_;
    result_.actual_prev_hmac_hex = entry.prev_hmac_hex;
    return false;
  }

  // Check hash-chain prev_hmac linkage BEFORE sequence gap so deleted/reordered lines
  // always surface exact expected_prev_hmac / actual_prev_hmac linkage evidence.
  if (!constant_time_equal(entry.prev_hmac_hex, expected_prev_hmac_)) {
    failed_ = true;
    result_.chain_intact = false;
    result_.broken_line_number = current_line_number_;
    result_.broken_chain_seq = entry.chain_seq;
    result_.failure_code = AuditVerifyFailure::kPrevHmacMismatch;
    result_.failure_reason =
        "prev_hmac_hex chain link mismatch at line " +
        std::to_string(current_line_number_) + " (chain_seq=" +
        std::to_string(entry.chain_seq) + "): expected " + expected_prev_hmac_ +
        ", got " + entry.prev_hmac_hex;
    result_.expected_prev_hmac_hex = expected_prev_hmac_;
    result_.actual_prev_hmac_hex = entry.prev_hmac_hex;
    return false;
  }

  if (entry.chain_seq != expected_seq_) {
    failed_ = true;
    result_.chain_intact = false;
    result_.broken_line_number = current_line_number_;
    result_.broken_chain_seq = entry.chain_seq;
    result_.failure_code = AuditVerifyFailure::kSequenceMismatch;
    result_.failure_reason =
        "chain_seq mismatch at line " + std::to_string(current_line_number_) +
        ": expected " + std::to_string(expected_seq_) + ", got " +
        std::to_string(entry.chain_seq);
    result_.expected_prev_hmac_hex = expected_prev_hmac_;
    result_.actual_prev_hmac_hex = entry.prev_hmac_hex;
    return false;
  }

  const std::string computed_hmac = compute_audit_entry_hmac_hex(key_, entry);
  if (!constant_time_equal(entry.entry_hmac_hex, computed_hmac)) {
    failed_ = true;
    result_.chain_intact = false;
    result_.broken_line_number = current_line_number_;
    result_.broken_chain_seq = entry.chain_seq;
    result_.failure_code = AuditVerifyFailure::kHmacMismatch;
    result_.failure_reason =
        "entry_hmac_hex verification failed at line " +
        std::to_string(current_line_number_) + " (chain_seq=" +
        std::to_string(entry.chain_seq) + ")";
    result_.expected_prev_hmac_hex = expected_prev_hmac_;
    result_.actual_prev_hmac_hex = entry.prev_hmac_hex;
    result_.expected_entry_hmac_hex = computed_hmac;
    result_.actual_entry_hmac_hex = entry.entry_hmac_hex;
    return false;
  }

  if (result_.verified_records == 0) {
    result_.first_chain_seq = entry.chain_seq;
    result_.first_entry_hmac_hex = entry.entry_hmac_hex;
  }
  ++result_.verified_records;
  result_.last_chain_seq = entry.chain_seq;
  result_.last_entry_hmac_hex = entry.entry_hmac_hex;

  expected_prev_hmac_ = entry.entry_hmac_hex;
  ++expected_seq_;
  return true;
}

AuditChainVerifyResult AuditChainStreamVerifier::finish() const {
  return result_;
}

AuditChainVerifyResult verify_audit_chain(std::string_view jsonl_content,
                                          std::span<const std::uint8_t> audit_key,
                                          const AuditChainVerifyOptions& options) {
  AuditChainStreamVerifier verifier(audit_key, options);
  if (verifier.has_failed() || jsonl_content.empty()) {
    return verifier.finish();
  }

  std::size_t start = 0;
  while (start < jsonl_content.size()) {
    const std::size_t nl = jsonl_content.find('\n', start);
    if (nl == std::string_view::npos) {
      const std::string_view line = jsonl_content.substr(start);
      (void)verifier.verify_line(line);
      break;
    }
    const std::string_view line = jsonl_content.substr(start, nl - start);
    if (!verifier.verify_line(line)) {
      break;
    }
    start = nl + 1;
  }
  return verifier.finish();
}

AuditChainVerifyResult verify_audit_chain_entries(
    std::span<const std::string> jsonl_lines,
    std::span<const std::uint8_t> audit_key,
    const AuditChainVerifyOptions& options) {
  AuditChainStreamVerifier verifier(audit_key, options);
  if (verifier.has_failed()) {
    return verifier.finish();
  }
  for (const auto& line : jsonl_lines) {
    if (!verifier.verify_line(line)) {
      break;
    }
  }
  return verifier.finish();
}

}  // namespace lexweir::audit
