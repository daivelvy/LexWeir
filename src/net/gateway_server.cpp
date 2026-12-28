#include "net/gateway_server.hpp"

#include "pipeline/protocol_bridge.hpp"
#include "pipeline/tool_prompt_shim.hpp"

#include <openssl/rand.h>

#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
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
      const std::string body =
          "{\"status\":\"ok\",\"service\":\"lexweir\",\"policy_generation\":" +
          std::to_string(policy_snap->generation) +
          ",\"total_requests\":" + std::to_string(m.total_requests) +
          ",\"xml_shimmed_tool_calls\":" + std::to_string(m.xml_shimmed_tool_calls) +
          ",\"policy_audited_requests\":" + std::to_string(m.policy_audited_requests) + "}";
      write_http_json_response(client_fd, 200, "OK", body, io_timeout_ms_);
      return;
    }

    total_requests_.fetch_add(1, std::memory_order_relaxed);

    const policy::AgentId prelim_agent =
        preclassify_agent_from_target(req.target, hdr_views);
    const policy::UpstreamEndpointPolicy* target_up =
        policy_snap->resolve_upstream_for_agent(prelim_agent);

    if (target_up == nullptr) {
      blocked_requests_.fetch_add(1, std::memory_order_relaxed);
      write_http_json_response(
          client_fd,
          404,
          "Not Found",
          "{\"error\":{\"message\":\"no_upstream_configured_for_agent\",\"type\":\"route_error\"}}",
          io_timeout_ms_);
      return;
    }

    const policy::RouteDecision route_dec = policy::evaluate_agent_route(
        effective_listen_host,
        req.target,
        hdr_views,
        req.body,
        *target_up,
        policy_snap->audit_only);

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
      const std::string_view phrase = (code == 400) ? "Bad Request" : "Forbidden";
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
  s.upstream_502_errors = upstream_502_errors_.load(std::memory_order_relaxed);
  s.total_ttft_us = total_ttft_us_.load(std::memory_order_relaxed);
  s.total_streamed_bytes = total_streamed_bytes_.load(std::memory_order_relaxed);
  return s;
}

}  // namespace lexweir::net
