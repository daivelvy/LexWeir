#include "net/gateway_server.hpp"

#include "pipeline/protocol_bridge.hpp"
#include "pipeline/tool_prompt_shim.hpp"

#include <openssl/rand.h>

#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <limits>
#include <netdb.h>
#include <netinet/in.h>
#include <new>
#include <optional>
#include <poll.h>
#include <random>
#include <sys/socket.h>
#include <unistd.h>

namespace lexweir::net {
namespace {

[[nodiscard]] pipeline::IngressProto to_ingress_proto(policy::WireProto wp) noexcept {
  switch (wp) {
    case policy::WireProto::kAnthropicMessages:
      return pipeline::IngressProto::kAnthropicMessages;
    case policy::WireProto::kOpenAiChat:
      return pipeline::IngressProto::kOpenAiChat;
    case policy::WireProto::kOpenAiResponses:
      return pipeline::IngressProto::kOpenAiResponses;
    case policy::WireProto::kGeminiGenerate:
      return pipeline::IngressProto::kGeminiGenerate;
  }
  return pipeline::IngressProto::kOpenAiChat;
}

[[nodiscard]] pipeline::EgressProto to_egress_proto(policy::WireProto wp) noexcept {
  switch (wp) {
    case policy::WireProto::kAnthropicMessages:
      return pipeline::EgressProto::kAnthropicMessages;
    case policy::WireProto::kOpenAiChat:
      return pipeline::EgressProto::kOpenAiChat;
    case policy::WireProto::kOpenAiResponses:
      return pipeline::EgressProto::kOpenAiResponses;
    case policy::WireProto::kGeminiGenerate:
      return pipeline::EgressProto::kGeminiGenerate;
  }
  return pipeline::EgressProto::kOpenAiChat;
}

[[nodiscard]] bool has_failover_peer_for(
    const policy::RuntimeGatewayPolicy& pol,
    const policy::UpstreamEndpointPolicy& target,
    const policy::AgentRouteBinding* route) noexcept {
  const std::uint8_t allowed_mask =
      (route != nullptr) ? route->allowed_tiers_mask : policy::kAllTrustTiersMask;
  for (const auto& u : pol.upstreams) {
    if (u.id == target.id || u.protocol != target.protocol) {
      continue;
    }
    if (u.trust_tier == target.trust_tier) {
      return true;
    }
    if (!pol.no_cross_tier_failover &&
        policy::trust_tier_in_mask(u.trust_tier, allowed_mask)) {
      return true;
    }
  }
  return false;
}

constexpr std::int64_t kCooldownSlotReclaiming =
    std::numeric_limits<std::int64_t>::min();

void init_process_nonce_key(std::uint64_t& k0, std::uint64_t& k1) noexcept {
  unsigned char key_bytes[16]{};
  if (RAND_bytes(key_bytes, sizeof(key_bytes)) == 1) {
    std::memcpy(&k0, key_bytes, sizeof(k0));
    std::memcpy(&k1, key_bytes + sizeof(k0), sizeof(k1));
    return;
  }
  try {
    std::random_device rd;
    k0 = (static_cast<std::uint64_t>(rd()) << 32) |
         static_cast<std::uint64_t>(rd());
    k1 = (static_cast<std::uint64_t>(rd()) << 32) |
         static_cast<std::uint64_t>(rd());
  } catch (...) {
    const auto ticks = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    k0 = ticks ^ 0x736f6d6570736575ULL;
    k1 = (ticks * 0x9e3779b97f4a7c15ULL) ^ 0x646f72616e646f6dULL;
  }
}

// Composite PipelineHook chaining ProtocolBridgeHook <-> PromptToolShimHook when a
// non-OpenAI downstream Agent (e.g. Claude Code speaking Anthropic /v1/messages)
// targets a text-only Web LLM sidecar (e.g. Gemini Web speaking OpenAI text + XML shim).
class ChainedBridgeAndShimHook final : public pipeline::PipelineHook {
 public:
  ChainedBridgeAndShimHook(pipeline::ProtocolBridgeHook& bridge,
                           pipeline::PromptToolShimHook& shim) noexcept
      : bridge_(bridge), shim_(shim) {}

  [[nodiscard]] pipeline::TransformResult on_request_body(
      std::span<const std::byte> request_body,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override {
    const auto step1 = bridge_.on_request_body(request_body, session_arena, chunk_arena);
    if (!step1.ok) {
      return step1;
    }
    const auto in2 = step1.modified ? step1.output_bytes : request_body;
    return shim_.on_request_body(in2, session_arena, chunk_arena);
  }

  [[nodiscard]] pipeline::TransformResult on_response_chunk(
      std::span<const std::byte> upstream_chunk,
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override {
    const auto step1 = shim_.on_response_chunk(upstream_chunk, session_arena, chunk_arena);
    if (!step1.ok || step1.output_bytes.empty()) {
      return step1;
    }
    return bridge_.on_response_chunk(step1.output_bytes, session_arena, chunk_arena);
  }

  [[nodiscard]] pipeline::TransformResult on_response_end(
      core::SessionArena& session_arena,
      core::ChunkArena& chunk_arena) noexcept override {
    try {
      const auto tail1 = shim_.on_response_end(session_arena, chunk_arena);
      if (!tail1.ok) {
        return tail1;
      }
      std::span<const std::byte> mid_bytes{};
      if (!tail1.output_bytes.empty()) {
        const auto mid =
            bridge_.on_response_chunk(tail1.output_bytes, session_arena, chunk_arena);
        if (!mid.ok) {
          return mid;
        }
        if (!mid.output_bytes.empty()) {
          auto* mid_copy = static_cast<std::byte*>(
              chunk_arena.resource()->allocate(mid.output_bytes.size(), 8));
          std::memcpy(mid_copy, mid.output_bytes.data(), mid.output_bytes.size());
          mid_bytes = std::span<const std::byte>(mid_copy, mid.output_bytes.size());
        }
      }
      const auto tail2 = bridge_.on_response_end(session_arena, chunk_arena);
      if (!tail2.ok) {
        return tail2;
      }
      if (mid_bytes.empty()) {
        return tail2;
      }
      if (tail2.output_bytes.empty()) {
        return pipeline::TransformResult{mid_bytes, true, true, {}};
      }
      const std::size_t total = mid_bytes.size() + tail2.output_bytes.size();
      auto* combined =
          static_cast<std::byte*>(chunk_arena.resource()->allocate(total, 8));
      std::memcpy(combined, mid_bytes.data(), mid_bytes.size());
      std::memcpy(combined + mid_bytes.size(),
                  tail2.output_bytes.data(),
                  tail2.output_bytes.size());
      return pipeline::TransformResult{
          std::span<const std::byte>(combined, total), true, true, {}};
    } catch (const std::bad_alloc&) {
      return pipeline::TransformResult{{}, false, false, "chunk_arena_bad_alloc"};
    }
  }

 private:
  pipeline::ProtocolBridgeHook& bridge_;
  pipeline::PromptToolShimHook& shim_;
};

[[nodiscard]] policy::AgentId preclassify_agent_from_target(
    std::string_view raw_target,
    std::span<const policy::IncomingHeaderView> headers) noexcept {
  policy::UpstreamEndpointPolicy dummy;
  dummy.id = "probe";
  dummy.host = "127.0.0.1";
  const auto probe = policy::evaluate_agent_route("preclassify-probe", raw_target, headers, {}, dummy);
  return probe.agent;
}

[[nodiscard]] std::uint64_t fnv1a_64_nonzero(std::string_view s) noexcept {
  std::uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : s) {
    h ^= static_cast<std::uint64_t>(c);
    h *= 1099511628211ULL;
  }
  return (h == 0) ? 1ULL : h;
}

[[nodiscard]] std::int64_t steady_now_ms() noexcept {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

[[nodiscard]] std::string_view http_status_phrase(std::uint16_t code) noexcept {
  switch (code) {
    case 400:
      return "Bad Request";
    case 403:
      return "Forbidden";
    case 404:
      return "Not Found";
    case 429:
      return "Too Many Requests";
    case 503:
      return "Service Unavailable";
    default:
      return "Forbidden";
  }
}

void write_http_json_response(int fd,
                              std::uint16_t status_code,
                              std::string_view status_text,
                              std::string_view json_body,
                              int timeout_ms) noexcept {
  std::string resp;
  resp.reserve(160 + json_body.size());
  resp.append("HTTP/1.1 ");
  resp.append(std::to_string(status_code));
  resp.push_back(' ');
  resp.append(status_text);
  resp.append("\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: ");
  resp.append(std::to_string(json_body.size()));
  resp.append("\r\n\r\n");
  resp.append(json_body);

  (void)write_all_raw_fd(
      fd,
      std::span<const std::byte>(
          reinterpret_cast<const std::byte*>(resp.data()), resp.size()),
      timeout_ms);
}

}  // namespace

GatewayServer::GatewayServer(policy::RcuGatewayPolicyManager& policy_mgr,
                             UpstreamPool::DialCallback custom_dialer,
                             int io_timeout_ms,
                             int keepalive_idle_timeout_ms)
    : policy_mgr_(policy_mgr),
      custom_dialer_(std::move(custom_dialer)),
      io_timeout_ms_(io_timeout_ms),
      keepalive_idle_timeout_ms_(keepalive_idle_timeout_ms > 0
                                     ? keepalive_idle_timeout_ms
                                     : io_timeout_ms) {
  init_process_nonce_key(nonce_k0_, nonce_k1_);
}

GatewayServer::~GatewayServer() { stop(); }

bool GatewayServer::start_tcp_listener(std::string_view bind_host,
                                       std::uint16_t bind_port,
                                       std::uint32_t worker_count) {
  if (running_.load(std::memory_order_acquire)) {
    return false;
  }

  struct addrinfo hints {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;

  const std::string host_str(bind_host.empty() ? "127.0.0.1" : bind_host);
  const std::string port_str = std::to_string(bind_port);
  struct addrinfo* res = nullptr;
  if (::getaddrinfo(host_str.c_str(), port_str.c_str(), &hints, &res) != 0 ||
      res == nullptr) {
    return false;
  }

  int lfd = -1;
  for (struct addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
    const int fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) {
      continue;
    }
    const int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    configure_stream_fd_nonblocking_nosigpipe(fd);

    if (::bind(fd, ai->ai_addr, ai->ai_addrlen) == 0 && ::listen(fd, 128) == 0) {
      lfd = fd;
      break;
    }
    (void)::close(fd);
  }
  ::freeaddrinfo(res);

  if (lfd < 0) {
    return false;
  }

  struct sockaddr_storage bound_addr {};
  socklen_t addr_len = sizeof(bound_addr);
  if (::getsockname(lfd, reinterpret_cast<struct sockaddr*>(&bound_addr), &addr_len) == 0) {
    if (bound_addr.ss_family == AF_INET) {
      bound_port_ = ntohs(
          reinterpret_cast<const struct sockaddr_in*>(&bound_addr)->sin_port);
    } else if (bound_addr.ss_family == AF_INET6) {
      bound_port_ = ntohs(
          reinterpret_cast<const struct sockaddr_in6*>(&bound_addr)->sin6_port);
    }
  } else {
    bound_port_ = bind_port;
  }

  active_listen_host_ = host_str;
  listen_fd_.store(lfd, std::memory_order_release);
  stop_requested_.store(false, std::memory_order_release);
  running_.store(true, std::memory_order_release);

  const std::uint32_t n_workers = (worker_count == 0) ? 1 : worker_count;
  workers_.reserve(n_workers);
  for (std::uint32_t i = 0; i < n_workers; ++i) {
    workers_.emplace_back(&GatewayServer::worker_accept_loop, this);
  }
  return true;
}

void GatewayServer::stop() noexcept {
  stop_requested_.store(true, std::memory_order_release);
  if (const int lfd = listen_fd_.load(std::memory_order_acquire); lfd >= 0) {
    (void)::shutdown(lfd, SHUT_RDWR);
  }
  for (auto& w : workers_) {
    if (w.joinable()) {
      w.join();
    }
  }
  workers_.clear();
  if (const int lfd = listen_fd_.exchange(-1, std::memory_order_acq_rel); lfd >= 0) {
    (void)::close(lfd);
  }
  running_.store(false, std::memory_order_release);
}

std::int64_t GatewayServer::current_steady_ms() noexcept {
  return steady_now_ms();
}

void GatewayServer::mark_upstream_cooldown(std::string_view upstream_id,
                                           std::uint32_t cooldown_sec,
                                           std::int64_t now_steady_ms) noexcept {
  if (upstream_id.empty() || cooldown_sec == 0) {
    return;
  }
  const std::uint64_t h = fnv1a_64_nonzero(upstream_id);
  const std::int64_t until_ms =
      now_steady_ms + static_cast<std::int64_t>(cooldown_sec) * 1000LL;
  const std::size_t start = static_cast<std::size_t>(h % kMaxCooldownSlots);
  for (std::size_t i = 0; i < kMaxCooldownSlots; ++i) {
    auto& slot = cooldown_slots_[(start + i) % kMaxCooldownSlots];
    const std::uint64_t cur_h = slot.id_hash.load(std::memory_order_acquire);
    if (cur_h == h) {
      std::int64_t cur_until = slot.until_steady_ms.load(std::memory_order_acquire);
      while (cur_until != kCooldownSlotReclaiming) {
        if (slot.until_steady_ms.compare_exchange_weak(
                cur_until, until_ms, std::memory_order_acq_rel)) {
          return;
        }
      }
      continue;
    }
    if (cur_h == 0) {
      std::uint64_t expected = 0;
      if (slot.id_hash.compare_exchange_strong(
              expected, h, std::memory_order_acq_rel)) {
        slot.until_steady_ms.store(until_ms, std::memory_order_release);
        return;
      }
      if (expected == h) {
        std::int64_t cur_until = slot.until_steady_ms.load(std::memory_order_acquire);
        while (cur_until != kCooldownSlotReclaiming) {
          if (slot.until_steady_ms.compare_exchange_weak(
                  cur_until, until_ms, std::memory_order_acq_rel)) {
            return;
          }
        }
      }
    }
  }
  // Fallback: atomically reclaim an expired slot via CAS sentinel if all 64 slots are occupied.
  for (std::size_t i = 0; i < kMaxCooldownSlots; ++i) {
    auto& slot = cooldown_slots_[(start + i) % kMaxCooldownSlots];
    std::int64_t cur_until = slot.until_steady_ms.load(std::memory_order_acquire);
    if (cur_until == kCooldownSlotReclaiming || cur_until > now_steady_ms) {
      continue;
    }
    if (slot.until_steady_ms.compare_exchange_strong(
            cur_until, kCooldownSlotReclaiming, std::memory_order_acq_rel)) {
      slot.id_hash.store(h, std::memory_order_release);
      slot.until_steady_ms.store(until_ms, std::memory_order_release);
      return;
    }
  }
}

std::int64_t GatewayServer::upstream_cooldown_until_ms(
    std::string_view upstream_id) const noexcept {
  if (upstream_id.empty()) {
    return 0;
  }
  const std::uint64_t h = fnv1a_64_nonzero(upstream_id);
  const std::size_t start = static_cast<std::size_t>(h % kMaxCooldownSlots);
  for (std::size_t i = 0; i < kMaxCooldownSlots; ++i) {
    const auto& slot = cooldown_slots_[(start + i) % kMaxCooldownSlots];
    const std::uint64_t cur_h = slot.id_hash.load(std::memory_order_acquire);
    if (cur_h == h) {
      const std::int64_t v = slot.until_steady_ms.load(std::memory_order_acquire);
      return (v > 0) ? v : 0;
    }
    if (cur_h == 0) {
      return 0;
    }
  }
  return 0;
}

void GatewayServer::clear_upstream_cooldowns() noexcept {
  for (auto& slot : cooldown_slots_) {
    slot.until_steady_ms.store(0, std::memory_order_release);
    slot.id_hash.store(0, std::memory_order_release);
  }
}

void GatewayServer::worker_accept_loop() noexcept {
  UpstreamPool worker_pool(custom_dialer_);
  core::SessionArena session_arena;
  core::ChunkArena chunk_arena;

  while (!stop_requested_.load(std::memory_order_acquire)) {
    const int lfd = listen_fd_.load(std::memory_order_acquire);
    if (lfd < 0) {
      break;
    }
    struct pollfd pfd {};
    pfd.fd = lfd;
    pfd.events = POLLIN;
    const int rc = ::poll(&pfd, 1, 50);
    if (rc <= 0 || stop_requested_.load(std::memory_order_acquire)) {
      continue;
    }
    if ((pfd.revents & POLLIN) == 0) {
      continue;
    }

    for (;;) {
      const int cfd = ::accept(lfd, nullptr, nullptr);
      if (cfd < 0) {
        if (errno == EINTR) {
          continue;
        }
        if (errno == EMFILE || errno == ENFILE) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        break;
      }
      configure_stream_fd_nonblocking_nosigpipe(cfd);
      serve_client_connection(cfd, worker_pool, session_arena, chunk_arena);
      (void)::close(cfd);
    }
  }
}

void GatewayServer::serve_client_connection(
    int client_fd,
    UpstreamPool& worker_pool,
    core::SessionArena& session_arena,
    core::ChunkArena& chunk_arena) noexcept {
  configure_stream_fd_nonblocking_nosigpipe(client_fd);

  for (;;) {
    HttpRequestParser req_parser;
    std::array<std::byte, 8192> io_buf{};
    while (!req_parser.message_complete()) {
      const auto rd = read_some_raw_fd(client_fd, io_buf, keepalive_idle_timeout_ms_);
      if (rd.status != StreamIoStatus::kOk) {
        return;
      }
      if (!req_parser.feed(
              std::span<const std::byte>(io_buf.data(), rd.bytes_transferred))) {
        write_http_json_response(
            client_fd,
            400,
            "Bad Request",
            "{\"error\":{\"message\":\"malformed_http_request\",\"type\":\"invalid_request_error\"}}",
            io_timeout_ms_);
        return;
      }
    }

    ParsedHttpRequest req = req_parser.request();
    const auto policy_snap = policy_mgr_.active();
    if (!policy_snap) {
      write_http_json_response(
          client_fd,
          503,
          "Service Unavailable",
          "{\"error\":{\"message\":\"policy_uninitialized\",\"type\":\"server_error\"}}",
          io_timeout_ms_);
      return;
    }

    std::vector<policy::IncomingHeaderView> hdr_views;
    hdr_views.reserve(req.headers.size());
    for (const auto& h : req.headers) {
      hdr_views.push_back(policy::IncomingHeaderView{h.name, h.value});
    }

    const std::string_view effective_listen_host =
        running_.load(std::memory_order_acquire)
            ? std::string_view(active_listen_host_)
            : std::string_view(policy_snap->listen_host);

    // Enforce loopback DNS-rebinding & Origin check BEFORE /healthz or any route!
    if (!policy::is_loopback_request_allowed(effective_listen_host, hdr_views)) {
      blocked_requests_.fetch_add(1, std::memory_order_relaxed);
      write_http_json_response(
          client_fd,
          403,
          "Forbidden",
          "{\"error\":{\"message\":\"lexweir fail_closed: dns_rebinding_blocked\",\"type\":\"policy_blocked\"}}",
          io_timeout_ms_);
      return;
    }

    // Health endpoint (now strictly protected by loopback DNS-rebinding fence!)
    if (req.method == "GET" &&
        (req.target == "/healthz" || req.target == "/agent/healthz")) {
      const auto m = metrics_snapshot();
      const bool killed = kill_switch_active_.load(std::memory_order_acquire);
      const std::string body =
          "{\"status\":\"" + std::string(killed ? "killed" : "ok") +
          "\",\"service\":\"lexweir\",\"policy_generation\":" +
          std::to_string(policy_snap->generation) +
          ",\"policy_rev\":" + std::to_string(policy_mgr_.rev()) +
          ",\"kill_switch\":" + std::string(killed ? "true" : "false") +
          ",\"total_requests\":" + std::to_string(m.total_requests) +
          ",\"xml_shimmed_tool_calls\":" + std::to_string(m.xml_shimmed_tool_calls) +
          ",\"policy_audited_requests\":" + std::to_string(m.policy_audited_requests) +
          ",\"kill_switch_rejected_requests\":" +
          std::to_string(m.kill_switch_rejected_requests) + "}";
      write_http_json_response(client_fd, 200, "OK", body, io_timeout_ms_);
      return;
    }

    total_requests_.fetch_add(1, std::memory_order_relaxed);

    // Lock-free atomic emergency Kill Switch: fail_closed 503 gateway_killed
    // immediately with zero upstream dials.
    if (kill_switch_active_.load(std::memory_order_acquire)) {
      blocked_requests_.fetch_add(1, std::memory_order_relaxed);
      kill_switch_rejected_requests_.fetch_add(1, std::memory_order_relaxed);
      const policy::AgentId killed_agent =
          preclassify_agent_from_target(req.target, hdr_views);
      const bool is_anthropic =
          (killed_agent == policy::AgentId::kClaudeCode) ||
          (req.target.find("/messages") != std::string::npos);
      const std::string_view err_json =
          is_anthropic
              ? std::string_view(
                    "{\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"message\":\"lexweir fail_closed: gateway_killed\"}}")
              : std::string_view(
                    "{\"error\":{\"message\":\"lexweir fail_closed: gateway_killed\",\"type\":\"gateway_killed\"}}");
      write_http_json_response(
          client_fd, 503, "Service Unavailable", err_json, io_timeout_ms_);
      return;
    }

    const policy::AgentId prelim_agent =
        preclassify_agent_from_target(req.target, hdr_views);

    std::array<policy::UpstreamCooldownView, kMaxCooldownSlots> cooldown_views{};
    const std::size_t n_up =
        std::min(policy_snap->upstreams.size(), kMaxCooldownSlots);
    for (std::size_t i = 0; i < n_up; ++i) {
      cooldown_views[i].upstream_id = policy_snap->upstreams[i].id;
      cooldown_views[i].cooldown_until_ms =
          upstream_cooldown_until_ms(policy_snap->upstreams[i].id);
    }

    const std::int64_t now_ms = steady_now_ms();
    const std::uint64_t rr_hint =
        failover_rr_counter_.fetch_add(1, std::memory_order_relaxed);
    const policy::FailoverSelectionResult sel =
        policy_snap->select_upstream_with_failover(
            prelim_agent,
            req.body,
            std::span<const policy::UpstreamCooldownView>(cooldown_views.data(), n_up),
            now_ms,
            rr_hint);

    const policy::UpstreamEndpointPolicy* target_up = sel.selected;
    if (target_up == nullptr) {
      blocked_requests_.fetch_add(1, std::memory_order_relaxed);
      const std::uint16_t code =
          (sel.reject_http_status != 0) ? sel.reject_http_status : 403;
      const std::string_view reject_code =
          sel.reject_code.empty() ? std::string_view("no_upstream_configured_for_agent")
                                  : sel.reject_code;
      const bool is_anthropic =
          (prelim_agent == policy::AgentId::kClaudeCode) ||
          (req.target.find("/messages") != std::string::npos);
      std::string err_json;
      if (is_anthropic) {
        err_json =
            "{\"type\":\"error\",\"error\":{\"type\":\"permission_error\",\"message\":\"lexweir fail_closed: " +
            std::string(reject_code) + "\"}}";
      } else {
        err_json =
            "{\"error\":{\"message\":\"lexweir fail_closed: " +
            std::string(reject_code) + "\",\"type\":\"policy_blocked\"}}";
      }
      write_http_json_response(
          client_fd, code, http_status_phrase(code), err_json, io_timeout_ms_);
      return;
    }

    if (sel.failed_over) {
      failover_requests_.fetch_add(1, std::memory_order_relaxed);
    }

    const policy::AgentRouteBinding* prelim_route_binding =
        policy_snap->resolve_route_for_agent(prelim_agent);
    policy::RouteTrustConstraints trust_constraints{};
    if (prelim_route_binding != nullptr) {
      trust_constraints.allowed_tiers_mask = prelim_route_binding->allowed_tiers_mask;
      trust_constraints.confidential_min_tier =
          prelim_route_binding->confidential_min_tier;
    }

    const policy::RouteDecision route_dec = policy::evaluate_agent_route(
        effective_listen_host,
        req.target,
        hdr_views,
        req.body,
        *target_up,
        policy_snap->audit_only,
        trust_constraints);

    if (route_dec.audit_logged_confidential) {
      policy_audited_requests_.fetch_add(1, std::memory_order_relaxed);
    }

    const policy::AgentRouteBinding* route_binding =
        policy_snap->resolve_route_for_agent(route_dec.agent);
    std::string override_model;
    pipeline::OpenAiRequestRewriteOptions rewrite_opts{};
    if (route_binding != nullptr) {
      override_model = route_binding->override_model;
      rewrite_opts.override_model = route_binding->override_model;
      rewrite_opts.reasoning_override_model = route_binding->reasoning_override_model;
      rewrite_opts.reasoning_model_suffix = route_binding->reasoning_model_suffix;
      rewrite_opts.reasoning_effort_max = route_binding->reasoning_effort_max;
    }

    if (!route_dec.allowed) {
      blocked_requests_.fetch_add(1, std::memory_order_relaxed);
      const std::uint16_t code =
          (route_dec.reject_http_status != 0) ? route_dec.reject_http_status : 403;
      const std::string_view phrase = http_status_phrase(code);
      std::string err_json;
      if (route_dec.ingress_proto == policy::WireProto::kAnthropicMessages) {
        err_json =
            "{\"type\":\"error\",\"error\":{\"type\":\"permission_error\",\"message\":\"lexweir fail_closed: " +
            std::string(route_dec.reject_code) + "\"}}";
      } else {
        err_json =
            "{\"error\":{\"message\":\"lexweir fail_closed: " +
            std::string(route_dec.reject_code) +
            "\",\"type\":\"policy_blocked\"}}";
      }
      write_http_json_response(client_fd, code, phrase, err_json, io_timeout_ms_);
      return;
    }

    if (route_dec.strip_client_credentials) {
      std::vector<HttpHeader> filtered;
      filtered.reserve(req.headers.size() + 1);
      for (auto& h : req.headers) {
        if (!policy::should_strip_downstream_auth_header(h.name, route_dec)) {
          filtered.push_back(std::move(h));
        }
      }
      req.headers = std::move(filtered);
    }

    if (!target_up->upstream_bearer_token.empty()) {
      auto ascii_iequals = [](std::string_view a, std::string_view b) noexcept {
        if (a.size() != b.size()) {
          return false;
        }
        for (std::size_t i = 0; i < a.size(); ++i) {
          if (std::tolower(static_cast<unsigned char>(a[i])) !=
              std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
          }
        }
        return true;
      };

      std::vector<HttpHeader> filtered;
      filtered.reserve(req.headers.size() + 1);
      for (auto& h : req.headers) {
        if (!ascii_iequals(h.name, "authorization")) {
          filtered.push_back(std::move(h));
        }
      }
      filtered.push_back(
          HttpHeader{"Authorization", "Bearer " + target_up->upstream_bearer_token});
      req.headers = std::move(filtered);
    }

    const pipeline::IngressProto ingress = to_ingress_proto(route_dec.ingress_proto);
    const pipeline::EgressProto egress = to_egress_proto(route_dec.egress_proto);
    const bool is_json_post = (req.method == "POST" && !req.body.empty());
    const bool needs_proto_bridge =
        is_json_post &&
        (static_cast<std::uint8_t>(ingress) != static_cast<std::uint8_t>(egress));
    const bool needs_xml_shim =
        is_json_post &&
        (route_dec.tool_mode == policy::UpstreamToolMode::kXmlShim);

    UpstreamTargetSpec up_spec;
    up_spec.host = target_up->host;
    up_spec.port = target_up->port;
    up_spec.use_tls = target_up->tls;
    up_spec.verify_peer_cert = target_up->tls;

    const std::size_t dynamic_doc_cap =
        std::max<std::size_t>(256 * 1024, req.body.size() * 2 + 64 * 1024);

    pipeline::PassThroughHook passthrough_hook;
    std::optional<pipeline::ProtocolBridgeHook> bridge_hook;
    std::optional<pipeline::PromptToolShimHook> shim_hook;
    std::optional<pipeline::OpenAiRequestRewriteHook> rewrite_hook;
    std::optional<ChainedBridgeAndShimHook> chained_hook;

    pipeline::PipelineHook* active_hook = &passthrough_hook;
    if (needs_proto_bridge && needs_xml_shim) {
      bridge_hook.emplace(ingress, egress, override_model, dynamic_doc_cap);
      shim_hook.emplace(
          pipeline::derive_session_tool_nonce(nonce_k0_, nonce_k1_, req.body),
          dynamic_doc_cap,
          /*emit_non_stream_as_sse=*/true,
          rewrite_opts);
      chained_hook.emplace(*bridge_hook, *shim_hook);
      active_hook = &(*chained_hook);
      bridged_requests_.fetch_add(1, std::memory_order_relaxed);
    } else if (needs_proto_bridge) {
      bridge_hook.emplace(ingress, egress, override_model, dynamic_doc_cap);
      active_hook = &(*bridge_hook);
      bridged_requests_.fetch_add(1, std::memory_order_relaxed);
    } else if (needs_xml_shim) {
      shim_hook.emplace(
          pipeline::derive_session_tool_nonce(nonce_k0_, nonce_k1_, req.body),
          dynamic_doc_cap,
          /*emit_non_stream_as_sse=*/false,
          rewrite_opts);
      active_hook = &(*shim_hook);
    } else if (is_json_post &&
               ingress == pipeline::IngressProto::kOpenAiChat &&
               egress == pipeline::EgressProto::kOpenAiChat &&
               rewrite_opts.has_any_rewrite()) {
      rewrite_hook.emplace(rewrite_opts, dynamic_doc_cap);
      active_hook = &(*rewrite_hook);
    }

    const ProxyTransactionStats tx = forward_parsed_http_transaction(
        client_fd,
        req,
        up_spec,
        route_dec.forwarded_target,
        ingress,
        *active_hook,
        worker_pool,
        session_arena,
        chunk_arena,
        io_timeout_ms_);

    if (tx.status_code == 429) {
      if (has_failover_peer_for(*policy_snap, *target_up, prelim_route_binding)) {
        const std::uint32_t effective_cooldown_sec =
            tx.has_retry_after ? tx.retry_after_sec : target_up->cooldown_sec;
        mark_upstream_cooldown(
            target_up->id, effective_cooldown_sec, steady_now_ms());
      }
    }
    if (tx.fail_closed_502_emitted) {
      upstream_502_errors_.fetch_add(1, std::memory_order_relaxed);
    }
    if (tx.ok && shim_hook.has_value() && shim_hook->shimmed_tool_call_count() > 0) {
      shimmed_tool_calls_.fetch_add(
          shim_hook->shimmed_tool_call_count(), std::memory_order_relaxed);
    }
    total_ttft_us_.fetch_add(tx.ttft_us, std::memory_order_relaxed);
    total_streamed_bytes_.fetch_add(tx.downstream_body_bytes, std::memory_order_relaxed);

    chunk_arena.reset_chunk();
    session_arena.wipe_and_reset();

    if (!tx.ok || !req.keep_alive) {
      return;
    }
  }
}

GatewayMetricsSnapshot GatewayServer::metrics_snapshot() const noexcept {
  GatewayMetricsSnapshot s{};
  s.total_requests = total_requests_.load(std::memory_order_relaxed);
  s.protocol_bridged_requests = bridged_requests_.load(std::memory_order_relaxed);
  s.xml_shimmed_tool_calls = shimmed_tool_calls_.load(std::memory_order_relaxed);
  s.policy_blocked_requests = blocked_requests_.load(std::memory_order_relaxed);
  s.policy_audited_requests = policy_audited_requests_.load(std::memory_order_relaxed);
  s.kill_switch_rejected_requests =
      kill_switch_rejected_requests_.load(std::memory_order_relaxed);
  s.failover_requests = failover_requests_.load(std::memory_order_relaxed);
  s.upstream_502_errors = upstream_502_errors_.load(std::memory_order_relaxed);
  s.total_ttft_us = total_ttft_us_.load(std::memory_order_relaxed);
  s.total_streamed_bytes = total_streamed_bytes_.load(std::memory_order_relaxed);
  return s;
}

}  // namespace lexweir::net
