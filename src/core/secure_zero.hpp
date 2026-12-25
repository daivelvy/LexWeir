#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#if defined(LEXWEIR_HAS_OPENSSL)
#include <openssl/crypto.h>
#endif

namespace lexweir::core {

// Explicitly wipes sensitive plaintext credentials in memory before releasing
// session arenas, preventing compiler Dead-Store Elimination (DSE) under -O2/-O3.
inline void secure_zero(void* ptr, std::size_t len) noexcept {
  if (ptr == nullptr || len == 0) {
    return;
  }
#if defined(LEXWEIR_HAS_OPENSSL)
  OPENSSL_cleanse(ptr, len);
#else
  volatile auto* p = static_cast<volatile std::uint8_t*>(ptr);
  for (std::size_t i = 0; i < len; ++i) {
    p[i] = 0;
  }
#if defined(__GNUC__) || defined(__clang__)
  asm volatile("" : : "r"(ptr) : "memory");
#endif
#endif
}

inline void secure_zero(std::span<std::byte> buf) noexcept {
  secure_zero(buf.data(), buf.size());
}

}  // namespace lexweir::core
