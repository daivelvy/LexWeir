#pragma once

#include <openssl/ssl.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lexweir::net {

enum class StreamIoStatus : std::uint8_t {
  kOk = 0,
  kEof = 1,
  kPeerClosedOrError = 2,
  kTimeout = 3,
};

struct StreamReadResult {
  StreamIoStatus status{StreamIoStatus::kOk};
  std::size_t bytes_transferred{0};
};

struct UpstreamTargetSpec {
  std::string host;
  std::uint16_t port{443};
  bool use_tls{true};
  bool verify_peer_cert{true};
  // Optional pre-configured SSL_CTX* (e.g. trusting an ephemeral local test CA);
  // when nullptr and use_tls == true, UpstreamPool uses its default TLS 1.3 client ctx.
  SSL_CTX* custom_ssl_ctx{nullptr};
};

// Move-only RAII wrapper around a worker-owned POSIX stream FD + optional OpenSSL TLS 1.3 session.
// Shared-Nothing: owned exclusively by one worker thread, requiring zero locks.
class UpstreamConnection {
 public:
  UpstreamConnection() noexcept = default;
  UpstreamConnection(int fd, SSL* ssl) noexcept : fd_(fd), ssl_(ssl) {}

  UpstreamConnection(const UpstreamConnection&) = delete;
  UpstreamConnection& operator=(const UpstreamConnection&) = delete;

  UpstreamConnection(UpstreamConnection&& other) noexcept
      : fd_(other.fd_), ssl_(other.ssl_) {
    other.fd_ = -1;
    other.ssl_ = nullptr;
  }

  UpstreamConnection& operator=(UpstreamConnection&& other) noexcept {
    if (this != &other) {
      close_now();
      fd_ = other.fd_;
      ssl_ = other.ssl_;
      other.fd_ = -1;
      other.ssl_ = nullptr;
    }
    return *this;
  }

  ~UpstreamConnection() { close_now(); }

  [[nodiscard]] bool valid() const noexcept { return fd_ >= 0; }
  [[nodiscard]] int native_fd() const noexcept { return fd_; }
  [[nodiscard]] bool is_tls() const noexcept { return ssl_ != nullptr; }
  [[nodiscard]] bool uses_nosigpipe_tls_bio() const noexcept;

  // Non-blocking liveness probe before reusing an idle Keep-Alive connection.
  [[nodiscard]] bool is_idle_alive() const noexcept;

  [[nodiscard]] StreamIoStatus write_all(std::span<const std::byte> data,
                                         int timeout_ms) noexcept;

  [[nodiscard]] StreamReadResult read_some(std::span<std::byte> buffer,
                                           int timeout_ms) noexcept;

  void close_now() noexcept;

 private:
  int fd_{-1};
  SSL* ssl_{nullptr};
};

// Low-level POSIX fd write helper with poll backpressure & SIGPIPE suppression.
[[nodiscard]] StreamIoStatus write_all_raw_fd(int fd,
                                              std::span<const std::byte> data,
                                              int timeout_ms) noexcept;

// Low-level POSIX fd read_some helper with poll timeout.
[[nodiscard]] StreamReadResult read_some_raw_fd(int fd,
                                                std::span<std::byte> buffer,
                                                int timeout_ms) noexcept;

void configure_stream_fd_nonblocking_nosigpipe(int fd) noexcept;

// Attaches a POSIX stream socket FD to an OpenSSL SSL* via a custom socket BIO
// that uses ::send(..., MSG_NOSIGNAL) where supported (Linux) and sets SO_NOSIGPIPE
// where supported (macOS/BSD), preventing SIGPIPE termination on SSL_connect,
// SSL_write, and SSL_shutdown without requiring global SIG_IGN.
// Uses BIO_NOCLOSE (caller retains ownership of fd, matching SSL_set_fd).
[[nodiscard]] bool attach_nosigpipe_socket_bio(SSL* ssl, int fd) noexcept;

// Worker-thread-local dual-mode (Plaintext HTTP / OpenSSL TLS 1.3) Keep-Alive pool.
// Zero synchronization primitives (Shared-Nothing hot-path architecture).
class UpstreamPool {
 public:
  using DialCallback = std::function<int(const UpstreamTargetSpec&, int timeout_ms)>;

  explicit UpstreamPool(DialCallback custom_dialer = {},
                        std::size_t max_idle_per_pool = 32);

  UpstreamPool(const UpstreamPool&) = delete;
  UpstreamPool& operator=(const UpstreamPool&) = delete;

  ~UpstreamPool();

  struct AcquireResult {
    UpstreamConnection conn{};
    bool reused_from_pool{false};
    std::string error_reason{};
  };

  [[nodiscard]] AcquireResult acquire(const UpstreamTargetSpec& spec,
                                      int timeout_ms = 5000);

  void release(const UpstreamTargetSpec& spec, UpstreamConnection&& conn);

  [[nodiscard]] std::size_t idle_count() const noexcept { return idle_.size(); }
  [[nodiscard]] std::size_t total_dials() const noexcept { return total_dials_; }

 private:
  struct IdleEntry {
    std::string host;
    std::uint16_t port{0};
    bool use_tls{false};
    UpstreamConnection conn;
  };

  [[nodiscard]] static int default_tcp_dial(const UpstreamTargetSpec& spec,
                                            int timeout_ms) noexcept;

  DialCallback dialer_;
  std::size_t max_idle_;
  SSL_CTX* default_tls_ctx_{nullptr};
  std::vector<IdleEntry> idle_{};
  std::size_t total_dials_{0};
};

}  // namespace lexweir::net
