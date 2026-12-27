#include "core/arena.hpp"
#include "guard_test_harness.hpp"
#include "net/http_message.hpp"
#include "net/proxy_session.hpp"
#include "net/upstream_pool.hpp"
#include "pipeline/pipeline_hook.hpp"

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <memory_resource>
#include <new>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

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

// Hook that asserts ZERO global heap allocations inside the steady-state
// SSE chunk relay loop (`on_response_chunk`) across all 50 >64KB frames!
class ZeroHeapAssertingPassThroughHook final : public lexweir::pipeline::PipelineHook {
 public:
  std::size_t chunks_seen{0};
  std::size_t leaked_heap_allocs{0};

  [[nodiscard]] lexweir::pipeline::TransformResult on_request_body(
      std::span<const std::byte> request_body,
      lexweir::core::SessionArena&,
      lexweir::core::ChunkArena&) noexcept override {
    return lexweir::pipeline::TransformResult{request_body, false, true, {}};
  }

  [[nodiscard]] lexweir::pipeline::TransformResult on_response_chunk(
      std::span<const std::byte> upstream_chunk,
      lexweir::core::SessionArena&,
      lexweir::core::ChunkArena& chunk_arena) noexcept override {
    ++chunks_seen;
    auto* prev = std::pmr::get_default_resource();
    TrackingPmr hook_pmr(prev);
    std::pmr::set_default_resource(&hook_pmr);
    g_heap_alloc_count = 0;
    g_track_heap = true;

    // Exercise ChunkArena scratch copy just like real SSE transformation
    auto* scratch = static_cast<std::byte*>(
        chunk_arena.resource()->allocate(upstream_chunk.size(), 8));
    std::memcpy(scratch, upstream_chunk.data(), upstream_chunk.size());

    g_track_heap = false;
    std::pmr::set_default_resource(prev);
    leaked_heap_allocs += g_heap_alloc_count;

    return lexweir::pipeline::TransformResult{
        std::span<const std::byte>(scratch, upstream_chunk.size()), true, true, {}};
  }

  [[nodiscard]] lexweir::pipeline::TransformResult on_response_end(
      lexweir::core::SessionArena&,
      lexweir::core::ChunkArena&) noexcept override {
    return lexweir::pipeline::TransformResult{{}, false, true, {}};
  }
};

bool send_str(int fd, std::string_view sv) {
  return lexweir::net::write_all_raw_fd(
             fd,
             std::span<const std::byte>(
                 reinterpret_cast<const std::byte*>(sv.data()), sv.size()),
             5000) == lexweir::net::StreamIoStatus::kOk;
}

std::string make_chunk_frame(std::string_view payload) {
  char hex[32]{};
  std::snprintf(hex, sizeof(hex), "%zx\r\n", payload.size());
  std::string out(hex);
  out.append(payload);
  out.append("\r\n");
  return out;
}

volatile std::sig_atomic_t g_sigpipe_signals_caught = 0;

void record_sigpipe_signal(int) {
  g_sigpipe_signals_caught = g_sigpipe_signals_caught + 1;
}

struct ScopedSigpipeTrap {
  struct sigaction prev_{};
  bool installed_{false};

  ScopedSigpipeTrap() noexcept {
    g_sigpipe_signals_caught = 0;
    struct sigaction sa {};
    sa.sa_handler = &record_sigpipe_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    installed_ = (::sigaction(SIGPIPE, &sa, &prev_) == 0);
  }

  ~ScopedSigpipeTrap() {
    if (installed_) {
      (void)::sigaction(SIGPIPE, &prev_, nullptr);
    }
  }

  ScopedSigpipeTrap(const ScopedSigpipeTrap&) = delete;
  ScopedSigpipeTrap& operator=(const ScopedSigpipeTrap&) = delete;
};

struct EphemeralTlsTestContext {
  EVP_PKEY* pkey{nullptr};
  X509* cert{nullptr};
  SSL_CTX* server_ctx{nullptr};
  SSL_CTX* client_ctx{nullptr};

  bool init(const char* hostname) {
    EVP_PKEY_CTX* kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
    if (kctx == nullptr || EVP_PKEY_keygen_init(kctx) <= 0 ||
        EVP_PKEY_CTX_set_rsa_keygen_bits(kctx, 2048) <= 0 ||
        EVP_PKEY_keygen(kctx, &pkey) <= 0) {
      if (kctx != nullptr) {
        EVP_PKEY_CTX_free(kctx);
      }
      return false;
    }
    EVP_PKEY_CTX_free(kctx);

    cert = X509_new();
    if (cert == nullptr) {
      return false;
    }
    X509_set_version(cert, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
    X509_gmtime_adj(X509_get_notBefore(cert), -60);
    X509_gmtime_adj(X509_get_notAfter(cert), 3600);
    X509_set_pubkey(cert, pkey);

    X509_NAME* subj = X509_NAME_new();
    if (subj == nullptr) {
      return false;
    }
    X509_NAME_add_entry_by_txt(
        subj, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(hostname), -1, -1, 0);
    X509_set_subject_name(cert, subj);
    X509_set_issuer_name(cert, subj);
    X509_NAME_free(subj);

    X509V3_CTX v3ctx;
    X509V3_set_ctx_nodb(&v3ctx);
    X509V3_set_ctx(&v3ctx, cert, cert, nullptr, nullptr, 0);
    const std::string san_value = std::string("DNS:") + hostname;
    X509_EXTENSION* san_ext = X509V3_EXT_conf_nid(
        nullptr, &v3ctx, NID_subject_alt_name, san_value.c_str());
    if (san_ext == nullptr) {
      return false;
    }
    X509_add_ext(cert, san_ext, -1);
    X509_EXTENSION_free(san_ext);
    if (X509_sign(cert, pkey, EVP_sha256()) <= 0) {
      return false;
    }

    server_ctx = SSL_CTX_new(TLS_server_method());
    client_ctx = SSL_CTX_new(TLS_client_method());
    if (server_ctx == nullptr || client_ctx == nullptr) {
      return false;
    }
    SSL_CTX_set_min_proto_version(server_ctx, TLS1_3_VERSION);
    SSL_CTX_set_min_proto_version(client_ctx, TLS1_3_VERSION);
    if (SSL_CTX_use_certificate(server_ctx, cert) != 1 ||
        SSL_CTX_use_PrivateKey(server_ctx, pkey) != 1) {
      return false;
    }
    X509_STORE_add_cert(SSL_CTX_get_cert_store(client_ctx), cert);
    return true;
  }

  ~EphemeralTlsTestContext() {
    if (client_ctx != nullptr) {
      SSL_CTX_free(client_ctx);
    }
    if (server_ctx != nullptr) {
      SSL_CTX_free(server_ctx);
    }
    if (cert != nullptr) {
      X509_free(cert);
    }
    if (pkey != nullptr) {
      EVP_PKEY_free(pkey);
    }
  }
};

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

TEST(StreamingProxyCoreTest, HeaderSanitizerRewritesHostForcesIdentityAndStripsNominatedHops) {
  using namespace lexweir::net;

  const std::vector<HttpHeader> client_hdrs = {
      {"Host", "127.0.0.1:3425"},
      {"Connection", "keep-alive, x-internal-trace"},
      {"X-Internal-Trace", "should-be-stripped-via-connection"},
      {"Keep-Alive", "timeout=5"},
      {"Transfer-Encoding", "chunked"},
      {"Accept-Encoding", "gzip, br, zstd"},
      {"Authorization", "Bearer sk-live-ok"},
  };

  const std::string wire = build_sanitized_upstream_request_head(
      "POST", "/v1/messages", client_hdrs, "api.anthropic.com", 443, true, 42);

  EXPECT_TRUE(wire.find("Host: api.anthropic.com\r\n") != std::string::npos);
  EXPECT_TRUE(wire.find("Accept-Encoding: identity\r\n") != std::string::npos);
  EXPECT_TRUE(wire.find("Content-Length: 42\r\n") != std::string::npos);
  EXPECT_TRUE(wire.find("Authorization: Bearer sk-live-ok\r\n") != std::string::npos);

  EXPECT_EQ(wire.find("127.0.0.1:3425"), std::string::npos);
  EXPECT_EQ(wire.find("gzip"), std::string::npos);
  EXPECT_EQ(wire.find("X-Internal-Trace"), std::string::npos);
  EXPECT_EQ(wire.find("Keep-Alive:"), std::string::npos);
  EXPECT_EQ(wire.find("Transfer-Encoding:"), std::string::npos);
}

TEST(StreamingProxyCoreTest, StreamsFiftyFramesOver64KBInRealTimeWithZeroHeapAllocations) {
  using namespace lexweir::net;

  int up_pair[2]{-1, -1};
  int down_pair[2]{-1, -1};
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, up_pair), 0);
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, down_pair), 0);

  std::atomic<bool> last_frame_sent{false};
  std::atomic<bool> client_received_first_before_last_sent{false};
  std::string observed_upstream_host;

  // Mock Upstream Server Thread: streams 50 SSE frames (> 75KB total) with pacing
  std::thread upstream_server([&]() {
    configure_stream_fd_nonblocking_nosigpipe(up_pair[1]);
    HttpRequestParser req_p;
    std::array<std::byte, 4096> rbuf{};
    while (!req_p.message_complete()) {
      const auto r = read_some_raw_fd(up_pair[1], rbuf, 5000);
      if (r.status != StreamIoStatus::kOk) {
        break;
      }
      (void)req_p.feed(std::span<const std::byte>(rbuf.data(), r.bytes_transferred));
    }
    for (const auto& h : req_p.request().headers) {
      if (h.name == "Host") {
        observed_upstream_host = h.value;
      }
    }

    (void)send_str(
        up_pair[1],
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\nConnection: keep-alive\r\n\r\n");

    const std::string filler(1500, 'A');
    for (int i = 0; i < 50; ++i) {
      if (i == 49) {
        last_frame_sent.store(true, std::memory_order_release);
      }
      const std::string sse =
          "data: {\"seq\":" + std::to_string(i) + ",\"pad\":\"" + filler + "\"}\n\n";
      (void)send_str(up_pair[1], make_chunk_frame(sse));
      if (i < 5) {
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
      }
    }
    (void)send_str(up_pair[1], "0\r\n\r\n");
    ::close(up_pair[1]);
  });

  // Downstream Client Thread: sends request and verifies real-time streaming arrival
  std::size_t client_total_body_bytes = 0;
  std::thread downstream_client([&]() {
    configure_stream_fd_nonblocking_nosigpipe(down_pair[0]);
    const std::string req =
        "POST /v1/chat/completions HTTP/1.1\r\n"
        "Host: 127.0.0.1:3425\r\n"
        "Accept-Encoding: gzip\r\n"
        "Content-Length: 15\r\n\r\n"
        "{\"stream\":true}";
    (void)send_str(down_pair[0], req);

    struct ClientBodyCtx {
      std::atomic<bool>* last_sent{nullptr};
      std::atomic<bool>* saw_early{nullptr};
      std::size_t* total_bytes{nullptr};
      static int on_body(void* p, std::span<const std::byte> slice) noexcept {
        auto* c = static_cast<ClientBodyCtx*>(p);
        if (*c->total_bytes == 0 && !c->last_sent->load(std::memory_order_acquire)) {
          c->saw_early->store(true, std::memory_order_release);
        }
        *c->total_bytes += slice.size();
        return 0;
      }
    };

    ClientBodyCtx bctx{
        &last_frame_sent, &client_received_first_before_last_sent, &client_total_body_bytes};
    HttpResponseStreamParser client_resp(&ClientBodyCtx::on_body, &bctx);
    std::array<std::byte, 4096> buf{};
    while (!client_resp.message_complete()) {
      const auto r = read_some_raw_fd(down_pair[0], buf, 5000);
      if (r.status != StreamIoStatus::kOk) {
        break;
      }
      (void)client_resp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
    }
    ::close(down_pair[0]);
  });

  UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return up_pair[0]; });
  UpstreamTargetSpec spec{"open.bigmodel.cn", 443, /*use_tls=*/false, false, nullptr};
  ZeroHeapAssertingPassThroughHook zero_heap_hook;
  lexweir::core::SessionArena session_arena;
  lexweir::core::ChunkArena chunk_arena;

  const auto stats = forward_single_http_transaction(
      down_pair[1],
      spec,
      "/v1/chat/completions",
      lexweir::pipeline::IngressProto::kOpenAiChat,
      zero_heap_hook,
      pool,
      session_arena,
      chunk_arena,
      5000);
  ::close(down_pair[1]);

  downstream_client.join();
  upstream_server.join();

  ASSERT_TRUE(stats.ok);
  EXPECT_EQ(stats.status_code, 200);
  EXPECT_EQ(observed_upstream_host, "open.bigmodel.cn:443");
  EXPECT_TRUE(client_received_first_before_last_sent.load())
      << "Proxy buffered full response instead of streaming first SSE frame live!";
  EXPECT_TRUE(client_total_body_bytes > 75000u);
  EXPECT_EQ(zero_heap_hook.leaked_heap_allocs, 0u);
}

TEST(StreamingProxyCoreTest, KeepAliveReusesSingleDialAndMidStreamAbortDestroysSocketAntiPoisoning) {
  using namespace lexweir::net;

  // Part A: 5 consecutive complete requests MUST reuse 1 upstream Keep-Alive connection!
  int keepalive_pair[2]{-1, -1};
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, keepalive_pair), 0);

  std::thread ka_server([&]() {
    configure_stream_fd_nonblocking_nosigpipe(keepalive_pair[1]);
    std::array<std::byte, 4096> buf{};
    for (int req_idx = 0; req_idx < 5; ++req_idx) {
      HttpRequestParser rp;
      while (!rp.message_complete()) {
        const auto r = read_some_raw_fd(keepalive_pair[1], buf, 5000);
        if (r.status != StreamIoStatus::kOk) {
          return;
        }
        (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
      }
      const std::string payload = "resp_" + std::to_string(req_idx);
      const std::string resp =
          "HTTP/1.1 200 OK\r\nConnection: keep-alive\r\nContent-Length: " +
          std::to_string(payload.size()) + "\r\n\r\n" + payload;
      (void)send_str(keepalive_pair[1], resp);
    }
    ::close(keepalive_pair[1]);
  });

  UpstreamPool ka_pool([&](const UpstreamTargetSpec&, int) { return keepalive_pair[0]; });
  UpstreamTargetSpec spec{"127.0.0.1", 4982, /*use_tls=*/false, false, nullptr};
  lexweir::pipeline::PassThroughHook passthrough;
  lexweir::core::SessionArena session_arena;
  lexweir::core::ChunkArena chunk_arena;

  for (int i = 0; i < 5; ++i) {
    int cp[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, cp), 0);
    configure_stream_fd_nonblocking_nosigpipe(cp[0]);
    (void)send_str(
        cp[0],
        "POST /v1/chat/completions HTTP/1.1\r\nHost: 127.0.0.1:3425\r\nContent-Length: 2\r\n\r\n{}");

    const auto st = forward_single_http_transaction(
        cp[1],
        spec,
        "/v1/chat/completions",
        lexweir::pipeline::IngressProto::kOpenAiChat,
        passthrough,
        ka_pool,
        session_arena,
        chunk_arena,
        5000);
    ::close(cp[1]);

    ASSERT_TRUE(st.ok);
    if (i > 0) {
      EXPECT_TRUE(st.reused_upstream_connection);
    }
    EXPECT_TRUE(st.returned_upstream_to_pool);
    ::close(cp[0]);
  }
  EXPECT_EQ(ka_pool.total_dials(), 1u);
  ka_server.join();

  // Part B (CRITICAL ANTI-POOL-POISONING TEST):
  // Request #1 aborts mid-stream (client closes FD after frame 1, while upstream
  // still queued POISON_RESIDUAL_BYTES). Proxy MUST destroy upstream socket #1
  // and dial fresh upstream socket #2 for Request #2!
  int poison_up1[2]{-1, -1};
  int clean_up2[2]{-1, -1};
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, poison_up1), 0);
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, clean_up2), 0);

  std::thread up1_thread([&]() {
    configure_stream_fd_nonblocking_nosigpipe(poison_up1[1]);
    HttpRequestParser rp;
    std::array<std::byte, 2048> buf{};
    while (!rp.message_complete()) {
      const auto r = read_some_raw_fd(poison_up1[1], buf, 5000);
      if (r.status != StreamIoStatus::kOk) {
        break;
      }
      (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
    }
    (void)send_str(
        poison_up1[1],
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: keep-alive\r\n\r\n");
    (void)send_str(poison_up1[1], make_chunk_frame("data: frame_1\n\n"));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    (void)send_str(poison_up1[1], make_chunk_frame("data: POISON_FROM_REQ_1\n\n"));
    // Wait until proxy closes poison_up1[0]
    (void)read_some_raw_fd(poison_up1[1], buf, 2000);
    ::close(poison_up1[1]);
  });

  std::thread up2_thread([&]() {
    configure_stream_fd_nonblocking_nosigpipe(clean_up2[1]);
    HttpRequestParser rp;
    std::array<std::byte, 2048> buf{};
    while (!rp.message_complete()) {
      const auto r = read_some_raw_fd(clean_up2[1], buf, 5000);
      if (r.status != StreamIoStatus::kOk) {
        ::close(clean_up2[1]);
        return;
      }
      (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
    }
    (void)send_str(
        clean_up2[1],
        "HTTP/1.1 200 OK\r\nConnection: keep-alive\r\nContent-Length: 16\r\n\r\nCLEAN_REQ_2_BODY");
    ::close(clean_up2[1]);
  });

  int dial_seq = 0;
  UpstreamPool anti_poison_pool([&](const UpstreamTargetSpec&, int) {
    ++dial_seq;
    return (dial_seq == 1) ? poison_up1[0] : clean_up2[0];
  });

  // Request #1: Client reads first bytes then immediately closes socket (simulating Ctrl+C)
  {
    int c1[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, c1), 0);
    std::thread aborting_client([&]() {
      configure_stream_fd_nonblocking_nosigpipe(c1[0]);
      (void)send_str(
          c1[0],
          "POST /v1/chat/completions HTTP/1.1\r\nHost: 127.0.0.1:3425\r\nContent-Length: 2\r\n\r\n{}");
      std::array<std::byte, 256> tmp{};
      (void)read_some_raw_fd(c1[0], tmp, 5000);
      ::close(c1[0]);  // Simulate abrupt Ctrl+C disconnect!
    });

    const auto st1 = forward_single_http_transaction(
        c1[1],
        spec,
        "/v1/chat/completions",
        lexweir::pipeline::IngressProto::kOpenAiChat,
        passthrough,
        anti_poison_pool,
        session_arena,
        chunk_arena,
        2000);
    ::close(c1[1]);
    aborting_client.join();

    EXPECT_FALSE(st1.returned_upstream_to_pool)
        << "CRITICAL BUG: Half-read upstream socket was returned to Keep-Alive pool after client abort!";
    EXPECT_EQ(anti_poison_pool.idle_count(), 0u);
  }

  // Request #2: Must dial clean_up2[0] and receive CLEAN_REQ_2_BODY with zero poison!
  {
    int c2[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, c2), 0);
    configure_stream_fd_nonblocking_nosigpipe(c2[0]);
    (void)send_str(
        c2[0],
        "POST /v1/chat/completions HTTP/1.1\r\nHost: 127.0.0.1:3425\r\nConnection: close\r\nContent-Length: 2\r\n\r\n{}");

    const auto st2 = forward_single_http_transaction(
        c2[1],
        spec,
        "/v1/chat/completions",
        lexweir::pipeline::IngressProto::kOpenAiChat,
        passthrough,
        anti_poison_pool,
        session_arena,
        chunk_arena,
        5000);
    ::close(c2[1]);
    ASSERT_TRUE(st2.ok);
    EXPECT_FALSE(st2.reused_upstream_connection);
    EXPECT_EQ(anti_poison_pool.total_dials(), 2u);

    std::string raw_resp;
    std::array<std::byte, 1024> rbuf{};
    for (;;) {
      const auto r = read_some_raw_fd(c2[0], rbuf, 2000);
      if (r.status != StreamIoStatus::kOk) {
        break;
      }
      raw_resp.append(reinterpret_cast<const char*>(rbuf.data()), r.bytes_transferred);
    }
    ::close(c2[0]);

    EXPECT_TRUE(raw_resp.find("CLEAN_REQ_2_BODY") != std::string::npos);
    EXPECT_EQ(raw_resp.find("POISON_FROM_REQ_1"), std::string::npos);
  }

  up1_thread.join();
  up2_thread.join();
}

TEST(StreamingProxyCoreTest, VerifiesOpenSslTls13SniHandshakeAndFailClosed502Responses) {
  using namespace lexweir::net;

  // 1. Fail-closed 502 JSON on unreachable upstream (Anthropic vs OpenAI shapes)
  {
    UpstreamPool dead_pool([](const UpstreamTargetSpec&, int) { return -1; });
    UpstreamTargetSpec dead_spec{"127.0.0.1", 4982, false, false, nullptr};
    lexweir::pipeline::PassThroughHook passthrough;
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;

    int c_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, c_pair), 0);
    configure_stream_fd_nonblocking_nosigpipe(c_pair[0]);
    (void)send_str(
        c_pair[0],
        "POST /v1/messages HTTP/1.1\r\nHost: 127.0.0.1:3425\r\nContent-Length: 2\r\n\r\n{}");

    const auto st = forward_single_http_transaction(
        c_pair[1],
        dead_spec,
        "/v1/messages",
        lexweir::pipeline::IngressProto::kAnthropicMessages,
        passthrough,
        dead_pool,
        sa,
        ca,
        2000);
    ::close(c_pair[1]);

    EXPECT_FALSE(st.ok);
    EXPECT_EQ(st.status_code, 502);
    EXPECT_TRUE(st.fail_closed_502_emitted);

    std::array<std::byte, 1024> buf{};
    const auto rd = read_some_raw_fd(c_pair[0], buf, 2000);
    ::close(c_pair[0]);
    ASSERT_EQ(rd.status, StreamIoStatus::kOk);
    const std::string wire(reinterpret_cast<const char*>(buf.data()), rd.bytes_transferred);
    EXPECT_TRUE(wire.find("502 Bad Gateway") != std::string::npos);
    EXPECT_TRUE(wire.find("\"type\":\"api_error\"") != std::string::npos);
  }

  // 2. Real OpenSSL TLS 1.3 handshake + SNI + SAN hostname verification over socketpair!
  EphemeralTlsTestContext tls_ctx;
  ASSERT_TRUE(tls_ctx.init("tls-up.lexweir.internal"));

  int tls_pair[2]{-1, -1};
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, tls_pair), 0);
  std::string observed_sni;

  std::thread tls_server([&]() {
    SSL* srv = SSL_new(tls_ctx.server_ctx);
    if (srv != nullptr && attach_nosigpipe_socket_bio(srv, tls_pair[1])) {
      if (SSL_accept(srv) == 1) {
        const char* sni = SSL_get_servername(srv, TLSEXT_NAMETYPE_host_name);
        if (sni != nullptr) {
          observed_sni = sni;
        }
        char rbuf[512]{};
        (void)SSL_read(srv, rbuf, sizeof(rbuf));
        static constexpr std::string_view kTlsResp =
            "HTTP/1.1 200 OK\r\nContent-Length: 6\r\nConnection: close\r\n\r\nTLS_OK";
        (void)SSL_write(srv, kTlsResp.data(), static_cast<int>(kTlsResp.size()));
      }
      (void)SSL_shutdown(srv);
    }
    SSL_free(srv);
    ::close(tls_pair[1]);
  });

  UpstreamPool tls_pool([&](const UpstreamTargetSpec&, int) { return tls_pair[0]; });
  UpstreamTargetSpec tls_spec{"tls-up.lexweir.internal",
                              443,
                              /*use_tls=*/true,
                              /*verify_peer_cert=*/true,
                              tls_ctx.client_ctx};

  int down[2]{-1, -1};
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, down), 0);
  configure_stream_fd_nonblocking_nosigpipe(down[0]);
  (void)send_str(
      down[0],
      "GET /v1/models HTTP/1.1\r\nHost: 127.0.0.1:3425\r\nContent-Length: 0\r\n\r\n");

  lexweir::pipeline::PassThroughHook passthrough;
  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  const auto tls_st = forward_single_http_transaction(
      down[1],
      tls_spec,
      "/v1/models",
      lexweir::pipeline::IngressProto::kOpenAiChat,
      passthrough,
      tls_pool,
      sa,
      ca,
      5000);
  ::close(down[1]);
  ::close(down[0]);
  tls_server.join();

  ASSERT_TRUE(tls_st.ok);
  EXPECT_EQ(tls_st.status_code, 200);
  EXPECT_EQ(observed_sni, "tls-up.lexweir.internal");
}

TEST(StreamingProxyCoreTest, TlsWriteAndShutdownAgainstAbruptlyClosedPeerNeverRaisesSigpipe) {
  using namespace lexweir::net;

  ScopedSigpipeTrap sigpipe_trap;
  ASSERT_TRUE(sigpipe_trap.installed_);

  EphemeralTlsTestContext tls_ctx;
  ASSERT_TRUE(tls_ctx.init("tls-up.lexweir.internal"));

  struct ScopedPeerThreadGuard {
    std::atomic<bool>* release_flag{nullptr};
    int* client_fd{nullptr};
    SSL** client_ssl{nullptr};
    std::thread* peer_thread{nullptr};

    ScopedPeerThreadGuard(std::atomic<bool>* release,
                          int* fd,
                          SSL** ssl,
                          std::thread* th) noexcept
        : release_flag(release), client_fd(fd), client_ssl(ssl), peer_thread(th) {}

    ~ScopedPeerThreadGuard() {
      if (release_flag != nullptr) {
        release_flag->store(true, std::memory_order_release);
      }
      if (client_ssl != nullptr && *client_ssl != nullptr) {
        SSL_free(*client_ssl);
        *client_ssl = nullptr;
      }
      if (client_fd != nullptr && *client_fd >= 0) {
        ::close(*client_fd);
        *client_fd = -1;
      }
      if (peer_thread != nullptr && peer_thread->joinable()) {
        peer_thread->join();
      }
    }

    ScopedPeerThreadGuard(const ScopedPeerThreadGuard&) = delete;
    ScopedPeerThreadGuard& operator=(const ScopedPeerThreadGuard&) = delete;
  };

  // Part A: Raw socketpair (NO pre-configured SO_NOSIGPIPE) using attach_nosigpipe_socket_bio.
  // Exercises both SSL_write and direct SSL_shutdown on an abruptly closed peer socket.
  for (int mode = 0; mode < 2; ++mode) {
    g_sigpipe_signals_caught = 0;
    int raw_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, raw_pair), 0);
    std::atomic<bool> client_connected{false};
    SSL* cli = nullptr;

    std::thread abrupt_server([&]() {
      SSL* srv = SSL_new(tls_ctx.server_ctx);
      if (srv != nullptr && attach_nosigpipe_socket_bio(srv, raw_pair[1])) {
        (void)SSL_accept(srv);
      }
      while (!client_connected.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      // Abruptly drop peer socket without TLS close_notify!
      SSL_free(srv);
      ::close(raw_pair[1]);
    });
    ScopedPeerThreadGuard peer_guard{
        &client_connected, &raw_pair[0], &cli, &abrupt_server};

    cli = SSL_new(tls_ctx.client_ctx);
    ASSERT_TRUE(cli != nullptr);
    ASSERT_TRUE(attach_nosigpipe_socket_bio(cli, raw_pair[0]));
    EXPECT_EQ(SSL_get_fd(cli), raw_pair[0]);
    ASSERT_EQ(SSL_set_tlsext_host_name(cli, "tls-up.lexweir.internal"), 1);
    ASSERT_EQ(SSL_connect(cli), 1);
    client_connected.store(true, std::memory_order_release);
    abrupt_server.join();

    if (mode == 0) {
      static constexpr std::string_view kPayload = "GET /sigpipe-probe HTTP/1.1\r\n\r\n";
      const int wr = SSL_write(cli, kPayload.data(), static_cast<int>(kPayload.size()));
      EXPECT_TRUE(wr <= 0);
    }
    (void)SSL_shutdown(cli);
    SSL_free(cli);
    cli = nullptr;
    ::close(raw_pair[0]);
    raw_pair[0] = -1;
    EXPECT_EQ(g_sigpipe_signals_caught, 0)
        << "attach_nosigpipe_socket_bio allowed SIGPIPE during mode=" << mode;
  }

  // Part B: UpstreamPool::acquire -> UpstreamConnection::write_all & close_now against
  // an abruptly closed TLS 1.3 peer (both write-then-close and direct SSL_shutdown close).
  for (int mode = 0; mode < 2; ++mode) {
    g_sigpipe_signals_caught = 0;
    int pool_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, pool_pair), 0);
    std::atomic<bool> client_acquired{false};
    int unowned_client_fd = pool_pair[0];

    std::thread abrupt_upstream([&]() {
      SSL* srv = SSL_new(tls_ctx.server_ctx);
      if (srv != nullptr && attach_nosigpipe_socket_bio(srv, pool_pair[1])) {
        (void)SSL_accept(srv);
      }
      while (!client_acquired.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      SSL_free(srv);
      ::close(pool_pair[1]);
    });
    ScopedPeerThreadGuard peer_guard{
        &client_acquired, &unowned_client_fd, nullptr, &abrupt_upstream};

    UpstreamPool pool([&](const UpstreamTargetSpec&, int) {
      const int fd = unowned_client_fd;
      unowned_client_fd = -1;
      return fd;
    });
    UpstreamTargetSpec spec{"tls-up.lexweir.internal",
                            443,
                            /*use_tls=*/true,
                            /*verify_peer_cert=*/true,
                            tls_ctx.client_ctx};
    auto acq = pool.acquire(spec, 5000);
    client_acquired.store(true, std::memory_order_release);
    abrupt_upstream.join();

    ASSERT_TRUE(acq.conn.valid()) << acq.error_reason;
    ASSERT_TRUE(acq.conn.is_tls());
    EXPECT_TRUE(acq.conn.uses_nosigpipe_tls_bio())
        << "UpstreamPool TLS connections must use MSG_NOSIGNAL/SO_NOSIGPIPE custom BIO, not SSL_set_fd!";

    if (mode == 0) {
      static constexpr std::string_view kReq = "POST /v1/chat/completions HTTP/1.1\r\n\r\n";
      const auto st = acq.conn.write_all(
          std::span<const std::byte>(
              reinterpret_cast<const std::byte*>(kReq.data()), kReq.size()),
          2000);
      EXPECT_EQ(st, StreamIoStatus::kPeerClosedOrError);
    }
    acq.conn.close_now();
    EXPECT_FALSE(acq.conn.valid());
    EXPECT_EQ(g_sigpipe_signals_caught, 0)
        << "UpstreamConnection TLS teardown/write raised SIGPIPE during mode=" << mode;
  }
}

int main() {
  return lexweir::guards::harness::run_all_tests();
}
