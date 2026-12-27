#include "net/upstream_pool.hpp"

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace lexweir::net {
namespace {

[[nodiscard]] bool wait_fd_ready(int fd, short events, int timeout_ms) noexcept {
  struct pollfd pfd {};
  pfd.fd = fd;
  pfd.events = events;
  for (;;) {
    const int rc = ::poll(&pfd, 1, timeout_ms);
    if (rc > 0) {
      return (pfd.revents & (events | POLLHUP | POLLERR | POLLNVAL)) != 0;
    }
    if (rc == 0) {
      return false;  // timeout
    }
    if (errno == EINTR) {
      continue;
    }
    return false;
  }
}

[[nodiscard]] int send_flags_nosigpipe() noexcept {
#if defined(MSG_NOSIGNAL)
  return MSG_NOSIGNAL;
#else
  return 0;
#endif
}

constexpr const char* kNoSigpipeBioName = "lexweir_nosigpipe_socket";

[[nodiscard]] int get_bio_fd(BIO* b) noexcept {
  if (b == nullptr || BIO_get_init(b) == 0) {
    return -1;
  }
  return static_cast<int>(reinterpret_cast<std::intptr_t>(BIO_get_data(b)));
}

int nosigpipe_bio_create(BIO* b) {
  if (b == nullptr) {
    return 0;
  }
  BIO_set_init(b, 0);
  BIO_set_shutdown(b, BIO_NOCLOSE);
  BIO_set_data(b, reinterpret_cast<void*>(static_cast<std::intptr_t>(-1)));
  BIO_clear_flags(b, BIO_FLAGS_RWS | BIO_FLAGS_SHOULD_RETRY | BIO_FLAGS_IN_EOF);
  return 1;
}

int nosigpipe_bio_destroy(BIO* b) {
  if (b == nullptr) {
    return 0;
  }
  if (BIO_get_shutdown(b) != 0) {
    if (BIO_get_init(b) != 0) {
      const int fd = get_bio_fd(b);
      if (fd >= 0) {
        (void)::close(fd);
      }
    }
    BIO_set_init(b, 0);
    BIO_set_data(b, reinterpret_cast<void*>(static_cast<std::intptr_t>(-1)));
  }
  return 1;
}

int nosigpipe_bio_read(BIO* b, char* out, int outl) {
  if (b == nullptr || out == nullptr || outl <= 0) {
    return 0;
  }
  const int fd = get_bio_fd(b);
  if (fd < 0) {
    return -1;
  }
  errno = 0;
  const ssize_t ret = ::recv(fd, out, static_cast<std::size_t>(outl), 0);
  BIO_clear_retry_flags(b);
  if (ret <= 0) {
    if (ret == 0) {
      BIO_set_flags(b, BIO_FLAGS_IN_EOF);
      return 0;
    }
    const int saved_errno = errno;
    if (BIO_sock_non_fatal_error(saved_errno) != 0 || saved_errno == EINTR ||
        saved_errno == EAGAIN || saved_errno == EWOULDBLOCK) {
      BIO_set_retry_read(b);
    }
    errno = saved_errno;
    return -1;
  }
  return static_cast<int>(ret);
}

int nosigpipe_bio_write(BIO* b, const char* in, int inl) {
  if (b == nullptr || in == nullptr || inl <= 0) {
    return 0;
  }
  const int fd = get_bio_fd(b);
  if (fd < 0) {
    return -1;
  }
  errno = 0;
  const ssize_t ret =
      ::send(fd, in, static_cast<std::size_t>(inl), send_flags_nosigpipe());
  BIO_clear_retry_flags(b);
  if (ret <= 0) {
    const int saved_errno = errno;
    if (ret < 0 &&
        (BIO_sock_non_fatal_error(saved_errno) != 0 || saved_errno == EINTR ||
         saved_errno == EAGAIN || saved_errno == EWOULDBLOCK)) {
      BIO_set_retry_write(b);
    }
    errno = saved_errno;
    return static_cast<int>(ret);
  }
  return static_cast<int>(ret);
}

int nosigpipe_bio_puts(BIO* b, const char* str) {
  if (str == nullptr) {
    return 0;
  }
  return nosigpipe_bio_write(b, str, static_cast<int>(std::strlen(str)));
}

long nosigpipe_bio_ctrl(BIO* b, int cmd, long num, void* ptr) {
  if (b == nullptr) {
    return 0;
  }
  switch (cmd) {
    case BIO_C_SET_FD: {
      if (BIO_get_shutdown(b) != 0 && BIO_get_init(b) != 0) {
        const int prev_fd = get_bio_fd(b);
        if (prev_fd >= 0) {
          (void)::close(prev_fd);
        }
      }
      const int new_fd = (ptr != nullptr) ? *static_cast<int*>(ptr) : -1;
      BIO_set_data(b, reinterpret_cast<void*>(static_cast<std::intptr_t>(new_fd)));
      BIO_set_shutdown(b, static_cast<int>(num));
      BIO_set_init(b, new_fd >= 0 ? 1 : 0);
      BIO_clear_flags(b, BIO_FLAGS_IN_EOF);
      return 1;
    }
    case BIO_C_GET_FD: {
      if (BIO_get_init(b) == 0) {
        return -1;
      }
      const int fd = get_bio_fd(b);
      if (ptr != nullptr) {
        *static_cast<int*>(ptr) = fd;
      }
      return static_cast<long>(fd);
    }
    case BIO_CTRL_GET_CLOSE:
      return static_cast<long>(BIO_get_shutdown(b));
    case BIO_CTRL_SET_CLOSE:
      BIO_set_shutdown(b, static_cast<int>(num));
      return 1;
    case BIO_CTRL_DUP:
    case BIO_CTRL_FLUSH:
      return 1;
    case BIO_CTRL_EOF:
      return (BIO_test_flags(b, BIO_FLAGS_IN_EOF) != 0) ? 1 : 0;
    case BIO_CTRL_PENDING:
    case BIO_CTRL_WPENDING:
      return 0;
    default:
      return 0;
  }
}

// Immortal lock-free process-wide BIO_METHOD singleton (zero mutexes / zero
// __cxa_guard_acquire locks). Never freed at static-destruction time so live
// SSL* objects on other threads can never observe a destroyed BIO_METHOD*.
std::atomic<BIO_METHOD*> g_nosigpipe_bio_method{nullptr};

[[nodiscard]] BIO_METHOD* create_nosigpipe_bio_method() noexcept {
  const int idx = BIO_get_new_index();
  if (idx < 0) {
    return nullptr;
  }
  BIO_METHOD* m = BIO_meth_new(
      idx | BIO_TYPE_SOURCE_SINK | BIO_TYPE_DESCRIPTOR, kNoSigpipeBioName);
  if (m == nullptr) {
    return nullptr;
  }
  if (BIO_meth_set_write(m, &nosigpipe_bio_write) != 1 ||
      BIO_meth_set_read(m, &nosigpipe_bio_read) != 1 ||
      BIO_meth_set_puts(m, &nosigpipe_bio_puts) != 1 ||
      BIO_meth_set_ctrl(m, &nosigpipe_bio_ctrl) != 1 ||
      BIO_meth_set_create(m, &nosigpipe_bio_create) != 1 ||
      BIO_meth_set_destroy(m, &nosigpipe_bio_destroy) != 1) {
    BIO_meth_free(m);
    return nullptr;
  }
  return m;
}

[[nodiscard]] BIO_METHOD* nosigpipe_socket_bio_method() noexcept {
  BIO_METHOD* existing = g_nosigpipe_bio_method.load(std::memory_order_acquire);
  if (existing != nullptr) {
    return existing;
  }
  BIO_METHOD* candidate = create_nosigpipe_bio_method();
  if (candidate == nullptr) {
    return nullptr;
  }
  BIO_METHOD* expected = nullptr;
  if (g_nosigpipe_bio_method.compare_exchange_strong(
          expected,
          candidate,
          std::memory_order_acq_rel,
          std::memory_order_acquire)) {
    return candidate;
  }
  BIO_meth_free(candidate);
  return expected;
}

}  // namespace

void configure_stream_fd_nonblocking_nosigpipe(int fd) noexcept {
  if (fd < 0) {
    return;
  }
  const int fd_flags = ::fcntl(fd, F_GETFD, 0);
  if (fd_flags >= 0) {
    (void)::fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC);
  }
  const int fl_flags = ::fcntl(fd, F_GETFL, 0);
  if (fl_flags >= 0) {
    (void)::fcntl(fd, F_SETFL, fl_flags | O_NONBLOCK);
  }
#if defined(SO_NOSIGPIPE)
  const int one = 1;
  (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

bool attach_nosigpipe_socket_bio(SSL* ssl, int fd) noexcept {
  if (ssl == nullptr || fd < 0) {
    return false;
  }
#if defined(SO_NOSIGPIPE)
  const int one = 1;
  (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  BIO_METHOD* method = nosigpipe_socket_bio_method();
  if (method == nullptr) {
    return false;
  }
  BIO* bio = BIO_new(method);
  if (bio == nullptr) {
    return false;
  }
  if (BIO_set_fd(bio, fd, BIO_NOCLOSE) != 1) {
    BIO_free(bio);
    return false;
  }
  SSL_set_bio(ssl, bio, bio);
  return true;
}

StreamIoStatus write_all_raw_fd(int fd,
                                std::span<const std::byte> data,
                                int timeout_ms) noexcept {
  std::size_t offset = 0;
  while (offset < data.size()) {
    const auto* ptr = reinterpret_cast<const char*>(data.data() + offset);
    const std::size_t rem = data.size() - offset;
    const ssize_t n = ::send(fd, ptr, rem, send_flags_nosigpipe());
    if (n > 0) {
      offset += static_cast<std::size_t>(n);
      continue;
    }
    if (n == 0) {
      return StreamIoStatus::kPeerClosedOrError;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      struct pollfd pfd {};
      pfd.fd = fd;
      pfd.events = POLLOUT;
      const int prc = ::poll(&pfd, 1, timeout_ms);
      if (prc == 0) {
        return StreamIoStatus::kTimeout;
      }
      if (prc < 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
        return StreamIoStatus::kPeerClosedOrError;
      }
      continue;
    }
    return StreamIoStatus::kPeerClosedOrError;
  }
  return StreamIoStatus::kOk;
}

StreamReadResult read_some_raw_fd(int fd,
                                  std::span<std::byte> buffer,
                                  int timeout_ms) noexcept {
  for (;;) {
    const ssize_t n = ::recv(fd, buffer.data(), buffer.size(), 0);
    if (n > 0) {
      return StreamReadResult{StreamIoStatus::kOk, static_cast<std::size_t>(n)};
    }
    if (n == 0) {
      return StreamReadResult{StreamIoStatus::kEof, 0};
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      if (!wait_fd_ready(fd, POLLIN, timeout_ms)) {
        return StreamReadResult{StreamIoStatus::kTimeout, 0};
      }
      continue;
    }
    return StreamReadResult{StreamIoStatus::kPeerClosedOrError, 0};
  }
}

// ------------------------------------------------------------------------------
// UpstreamConnection
// ------------------------------------------------------------------------------
bool UpstreamConnection::uses_nosigpipe_tls_bio() const noexcept {
  if (ssl_ == nullptr) {
    return false;
  }
  BIO* wbio = SSL_get_wbio(ssl_);
  if (wbio == nullptr) {
    return false;
  }
  const char* name = BIO_method_name(wbio);
  return name != nullptr && std::strcmp(name, kNoSigpipeBioName) == 0;
}

bool UpstreamConnection::is_idle_alive() const noexcept {
  if (fd_ < 0) {
    return false;
  }
  struct pollfd pfd {};
  pfd.fd = fd_;
  pfd.events = POLLIN;
  const int rc = ::poll(&pfd, 1, 0);
  if (rc < 0) {
    return false;
  }
  if ((pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
    return false;
  }
  if ((pfd.revents & POLLIN) != 0) {
    // An idle Keep-Alive connection must have ZERO unread upstream bytes!
    // Either the peer closed (recv == 0) or stale unexpected bytes arrived (anti-poisoning).
    char probe = 0;
    const ssize_t n = ::recv(fd_, &probe, 1, MSG_PEEK | MSG_DONTWAIT);
    if (n == 0 || n > 0) {
      return false;
    }
    if (errno != EAGAIN && errno != EWOULDBLOCK) {
      return false;
    }
  }
  return true;
}

StreamIoStatus UpstreamConnection::write_all(std::span<const std::byte> data,
                                             int timeout_ms) noexcept {
  if (fd_ < 0) {
    return StreamIoStatus::kPeerClosedOrError;
  }
  if (ssl_ == nullptr) {
    return write_all_raw_fd(fd_, data, timeout_ms);
  }

  std::size_t offset = 0;
  while (offset < data.size()) {
    const int chunk = static_cast<int>(
        data.size() - offset > 65536 ? 65536 : (data.size() - offset));
    ERR_clear_error();
    const int n = SSL_write(ssl_, data.data() + offset, chunk);
    if (n > 0) {
      offset += static_cast<std::size_t>(n);
      continue;
    }
    const int ssl_err = SSL_get_error(ssl_, n);
    if (ssl_err == SSL_ERROR_WANT_WRITE) {
      if (!wait_fd_ready(fd_, POLLOUT, timeout_ms)) {
        return StreamIoStatus::kTimeout;
      }
      continue;
    }
    if (ssl_err == SSL_ERROR_WANT_READ) {
      if (!wait_fd_ready(fd_, POLLIN, timeout_ms)) {
        return StreamIoStatus::kTimeout;
      }
      continue;
    }
    return StreamIoStatus::kPeerClosedOrError;
  }
  return StreamIoStatus::kOk;
}

StreamReadResult UpstreamConnection::read_some(std::span<std::byte> buffer,
                                               int timeout_ms) noexcept {
  if (fd_ < 0) {
    return StreamReadResult{StreamIoStatus::kPeerClosedOrError, 0};
  }
  if (ssl_ == nullptr) {
    return read_some_raw_fd(fd_, buffer, timeout_ms);
  }

  for (;;) {
    ERR_clear_error();
    const int n = SSL_read(ssl_, buffer.data(), static_cast<int>(buffer.size()));
    if (n > 0) {
      return StreamReadResult{StreamIoStatus::kOk, static_cast<std::size_t>(n)};
    }
    const int ssl_err = SSL_get_error(ssl_, n);
    if (ssl_err == SSL_ERROR_ZERO_RETURN) {
      return StreamReadResult{StreamIoStatus::kEof, 0};
    }
    if (ssl_err == SSL_ERROR_WANT_READ) {
      if (!wait_fd_ready(fd_, POLLIN, timeout_ms)) {
        return StreamReadResult{StreamIoStatus::kTimeout, 0};
      }
      continue;
    }
    if (ssl_err == SSL_ERROR_WANT_WRITE) {
      if (!wait_fd_ready(fd_, POLLOUT, timeout_ms)) {
        return StreamReadResult{StreamIoStatus::kTimeout, 0};
      }
      continue;
    }
    return StreamReadResult{StreamIoStatus::kPeerClosedOrError, 0};
  }
}

void UpstreamConnection::close_now() noexcept {
  if (ssl_ != nullptr) {
    ERR_clear_error();
    (void)SSL_shutdown(ssl_);
    SSL_free(ssl_);
    ssl_ = nullptr;
  }
  if (fd_ >= 0) {
    (void)::close(fd_);
    fd_ = -1;
  }
}

// ------------------------------------------------------------------------------
// UpstreamPool
// ------------------------------------------------------------------------------
UpstreamPool::UpstreamPool(DialCallback custom_dialer,
                           std::size_t max_idle_per_pool)
    : dialer_(custom_dialer ? std::move(custom_dialer) : &UpstreamPool::default_tcp_dial),
      max_idle_(max_idle_per_pool) {
  default_tls_ctx_ = SSL_CTX_new(TLS_client_method());
  if (default_tls_ctx_ != nullptr) {
    (void)SSL_CTX_set_min_proto_version(default_tls_ctx_, TLS1_3_VERSION);
    (void)SSL_CTX_set_default_verify_paths(default_tls_ctx_);
  }
}

UpstreamPool::~UpstreamPool() {
  idle_.clear();
  if (default_tls_ctx_ != nullptr) {
    SSL_CTX_free(default_tls_ctx_);
    default_tls_ctx_ = nullptr;
  }
}

int UpstreamPool::default_tcp_dial(const UpstreamTargetSpec& spec,
                                   int timeout_ms) noexcept {
  struct addrinfo hints {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  const std::string port_str = std::to_string(spec.port);
  struct addrinfo* res = nullptr;
  if (::getaddrinfo(spec.host.c_str(), port_str.c_str(), &hints, &res) != 0 ||
      res == nullptr) {
    return -1;
  }

  int connected_fd = -1;
  for (struct addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
    const int fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) {
      continue;
    }
    configure_stream_fd_nonblocking_nosigpipe(fd);

    const int rc = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
    if (rc == 0) {
      connected_fd = fd;
      break;
    }
    if (errno == EINPROGRESS) {
      struct pollfd pfd {};
      pfd.fd = fd;
      pfd.events = POLLOUT;
      if (::poll(&pfd, 1, timeout_ms) > 0) {
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 &&
            so_err == 0) {
          connected_fd = fd;
          break;
        }
      }
    }
    (void)::close(fd);
  }

  ::freeaddrinfo(res);
  return connected_fd;
}

UpstreamPool::AcquireResult UpstreamPool::acquire(const UpstreamTargetSpec& spec,
                                                  int timeout_ms) {
  // 1. Scan LIFO idle Keep-Alive sockets for matching (host, port, use_tls)
  for (auto it = idle_.end(); it != idle_.begin();) {
    --it;
    if (it->host == spec.host && it->port == spec.port &&
        it->use_tls == spec.use_tls) {
      UpstreamConnection candidate = std::move(it->conn);
      idle_.erase(it);
      if (candidate.is_idle_alive()) {
        return AcquireResult{std::move(candidate), true, {}};
      }
      // Stale or polluted idle socket: close immediately and continue
      candidate.close_now();
    }
  }

  // 2. Dial fresh transport stream
  const int fd = dialer_(spec, timeout_ms);
  if (fd < 0) {
    return AcquireResult{{}, false, "upstream_connect_refused_or_timeout"};
  }
  ++total_dials_;
  configure_stream_fd_nonblocking_nosigpipe(fd);

  if (!spec.use_tls) {
    return AcquireResult{UpstreamConnection(fd, nullptr), false, {}};
  }

  // 3. Perform non-blocking OpenSSL TLS 1.3 handshake with mandatory SNI + host check
  SSL_CTX* ctx = spec.custom_ssl_ctx != nullptr ? spec.custom_ssl_ctx : default_tls_ctx_;
  if (ctx == nullptr) {
    (void)::close(fd);
    return AcquireResult{{}, false, "tls_context_unavailable"};
  }

  SSL* ssl = SSL_new(ctx);
  if (ssl == nullptr) {
    (void)::close(fd);
    return AcquireResult{{}, false, "ssl_new_failed"};
  }

  (void)SSL_set_min_proto_version(ssl, TLS1_3_VERSION);
  if (SSL_set_tlsext_host_name(ssl, spec.host.c_str()) != 1) {
    SSL_free(ssl);
    (void)::close(fd);
    return AcquireResult{{}, false, "tls_sni_configuration_failed"};
  }

  if (spec.verify_peer_cert) {
    SSL_set_verify(ssl, SSL_VERIFY_PEER, nullptr);
    X509_VERIFY_PARAM* vparam = SSL_get0_param(ssl);
    if (vparam == nullptr ||
        X509_VERIFY_PARAM_set1_host(vparam, spec.host.c_str(), spec.host.size()) != 1) {
      SSL_free(ssl);
      (void)::close(fd);
      return AcquireResult{{}, false, "tls_host_verify_param_failed"};
    }
  } else {
    SSL_set_verify(ssl, SSL_VERIFY_NONE, nullptr);
  }

  if (!attach_nosigpipe_socket_bio(ssl, fd)) {
    SSL_free(ssl);
    (void)::close(fd);
    return AcquireResult{{}, false, "ssl_bio_attach_failed"};
  }

  for (;;) {
    ERR_clear_error();
    const int rc = SSL_connect(ssl);
    if (rc == 1) {
      return AcquireResult{UpstreamConnection(fd, ssl), false, {}};
    }
    const int ssl_err = SSL_get_error(ssl, rc);
    if (ssl_err == SSL_ERROR_WANT_READ) {
      if (!wait_fd_ready(fd, POLLIN, timeout_ms)) {
        SSL_free(ssl);
        (void)::close(fd);
        return AcquireResult{{}, false, "tls_handshake_timeout"};
      }
      continue;
    }
    if (ssl_err == SSL_ERROR_WANT_WRITE) {
      if (!wait_fd_ready(fd, POLLOUT, timeout_ms)) {
        SSL_free(ssl);
        (void)::close(fd);
        return AcquireResult{{}, false, "tls_handshake_timeout"};
      }
      continue;
    }
    SSL_free(ssl);
    (void)::close(fd);
    return AcquireResult{{}, false, "tls_handshake_or_cert_verification_failed"};
  }
}

void UpstreamPool::release(const UpstreamTargetSpec& spec,
                           UpstreamConnection&& conn) {
  if (!conn.valid()) {
    return;
  }
  if (idle_.size() >= max_idle_) {
    idle_.erase(idle_.begin());
  }
  idle_.push_back(IdleEntry{spec.host, spec.port, spec.use_tls, std::move(conn)});
}

}  // namespace lexweir::net
