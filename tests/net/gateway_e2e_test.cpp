#include "core/arena.hpp"
#include "guard_test_harness.hpp"
#include "net/gateway_server.hpp"
#include "net/http_message.hpp"
#include "policy/policy_loader.hpp"

#include <simdjson.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {

bool send_all(int fd, std::string_view sv) {
  return lexweir::net::write_all_raw_fd(
             fd,
             std::span<const std::byte>(
                 reinterpret_cast<const std::byte*>(sv.data()), sv.size()),
             5000) == lexweir::net::StreamIoStatus::kOk;
}

std::string chunk_frame(std::string_view payload) {
  char hex[32]{};
  std::snprintf(hex, sizeof(hex), "%zx\r\n", payload.size());
  std::string out(hex);
  out.append(payload);
  out.append("\r\n");
  return out;
}

std::string extract_nonce_tag_from_system_prompt(std::string_view body) {
  const std::size_t pos = body.find("<lexw_call_");
  if (pos == std::string_view::npos || pos + 16 > body.size()) {
    return {};
  }
  return std::string(body.substr(pos + 11, 4));
}

std::string read_full_http_response_body(int fd, std::uint16_t* status_out = nullptr) {
  struct BodyAcc {
    std::string out;
    static int on_body(void* ctx, std::span<const std::byte> s) noexcept {
      static_cast<BodyAcc*>(ctx)->out.append(
          reinterpret_cast<const char*>(s.data()), s.size());
      return 0;
    }
  } acc;

  lexweir::net::HttpResponseStreamParser rp(&BodyAcc::on_body, &acc);
  std::array<std::byte, 4096> buf{};
  while (!rp.message_complete()) {
    const auto r = lexweir::net::read_some_raw_fd(fd, buf, 5000);
    if (r.status == lexweir::net::StreamIoStatus::kEof) {
      (void)rp.finish_eof();
      break;
    }
    if (r.status != lexweir::net::StreamIoStatus::kOk) {
      break;
    }
    (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
  }
  if (status_out != nullptr) {
    *status_out = rp.status_code();
  }
  return acc.out;
}

static constexpr std::string_view kGeminiWebPolicyYaml = R"(
listen:
  host: 127.0.0.1
  port: 3425
  workers: 1

upstreams:
  - id: local_gemini_web
    host: 127.0.0.1
    port: 4982
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: xml_shim
    trust_tier: web_session_sidecar
    auth_mode: none

routes:
  - agent: zcode
    default_upstream: local_gemini_web
  - agent: claude
    default_upstream: local_gemini_web
)";

}  // namespace

TEST(GatewayE2ETest, ZCodeCallsGeminiWebSidecarWithXmlToolShimmingAndAuthStripping) {
  using namespace lexweir::net;
  using namespace lexweir::policy;

  const auto loaded = parse_gateway_policy_yaml(kGeminiWebPolicyYaml, 1);
  ASSERT_TRUE(loaded.ok);
  RcuGatewayPolicyManager policy_mgr(loaded.policy);

  int sidecar_pair[2]{-1, -1};
  int zcode_pair[2]{-1, -1};
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sidecar_pair), 0);
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, zcode_pair), 0);

  bool sidecar_saw_auth_header = false;
  bool sidecar_saw_raw_tools_field = false;
  std::string sidecar_observed_path;

  // Simulated local Gemini Web Sidecar (text-only OpenAI SSE endpoint on 127.0.0.1:4982)
  std::thread gemini_web_sidecar([&]() {
    configure_stream_fd_nonblocking_nosigpipe(sidecar_pair[1]);
    HttpRequestParser rp;
    std::array<std::byte, 4096> buf{};
    while (!rp.message_complete()) {
      const auto r = read_some_raw_fd(sidecar_pair[1], buf, 5000);
      if (r.status != StreamIoStatus::kOk) {
        break;
      }
      (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
    }

    sidecar_observed_path = rp.request().target;
    for (const auto& h : rp.request().headers) {
      if (h.name == "Authorization" || h.name == "authorization") {
        sidecar_saw_auth_header = true;
      }
    }

    simdjson::dom::parser jp;
    simdjson::dom::element doc;
    if (jp.parse(rp.request().body).get(doc) == simdjson::SUCCESS) {
      simdjson::dom::element dummy;
      sidecar_saw_raw_tools_field = (doc["tools"].get(dummy) == simdjson::SUCCESS);
    }

    // Extract randomized 4-hex nonce injected by LexWeir's PromptToolShimHook!
    const std::string nonce = extract_nonce_tag_from_system_prompt(rp.request().body);

    (void)send_all(
        sidecar_pair[1],
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n");

    // Stream C++ template angle brackets + split XML tool call across 2 chunks!
    const std::string f1 =
        "data: {\"id\":\"gw-1\",\"model\":\"gemini-2.5-pro-web\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Checking std::vector<int>:\\n<lexw_ca\"},\"finish_reason\":null}]}\n\n";
    const std::string f2 =
        "data: {\"id\":\"gw-1\",\"model\":\"gemini-2.5-pro-web\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"ll_" +
        nonce +
        ">{\\\"name\\\":\\\"read_file\\\",\\\"arguments\\\":{\\\"path\\\":\\\"CMakeLists.txt\\\"}}</lexw_call_" +
        nonce + ">\"},\"finish_reason\":null}]}\n\n";
    const std::string f3 =
        "data: {\"id\":\"gw-1\",\"model\":\"gemini-2.5-pro-web\",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";

    (void)send_all(sidecar_pair[1], chunk_frame(f1));
    (void)send_all(sidecar_pair[1], chunk_frame(f2));
    (void)send_all(sidecar_pair[1], chunk_frame(f3));
    (void)send_all(sidecar_pair[1], "0\r\n\r\n");
    ::close(sidecar_pair[1]);
  });

  GatewayServer gateway(
      policy_mgr, [&](const UpstreamTargetSpec&, int) { return sidecar_pair[0]; });

  // Simulated ZCode client sending OpenAI Chat request with tools & commercial token
  std::uint16_t status_code = 0;
  std::string zcode_received_sse;
  std::thread zcode_client([&]() {
    configure_stream_fd_nonblocking_nosigpipe(zcode_pair[0]);
    static constexpr std::string_view kZCodeBody = R"({
      "model": "gemini-2.5-pro",
      "stream": true,
      "messages": [{"role": "user", "content": "Read CMakeLists.txt"}],
      "tools": [{"type": "function", "function": {"name": "read_file", "parameters": {"type": "object"}}}]
    })";
    const std::string req =
        "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
        "Host: 127.0.0.1:3425\r\n"
        "Authorization: Bearer sk-zcode-paid-plan-secret\r\n"
        "Connection: close\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: " +
        std::to_string(kZCodeBody.size()) + "\r\n\r\n" + std::string(kZCodeBody);
    (void)send_all(zcode_pair[0], req);
    zcode_received_sse = read_full_http_response_body(zcode_pair[0], &status_code);
    ::close(zcode_pair[0]);
  });

  UpstreamPool worker_pool([&](const UpstreamTargetSpec&, int) { return sidecar_pair[0]; });
  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  gateway.serve_client_connection(zcode_pair[1], worker_pool, sa, ca);
  ::close(zcode_pair[1]);

  zcode_client.join();
  gemini_web_sidecar.join();

  EXPECT_EQ(status_code, 200);
  EXPECT_EQ(sidecar_observed_path, "/v1/chat/completions");
  EXPECT_FALSE(sidecar_saw_auth_header)
      << "ZCode commercial Authorization token leaked to Gemini Web Sidecar!";
  EXPECT_FALSE(sidecar_saw_raw_tools_field)
      << "Top-level tools array was not stripped before hitting Gemini Web Sidecar!";

  // ZCode MUST receive clean C++ angle-bracket text + structured OpenAI tool_calls + finish_reason:"tool_calls"!
  EXPECT_TRUE(zcode_received_sse.find("Checking std::vector<int>:") != std::string::npos);
  EXPECT_TRUE(zcode_received_sse.find("\"tool_calls\"") != std::string::npos);
  EXPECT_TRUE(zcode_received_sse.find("\"name\":\"read_file\"") != std::string::npos);
  EXPECT_TRUE(zcode_received_sse.find("\"finish_reason\":\"tool_calls\"") != std::string::npos);
  EXPECT_EQ(gateway.metrics_snapshot().xml_shimmed_tool_calls, 1u);
}

TEST(GatewayE2ETest, ChainsClaudeCodeAnthropicProtocolIntoGeminiWebSidecarAndFencesConfidentialCode) {
  using namespace lexweir::net;
  using namespace lexweir::policy;

  const auto loaded = parse_gateway_policy_yaml(kGeminiWebPolicyYaml, 1);
  ASSERT_TRUE(loaded.ok);
  RcuGatewayPolicyManager policy_mgr(loaded.policy);

  // Part A: Chained Claude Code (Anthropic /v1/messages) -> Gemini Web Sidecar (OpenAI text + XML shim)
  {
    int sidecar_pair[2]{-1, -1};
    int claude_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sidecar_pair), 0);
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, claude_pair), 0);

    std::thread gemini_web_sidecar([&]() {
      configure_stream_fd_nonblocking_nosigpipe(sidecar_pair[1]);
      HttpRequestParser rp;
      std::array<std::byte, 4096> buf{};
      while (!rp.message_complete()) {
        const auto r = read_some_raw_fd(sidecar_pair[1], buf, 5000);
        if (r.status != StreamIoStatus::kOk) {
          break;
        }
        (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
      }
      const std::string nonce = extract_nonce_tag_from_system_prompt(rp.request().body);
      (void)send_all(
          sidecar_pair[1],
          "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n");
      const std::string chunk =
          "data: {\"id\":\"gw-2\",\"model\":\"gemini-web\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"<lexw_call_" +
          nonce +
          ">{\\\"name\\\":\\\"bash\\\",\\\"arguments\\\":{\\\"cmd\\\":\\\"ctest\\\"}}</lexw_call_" +
          nonce + ">\"},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n";
      (void)send_all(sidecar_pair[1], chunk_frame(chunk));
      (void)send_all(sidecar_pair[1], "0\r\n\r\n");
      ::close(sidecar_pair[1]);
    });

    GatewayServer gateway(policy_mgr);
    std::uint16_t status_code = 0;
    std::string claude_sse;
    std::thread claude_client([&]() {
      configure_stream_fd_nonblocking_nosigpipe(claude_pair[0]);
      static constexpr std::string_view kClaudeBody = R"({
        "model": "claude-sonnet-4-5",
        "max_tokens": 1024,
        "stream": true,
        "messages": [{"role": "user", "content": "Run tests"}],
        "tools": [{"name": "bash", "input_schema": {"type": "object"}}]
      })";
      const std::string req =
          "POST /agent/claude/v1/messages HTTP/1.1\r\n"
          "Host: 127.0.0.1:3425\r\n"
          "x-api-key: sk-ant-secret\r\n"
          "Connection: close\r\n"
          "Content-Length: " +
          std::to_string(kClaudeBody.size()) + "\r\n\r\n" + std::string(kClaudeBody);
      (void)send_all(claude_pair[0], req);
      claude_sse = read_full_http_response_body(claude_pair[0], &status_code);
      ::close(claude_pair[0]);
    });

    UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return sidecar_pair[0]; });
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(claude_pair[1], pool, sa, ca);
    ::close(claude_pair[1]);

    claude_client.join();
    gemini_web_sidecar.join();

    EXPECT_EQ(status_code, 200);
    EXPECT_TRUE(claude_sse.find("\"type\":\"tool_use\"") != std::string::npos);
    EXPECT_TRUE(claude_sse.find("\"type\":\"input_json_delta\"") != std::string::npos);
    EXPECT_TRUE(claude_sse.find("\"stop_reason\":\"tool_use\"") != std::string::npos);
  }

  // Part B: @confidential code MUST be blocked 400 fail_closed with ZERO sidecar dials!
  {
    int zcode_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, zcode_pair), 0);

    int sidecar_dials = 0;
    GatewayServer gateway(policy_mgr);
    UpstreamPool pool([&](const UpstreamTargetSpec&, int) {
      ++sidecar_dials;
      return -1;
    });

    std::uint16_t status_code = 0;
    std::string err_body;
    std::thread client([&]() {
      configure_stream_fd_nonblocking_nosigpipe(zcode_pair[0]);
      static constexpr std::string_view kConfBody =
          R"({"messages":[{"role":"user","content":"// @confidential\nvoid SecretFormula();"}]})";
      const std::string req =
          "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
          "Host: 127.0.0.1:3425\r\n"
          "Connection: close\r\n"
          "Content-Length: " +
          std::to_string(kConfBody.size()) + "\r\n\r\n" + std::string(kConfBody);
      (void)send_all(zcode_pair[0], req);
      err_body = read_full_http_response_body(zcode_pair[0], &status_code);
      ::close(zcode_pair[0]);
    });

    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(zcode_pair[1], pool, sa, ca);
    ::close(zcode_pair[1]);
    client.join();

    EXPECT_EQ(status_code, 400);
    EXPECT_EQ(sidecar_dials, 0);
    EXPECT_TRUE(err_body.find("confidential_blocked_on_web_sidecar") != std::string::npos);
  }

  // Part C: /healthz enforces loopback Host guard before responding, and sockets carry FD_CLOEXEC!
  {
    int probe_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, probe_pair), 0);
    configure_stream_fd_nonblocking_nosigpipe(probe_pair[0]);
    const int fd_flags = ::fcntl(probe_pair[0], F_GETFD, 0);
    EXPECT_TRUE(fd_flags != -1);
    EXPECT_TRUE((fd_flags & FD_CLOEXEC) != 0);

    GatewayServer gateway(policy_mgr);
    UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return -1; });

    std::uint16_t forbidden_status = 0;
    std::string forbidden_body;
    std::thread bad_host_client([&]() {
      const std::string req =
          "GET /healthz HTTP/1.1\r\n"
          "Host: external-host.invalid:3425\r\n"
          "Connection: close\r\n\r\n";
      (void)send_all(probe_pair[0], req);
      forbidden_body = read_full_http_response_body(probe_pair[0], &forbidden_status);
      ::close(probe_pair[0]);
    });

    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(probe_pair[1], pool, sa, ca);
    ::close(probe_pair[1]);
    bad_host_client.join();

    EXPECT_EQ(forbidden_status, 403);
    EXPECT_TRUE(forbidden_body.find("dns_rebinding_blocked") != std::string::npos);

    int ok_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, ok_pair), 0);
    configure_stream_fd_nonblocking_nosigpipe(ok_pair[0]);
    std::uint16_t ok_status = 0;
    std::string ok_body;
    std::thread good_host_client([&]() {
      const std::string req =
          "GET /healthz HTTP/1.1\r\n"
          "Host: 127.0.0.1:3425\r\n"
          "Connection: close\r\n\r\n";
      (void)send_all(ok_pair[0], req);
      ok_body = read_full_http_response_body(ok_pair[0], &ok_status);
      ::close(ok_pair[0]);
    });

    gateway.serve_client_connection(ok_pair[1], pool, sa, ca);
    ::close(ok_pair[1]);
    good_host_client.join();

    EXPECT_EQ(ok_status, 200);
    EXPECT_TRUE(ok_body.find("\"status\":\"ok\"") != std::string::npos);
  }
}

TEST(GatewayE2ETest,
     SupportsManagedPluginTokenInjectionZCodeTestModelGetModelsAndErrorPassthrough) {
  using namespace lexweir::net;
  using namespace lexweir::policy;

  auto loaded = parse_gateway_policy_yaml(kGeminiWebPolicyYaml, 1);
  ASSERT_TRUE(loaded.ok);
  auto pol = std::make_shared<RuntimeGatewayPolicy>(*loaded.policy);
  pol->upstreams[0].managed_plugin = "gemini-web";
  pol->upstreams[0].upstream_bearer_token = "sk-lexw-sidecar-locked-token";
  RcuGatewayPolicyManager policy_mgr(pol);

  // 1. GET /agent/zcode/v1/models strips ZCode token, injects internal sidecar Bearer token,
  //    and passes non-POST request straight through!
  {
    int sidecar_pair[2]{-1, -1};
    int zcode_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sidecar_pair), 0);
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, zcode_pair), 0);

    std::string sidecar_auth;
    std::string sidecar_path;
    std::thread sidecar([&]() {
      configure_stream_fd_nonblocking_nosigpipe(sidecar_pair[1]);
      HttpRequestParser rp;
      std::array<std::byte, 4096> buf{};
      while (!rp.message_complete()) {
        const auto r = read_some_raw_fd(sidecar_pair[1], buf, 5000);
        if (r.status != StreamIoStatus::kOk) {
          break;
        }
        (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
      }
      sidecar_path = rp.request().target;
      for (const auto& h : rp.request().headers) {
        if (h.name == "Authorization" || h.name == "authorization") {
          sidecar_auth = h.value;
        }
      }
      static constexpr std::string_view kModelsJson =
          "{\"object\":\"list\",\"data\":[{\"id\":\"gemini-4-hydrogen\"},{\"id\":\"gemini-4-carbon\"}]}";
      const std::string resp =
          "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
          "Content-Length: " +
          std::to_string(kModelsJson.size()) + "\r\n\r\n" + std::string(kModelsJson);
      (void)send_all(sidecar_pair[1], resp);
      ::close(sidecar_pair[1]);
    });

    std::uint16_t st = 0;
    std::string body;
    std::thread client([&]() {
      configure_stream_fd_nonblocking_nosigpipe(zcode_pair[0]);
      const std::string req =
          "GET /agent/zcode/v1/models HTTP/1.1\r\n"
          "Host: 127.0.0.1:3425\r\n"
          "Authorization: Bearer sk-zcode-commercial-key\r\n"
          "Connection: close\r\n\r\n";
      (void)send_all(zcode_pair[0], req);
      body = read_full_http_response_body(zcode_pair[0], &st);
      ::close(zcode_pair[0]);
    });

    GatewayServer gateway(policy_mgr);
    UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return sidecar_pair[0]; });
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(zcode_pair[1], pool, sa, ca);
    ::close(zcode_pair[1]);

    client.join();
    sidecar.join();

    EXPECT_EQ(st, 200);
    EXPECT_EQ(sidecar_path, "/v1/models");
    EXPECT_EQ(sidecar_auth, "Bearer sk-lexw-sidecar-locked-token");
    EXPECT_TRUE(body.find("gemini-4-hydrogen") != std::string::npos);
  }

  // 2. ZCode "Test model" / non-streaming (`stream: false`) + multi-part system content array
  //    + non-streaming XML tool call rewriting!
  {
    int sidecar_pair[2]{-1, -1};
    int zcode_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sidecar_pair), 0);
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, zcode_pair), 0);

    bool preserved_array_sys_prompt = false;
    std::thread sidecar([&]() {
      configure_stream_fd_nonblocking_nosigpipe(sidecar_pair[1]);
      HttpRequestParser rp;
      std::array<std::byte, 4096> buf{};
      while (!rp.message_complete()) {
        const auto r = read_some_raw_fd(sidecar_pair[1], buf, 5000);
        if (r.status != StreamIoStatus::kOk) {
          break;
        }
        (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
      }
      preserved_array_sys_prompt =
          (rp.request().body.find("ZCODE_ARRAY_SYSTEM_PROMPT") != std::string::npos);
      const std::string nonce = extract_nonce_tag_from_system_prompt(rp.request().body);
      const std::string json_reply =
          "{\"id\":\"cmpl-nonstream\",\"object\":\"chat.completion\",\"model\":\"gemini-4-hydrogen\","
          "\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"Ready!\\n<lexw_call_" +
          nonce +
          ">{\\\"name\\\":\\\"list_dir\\\",\\\"arguments\\\":{\\\"dir\\\":\\\"src\\\"}}</lexw_call_" +
          nonce + ">\"},\"finish_reason\":\"stop\"}]}";
      const std::string resp =
          "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
          "Content-Length: " +
          std::to_string(json_reply.size()) + "\r\n\r\n" + json_reply;
      (void)send_all(sidecar_pair[1], resp);
      ::close(sidecar_pair[1]);
    });

    std::uint16_t st = 0;
    std::string body;
    std::thread client([&]() {
      configure_stream_fd_nonblocking_nosigpipe(zcode_pair[0]);
      static constexpr std::string_view kNonStreamReq = R"({
        "model": "gemini-4-hydrogen",
        "stream": false,
        "messages": [
          {"role": "system", "content": [{"type": "text", "text": "ZCODE_ARRAY_SYSTEM_PROMPT"}]},
          {"role": "user", "content": "Inspect src"}
        ],
        "tools": [{"type": "function", "function": {"name": "list_dir", "parameters": {"type": "object"}}}]
      })";
      const std::string req =
          "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
          "Host: 127.0.0.1:3425\r\n"
          "Connection: close\r\n"
          "Content-Length: " +
          std::to_string(kNonStreamReq.size()) + "\r\n\r\n" + std::string(kNonStreamReq);
      (void)send_all(zcode_pair[0], req);
      body = read_full_http_response_body(zcode_pair[0], &st);
      ::close(zcode_pair[0]);
    });

    GatewayServer gateway(policy_mgr);
    UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return sidecar_pair[0]; });
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(zcode_pair[1], pool, sa, ca);
    ::close(zcode_pair[1]);

    client.join();
    sidecar.join();

    EXPECT_EQ(st, 200);
    EXPECT_TRUE(preserved_array_sys_prompt);
    EXPECT_TRUE(body.find("\"tool_calls\"") != std::string::npos);
    EXPECT_TRUE(body.find("\"list_dir\"") != std::string::npos);
    EXPECT_TRUE(body.find("\"finish_reason\":\"tool_calls\"") != std::string::npos);
    EXPECT_EQ(gateway.metrics_snapshot().xml_shimmed_tool_calls, 1u);
  }

  // 3. Upstream 429 JSON error passes straight through verbatim without SSE dropping!
  {
    int sidecar_pair[2]{-1, -1};
    int zcode_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sidecar_pair), 0);
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, zcode_pair), 0);

    std::thread sidecar([&]() {
      configure_stream_fd_nonblocking_nosigpipe(sidecar_pair[1]);
      HttpRequestParser rp;
      std::array<std::byte, 4096> buf{};
      while (!rp.message_complete()) {
        const auto r = read_some_raw_fd(sidecar_pair[1], buf, 5000);
        if (r.status != StreamIoStatus::kOk) {
          break;
        }
        (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
      }
      static constexpr std::string_view kErr =
          "{\"error\":{\"code\":\"model_downgraded\",\"message\":\"cooldown\"}}";
      const std::string resp =
          "HTTP/1.1 429 Too Many Requests\r\nContent-Type: application/json\r\n"
          "Connection: close\r\nContent-Length: " +
          std::to_string(kErr.size()) + "\r\n\r\n" + std::string(kErr);
      (void)send_all(sidecar_pair[1], resp);
      ::close(sidecar_pair[1]);
    });

    std::uint16_t st = 0;
    std::string body;
    std::thread client([&]() {
      configure_stream_fd_nonblocking_nosigpipe(zcode_pair[0]);
      static constexpr std::string_view kReq =
          R"({"model":"gemini-4-carbon","stream":true,"messages":[{"role":"user","content":"hi"}]})";
      const std::string req =
          "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
          "Host: 127.0.0.1:3425\r\nConnection: close\r\nContent-Length: " +
          std::to_string(kReq.size()) + "\r\n\r\n" + std::string(kReq);
      (void)send_all(zcode_pair[0], req);
      body = read_full_http_response_body(zcode_pair[0], &st);
      ::close(zcode_pair[0]);
    });

    GatewayServer gateway(policy_mgr);
    UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return sidecar_pair[0]; });
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(zcode_pair[1], pool, sa, ca);
    ::close(zcode_pair[1]);

    client.join();
    sidecar.join();

    EXPECT_EQ(st, 429);
    EXPECT_TRUE(body.find("model_downgraded") != std::string::npos);
  }

  // 4. Uppercase AUTHORIZATION header replacement + Chained Claude Code non-streaming JSON -> tool_use!
  {
    int sidecar_pair[2]{-1, -1};
    int claude_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sidecar_pair), 0);
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, claude_pair), 0);

    int auth_header_count = 0;
    std::string observed_auth;
    std::thread sidecar([&]() {
      configure_stream_fd_nonblocking_nosigpipe(sidecar_pair[1]);
      HttpRequestParser rp;
      std::array<std::byte, 4096> buf{};
      while (!rp.message_complete()) {
        const auto r = read_some_raw_fd(sidecar_pair[1], buf, 5000);
        if (r.status != StreamIoStatus::kOk) {
          break;
        }
        (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
      }
      for (const auto& h : rp.request().headers) {
        if (h.name == "Authorization" || h.name == "AUTHORIZATION" ||
            h.name == "authorization") {
          ++auth_header_count;
          observed_auth = h.value;
        }
      }
      const std::string nonce = extract_nonce_tag_from_system_prompt(rp.request().body);
      const std::string json_reply =
          "{\"id\":\"cmpl-claude-ns\",\"object\":\"chat.completion\",\"model\":\"gemini-4-carbon\","
          "\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"Done\\n<lexw_call_" +
          nonce +
          ">{\\\"name\\\":\\\"bash\\\",\\\"arguments\\\":{\\\"cmd\\\":\\\"ls\\\"}}</lexw_call_" +
          nonce + ">\"},\"finish_reason\":\"stop\"}]}";
      const std::string resp =
          "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
          "Content-Length: " +
          std::to_string(json_reply.size()) + "\r\n\r\n" + json_reply;
      (void)send_all(sidecar_pair[1], resp);
      ::close(sidecar_pair[1]);
    });

    std::uint16_t st = 0;
    std::string body;
    std::thread client([&]() {
      configure_stream_fd_nonblocking_nosigpipe(claude_pair[0]);
      static constexpr std::string_view kClaudeReq = R"({
        "model": "claude-sonnet-4-5",
        "max_tokens": 512,
        "stream": false,
        "messages": [{"role": "user", "content": "Run ls"}],
        "tools": [{"name": "bash", "input_schema": {"type": "object"}}]
      })";
      const std::string req =
          "POST /agent/claude/v1/messages HTTP/1.1\r\n"
          "Host: 127.0.0.1:3425\r\n"
          "AUTHORIZATION: Bearer sk-uppercase-must-not-leak\r\n"
          "Connection: close\r\nContent-Length: " +
          std::to_string(kClaudeReq.size()) + "\r\n\r\n" + std::string(kClaudeReq);
      (void)send_all(claude_pair[0], req);
      body = read_full_http_response_body(claude_pair[0], &st);
      ::close(claude_pair[0]);
    });

    GatewayServer gateway(policy_mgr);
    UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return sidecar_pair[0]; });
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(claude_pair[1], pool, sa, ca);
    ::close(claude_pair[1]);

    client.join();
    sidecar.join();

    EXPECT_EQ(st, 200);
    EXPECT_EQ(auth_header_count, 1);
    EXPECT_EQ(observed_auth, "Bearer sk-lexw-sidecar-locked-token");
    EXPECT_TRUE(body.find("\"type\":\"tool_use\"") != std::string::npos);
    EXPECT_TRUE(body.find("\"stop_reason\":\"tool_use\"") != std::string::npos);
  }
}

TEST(GatewayServerE2e,
     ZCodeReasoningEffortMappingAndThinkingStreamPreservedAcrossNativeAndXmlShim) {
  using namespace lexweir::net;
  using namespace lexweir::policy;

  // 1. Same-protocol OpenAI Chat -> OpenAI Chat (tool_mode: native)
  //    Maps xhigh -> high, appends @think=high suffix, and preserves SSE reasoning_content + usage.
  {
    static constexpr std::string_view kNativePolicy = R"(
listen:
  host: 127.0.0.1
  port: 3425
upstreams:
  - id: ext_web2api_high
    host: 127.0.0.1
    port: 8888
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: native
    trust_tier: web_session_sidecar
    auth_mode: replace
routes:
  - agent: zcode
    default_upstream: ext_web2api_high
    override_model: gemini-3.1-pro
    reasoning_model_suffix: "@think=high"
    reasoning_effort_max: high
)";
    const auto parsed = parse_gateway_policy_yaml(kNativePolicy, 1);
    ASSERT_TRUE(parsed.ok) << parsed.error_message;
    RcuGatewayPolicyManager policy_mgr(parsed.policy);

    int up_pair[2]{-1, -1};
    int cli_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, up_pair), 0);
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, cli_pair), 0);

    std::string captured_up_body;
    std::thread upstream([&]() {
      configure_stream_fd_nonblocking_nosigpipe(up_pair[1]);
      HttpRequestParser rp;
      std::array<std::byte, 4096> buf{};
      while (!rp.message_complete()) {
        const auto r = read_some_raw_fd(up_pair[1], buf, 5000);
        if (r.status != StreamIoStatus::kOk) {
          break;
        }
        (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
      }
      captured_up_body = rp.request().body;
      static constexpr std::string_view kSse =
          "data: {\"id\":\"cmpl_n1\",\"object\":\"chat.completion.chunk\",\"model\":\"gemini-3.1-pro@think=high\",\"choices\":[{\"index\":0,\"delta\":{\"reasoning_content\":\"Deep high-tier thought.\"},\"finish_reason\":null}]}\n\n"
          "data: {\"id\":\"cmpl_n1\",\"object\":\"chat.completion.chunk\",\"model\":\"gemini-3.1-pro@think=high\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Final answer.\"},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":8,\"completion_tokens\":30,\"completion_tokens_details\":{\"reasoning_tokens\":21}}}\n\n"
          "data: [DONE]\n\n";
      const std::string resp =
          "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n" +
          std::string(kSse);
      (void)send_all(up_pair[1], resp);
      ::close(up_pair[1]);
    });

    std::uint16_t st = 0;
    std::string down_body;
    std::thread client([&]() {
      configure_stream_fd_nonblocking_nosigpipe(cli_pair[0]);
      static constexpr std::string_view kReq =
          R"({"model":"gemini-4-neon","reasoning_effort":"xhigh","stream":true,"messages":[{"role":"user","content":"Reason deeply"}]})";
      const std::string http_req =
          "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
          "Host: 127.0.0.1:3425\r\nConnection: close\r\nContent-Length: " +
          std::to_string(kReq.size()) + "\r\n\r\n" + std::string(kReq);
      (void)send_all(cli_pair[0], http_req);
      down_body = read_full_http_response_body(cli_pair[0], &st);
      ::close(cli_pair[0]);
    });

    GatewayServer gateway(policy_mgr);
    UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return up_pair[0]; });
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(cli_pair[1], pool, sa, ca);
    ::close(cli_pair[1]);

    client.join();
    upstream.join();

    EXPECT_EQ(st, 200);
    EXPECT_TRUE(captured_up_body.find("\"model\":\"gemini-3.1-pro@think=high\"") !=
                std::string::npos);
    EXPECT_TRUE(captured_up_body.find("\"reasoning_effort\":\"high\"") !=
                std::string::npos);
    EXPECT_TRUE(down_body.find("\"reasoning_content\":\"Deep high-tier thought.\"") !=
                std::string::npos);
    EXPECT_TRUE(down_body.find("\"reasoning_tokens\":21") != std::string::npos);
  }

  // 2. Same-protocol OpenAI Chat -> OpenAI Chat (tool_mode: xml_shim)
  //    Maps xhigh -> high + reasoning_override_model and preserves reasoning_content + tool_calls + usage.
  {
    static constexpr std::string_view kShimPolicy = R"(
listen:
  host: 127.0.0.1
  port: 3425
upstreams:
  - id: ext_web2api_shim
    host: 127.0.0.1
    port: 8889
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: xml_shim
    trust_tier: web_session_sidecar
    auth_mode: replace
routes:
  - agent: zcode
    default_upstream: ext_web2api_shim
    override_model: gemini-3.1-pro
    reasoning_override_model: gemini-3.1-pro-thinking
    reasoning_effort_max: high
)";
    const auto parsed = parse_gateway_policy_yaml(kShimPolicy, 1);
    ASSERT_TRUE(parsed.ok) << parsed.error_message;
    RcuGatewayPolicyManager policy_mgr(parsed.policy);

    int up_pair[2]{-1, -1};
    int cli_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, up_pair), 0);
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, cli_pair), 0);

    std::string captured_up_body;
    std::thread upstream([&]() {
      configure_stream_fd_nonblocking_nosigpipe(up_pair[1]);
      HttpRequestParser rp;
      std::array<std::byte, 4096> buf{};
      while (!rp.message_complete()) {
        const auto r = read_some_raw_fd(up_pair[1], buf, 5000);
        if (r.status != StreamIoStatus::kOk) {
          break;
        }
        (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
      }
      captured_up_body = rp.request().body;
      const std::string nonce = extract_nonce_tag_from_system_prompt(captured_up_body);
      const std::string sse =
          "data: {\"id\":\"cmpl_s1\",\"object\":\"chat.completion.chunk\",\"model\":\"gemini-3.1-pro-thinking\",\"choices\":[{\"index\":0,\"delta\":{\"reasoning_content\":\"Planning tool call.\",\"content\":\"<lexw_call_" +
          nonce +
          ">{\\\"name\\\":\\\"bash\\\",\\\"arguments\\\":{\\\"command\\\":\\\"git status\\\"}}</lexw_call_" +
          nonce +
          ">\"},\"finish_reason\":null}]}\n\n"
          "data: {\"id\":\"cmpl_s1\",\"object\":\"chat.completion.chunk\",\"model\":\"gemini-3.1-pro-thinking\",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":15,\"completion_tokens\":55,\"completion_tokens_details\":{\"reasoning_tokens\":39}}}\n\n"
          "data: [DONE]\n\n";
      const std::string resp =
          "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n" +
          sse;
      (void)send_all(up_pair[1], resp);
      ::close(up_pair[1]);
    });

    std::uint16_t st = 0;
    std::string down_body;
    std::thread client([&]() {
      configure_stream_fd_nonblocking_nosigpipe(cli_pair[0]);
      static constexpr std::string_view kReq = R"({
        "model":"gemini-4-neon",
        "reasoning_effort":"xhigh",
        "stream":true,
        "messages":[{"role":"user","content":"Check git status"}],
        "tools":[{"type":"function","function":{"name":"bash","parameters":{"type":"object"}}}]
      })";
      const std::string http_req =
          "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
          "Host: 127.0.0.1:3425\r\nConnection: close\r\nContent-Length: " +
          std::to_string(kReq.size()) + "\r\n\r\n" + std::string(kReq);
      (void)send_all(cli_pair[0], http_req);
      down_body = read_full_http_response_body(cli_pair[0], &st);
      ::close(cli_pair[0]);
    });

    GatewayServer gateway(policy_mgr);
    UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return up_pair[0]; });
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(cli_pair[1], pool, sa, ca);
    ::close(cli_pair[1]);

    client.join();
    upstream.join();

    EXPECT_EQ(st, 200);
    EXPECT_TRUE(captured_up_body.find("\"model\":\"gemini-3.1-pro-thinking\"") !=
                std::string::npos);
    EXPECT_TRUE(captured_up_body.find("\"reasoning_effort\":\"high\"") !=
                std::string::npos);
    EXPECT_TRUE(down_body.find("\"reasoning_content\":\"Planning tool call.\"") !=
                std::string::npos);
    EXPECT_TRUE(down_body.find("\"tool_calls\"") != std::string::npos);
    EXPECT_TRUE(down_body.find("\"finish_reason\":\"tool_calls\"") != std::string::npos);
    EXPECT_TRUE(down_body.find("\"reasoning_tokens\":39") != std::string::npos);
    EXPECT_EQ(gateway.metrics_snapshot().xml_shimmed_tool_calls, 1u);
  }
}

TEST(GatewayE2ETest, AllowsConfidentialPayloadWhenAuditOnlyEnabledAndIncrementsAuditMetric) {
  using namespace lexweir::net;
  using namespace lexweir::policy;

  auto loaded = parse_gateway_policy_yaml(kGeminiWebPolicyYaml, 1);
  ASSERT_TRUE(loaded.ok);
  auto pol = std::make_shared<RuntimeGatewayPolicy>(*loaded.policy);
  pol->audit_only = true;
  RcuGatewayPolicyManager policy_mgr(pol);

  int sidecar_pair[2]{-1, -1};
  int zcode_pair[2]{-1, -1};
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sidecar_pair), 0);
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, zcode_pair), 0);

  std::thread sidecar([&]() {
    configure_stream_fd_nonblocking_nosigpipe(sidecar_pair[1]);
    HttpRequestParser rp;
    std::array<std::byte, 4096> buf{};
    while (!rp.message_complete()) {
      const auto r = read_some_raw_fd(sidecar_pair[1], buf, 5000);
      if (r.status != StreamIoStatus::kOk) {
        break;
      }
      (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
    }
    static constexpr std::string_view kOkJson =
        "{\"id\":\"cmpl-audit\",\"object\":\"chat.completion\",\"model\":\"gemini-web\","
        "\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"audited ok\"},\"finish_reason\":\"stop\"}]}";
    const std::string resp =
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
        "Content-Length: " +
        std::to_string(kOkJson.size()) + "\r\n\r\n" + std::string(kOkJson);
    (void)send_all(sidecar_pair[1], resp);
    ::close(sidecar_pair[1]);
  });

  std::uint16_t status_code = 0;
  std::string body;
  std::thread client([&]() {
    configure_stream_fd_nonblocking_nosigpipe(zcode_pair[0]);
    static constexpr std::string_view kConfBody =
        R"({"model":"gemini-web","stream":false,"messages":[{"role":"user","content":"// @confidential\nvoid SecretFormula();"}]})";
    const std::string req =
        "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
        "Host: 127.0.0.1:3425\r\n"
        "Connection: close\r\n"
        "Content-Length: " +
        std::to_string(kConfBody.size()) + "\r\n\r\n" + std::string(kConfBody);
    (void)send_all(zcode_pair[0], req);
    body = read_full_http_response_body(zcode_pair[0], &status_code);
    ::close(zcode_pair[0]);
  });

  GatewayServer gateway(policy_mgr);
  UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return sidecar_pair[0]; });
  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  gateway.serve_client_connection(zcode_pair[1], pool, sa, ca);
  ::close(zcode_pair[1]);

  client.join();
  sidecar.join();

  EXPECT_EQ(status_code, 200);
  EXPECT_TRUE(body.find("audited ok") != std::string::npos);
  EXPECT_EQ(gateway.metrics_snapshot().policy_audited_requests, 1u);
  EXPECT_EQ(gateway.metrics_snapshot().policy_blocked_requests, 0u);
}

TEST(GatewayE2ETest, DecouplesKeepAliveIdleTimeoutFromSlowUpstreamThinkingStream) {
  using namespace lexweir::net;
  using namespace lexweir::policy;

  static constexpr std::string_view kNativePolicyYaml = R"(
listen:
  host: 127.0.0.1
  port: 3425
  workers: 4
upstreams:
  - id: local_gemini_web
    host: 127.0.0.1
    port: 4982
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: native
    trust_tier: web_session_sidecar
    auth_mode: none
routes:
  - agent: zcode
    default_upstream: local_gemini_web
)";

  auto loaded = parse_gateway_policy_yaml(kNativePolicyYaml, 1);
  ASSERT_TRUE(loaded.ok);
  RcuGatewayPolicyManager policy_mgr(loaded.policy);

  int upstream_pair[2]{-1, -1};
  int client_pair[2]{-1, -1};
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, upstream_pair), 0);
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, client_pair), 0);

  std::thread upstream([&]() {
    configure_stream_fd_nonblocking_nosigpipe(upstream_pair[1]);
    HttpRequestParser rp;
    std::array<std::byte, 4096> buf{};
    while (!rp.message_complete()) {
      const auto r = read_some_raw_fd(upstream_pair[1], buf, 5000);
      if (r.status != StreamIoStatus::kOk) {
        break;
      }
      (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
    }
    // Simulate a slow thinking model exceeding keepalive_idle_timeout_ms (80ms)
    // while staying well within io_timeout_ms (2000ms).
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const std::string sse =
        "data: {\"id\":\"cmpl-think\",\"choices\":[{\"delta\":{\"content\":\"slow_thinking_ok\"}}]}\n\n"
        "data: [DONE]\n\n";
    const std::string resp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/event-stream\r\n"
        "Transfer-Encoding: chunked\r\n"
        "Connection: keep-alive\r\n\r\n" +
        chunk_frame(sse) + "0\r\n\r\n";
    (void)send_all(upstream_pair[1], resp);
    ::close(upstream_pair[1]);
  });

  std::uint16_t st = 0;
  std::string body;
  StreamIoStatus eof_status = StreamIoStatus::kTimeout;
  std::int64_t idle_elapsed_ms = -1;
  std::thread client([&]() {
    configure_stream_fd_nonblocking_nosigpipe(client_pair[0]);
    static constexpr std::string_view kReqBody =
        R"({"model":"gemini-4-neon","stream":true,"messages":[{"role":"user","content":"think"}]})";
    const std::string req =
        "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
        "Host: 127.0.0.1:3425\r\n"
        "Connection: keep-alive\r\n"
        "Content-Length: " +
        std::to_string(kReqBody.size()) + "\r\n\r\n" + std::string(kReqBody);
    (void)send_all(client_pair[0], req);
    body = read_full_http_response_body(client_pair[0], &st);

    // Stay idle on the Keep-Alive socket; gateway should reclaim it near keepalive_idle_timeout_ms (80ms).
    const auto idle_start = std::chrono::steady_clock::now();
    std::array<std::byte, 64> eof_buf{};
    eof_status = read_some_raw_fd(client_pair[0], eof_buf, 3000).status;
    idle_elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - idle_start)
                          .count();
    ::close(client_pair[0]);
  });

  GatewayServer gateway(policy_mgr, {}, /*io_timeout_ms=*/2000, /*keepalive_idle_timeout_ms=*/80);
  UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return upstream_pair[0]; });
  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  gateway.serve_client_connection(client_pair[1], pool, sa, ca);
  ::close(client_pair[1]);

  client.join();
  upstream.join();

  EXPECT_EQ(st, 200);
  EXPECT_TRUE(body.find("slow_thinking_ok") != std::string::npos);
  EXPECT_EQ(eof_status, StreamIoStatus::kEof);
  EXPECT_TRUE(idle_elapsed_ms >= 0 && idle_elapsed_ms < 800)
      << "expected idle keep-alive reclaim < 800ms, got " << idle_elapsed_ms << "ms";
}

TEST(GatewayE2ETest, KillSwitchFailsClosed503AcrossAgentsAndResumesCleanly) {
  using namespace lexweir::net;
  using namespace lexweir::policy;

  const auto loaded = parse_gateway_policy_yaml(kGeminiWebPolicyYaml, 1);
  ASSERT_TRUE(loaded.ok);
  RcuGatewayPolicyManager policy_mgr(loaded.policy);
  GatewayServer gateway(policy_mgr);

  int upstream_dials = 0;
  auto run_request = [&](std::string_view path,
                         std::string_view req_body,
                         bool expect_upstream,
                         std::uint16_t& status_out,
                         std::string& resp_body_out) {
    int cli_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, cli_pair), 0);
    int up_pair[2]{-1, -1};
    std::thread upstream;
    if (expect_upstream) {
      ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, up_pair), 0);
      upstream = std::thread([&]() {
        configure_stream_fd_nonblocking_nosigpipe(up_pair[1]);
        HttpRequestParser rp;
        std::array<std::byte, 4096> buf{};
        while (!rp.message_complete()) {
          const auto r = read_some_raw_fd(up_pair[1], buf, 5000);
          if (r.status != StreamIoStatus::kOk) {
            break;
          }
          (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
        }
        static constexpr std::string_view kOkJson =
            R"({"id":"cmpl-ks","object":"chat.completion","choices":[{"index":0,"message":{"role":"assistant","content":"resumed_ok"},"finish_reason":"stop"}]})";
        const std::string resp =
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
            std::to_string(kOkJson.size()) + "\r\n\r\n" + std::string(kOkJson);
        (void)send_all(up_pair[1], resp);
        ::close(up_pair[1]);
      });
    }

    std::thread client([&]() {
      configure_stream_fd_nonblocking_nosigpipe(cli_pair[0]);
      std::string http_req;
      if (req_body.empty()) {
        http_req = "GET " + std::string(path) +
                   " HTTP/1.1\r\nHost: 127.0.0.1:3425\r\nConnection: close\r\n\r\n";
      } else {
        http_req = "POST " + std::string(path) +
                   " HTTP/1.1\r\nHost: 127.0.0.1:3425\r\nConnection: close\r\nContent-Length: " +
                   std::to_string(req_body.size()) + "\r\n\r\n" + std::string(req_body);
      }
      (void)send_all(cli_pair[0], http_req);
      resp_body_out = read_full_http_response_body(cli_pair[0], &status_out);
      ::close(cli_pair[0]);
    });

    UpstreamPool pool([&](const UpstreamTargetSpec&, int) {
      ++upstream_dials;
      return up_pair[0];
    });
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(cli_pair[1], pool, sa, ca);
    ::close(cli_pair[1]);

    client.join();
    if (upstream.joinable()) {
      upstream.join();
    }
  };

  // 1. Activate lock-free Kill Switch: /agent/zcode and /agent/claude MUST return 503 gateway_killed with 0 dials
  EXPECT_FALSE(gateway.is_kill_switch_active());
  gateway.set_kill_switch(true);
  EXPECT_TRUE(gateway.is_kill_switch_active());

  std::uint16_t st = 0;
  std::string body;
  run_request("/agent/zcode/v1/chat/completions",
              R"({"model":"gemini","messages":[{"role":"user","content":"hi"}]})",
              /*expect_upstream=*/false, st, body);
  EXPECT_EQ(st, 503);
  EXPECT_TRUE(body.find("gateway_killed") != std::string::npos);

  run_request("/agent/claude/v1/messages",
              R"({"model":"claude","max_tokens":16,"messages":[{"role":"user","content":"hi"}]})",
              /*expect_upstream=*/false, st, body);
  EXPECT_EQ(st, 503);
  EXPECT_TRUE(body.find("gateway_killed") != std::string::npos);
  EXPECT_EQ(upstream_dials, 0);
  EXPECT_EQ(gateway.metrics_snapshot().kill_switch_rejected_requests, 2u);

  // /healthz remains reachable and reports kill_switch:true and policy_rev:1
  run_request("/healthz", "", /*expect_upstream=*/false, st, body);
  EXPECT_EQ(st, 200);
  EXPECT_TRUE(body.find("\"kill_switch\":true") != std::string::npos);
  EXPECT_TRUE(body.find("\"policy_rev\":1") != std::string::npos);

  // 2. Disable Kill Switch: traffic resumes seamlessly without restart
  gateway.set_kill_switch(false);
  EXPECT_FALSE(gateway.is_kill_switch_active());
  run_request("/agent/zcode/v1/chat/completions",
              R"({"model":"gemini","stream":false,"messages":[{"role":"user","content":"hi"}]})",
              /*expect_upstream=*/true, st, body);
  EXPECT_EQ(st, 200);
  EXPECT_EQ(upstream_dials, 1);
  EXPECT_TRUE(body.find("resumed_ok") != std::string::npos);
}

TEST(GatewayE2ETest, FailsOverWithinSameTierOn429AndBlocksCrossTierDowngradeForConfidential) {
  using namespace lexweir::net;
  using namespace lexweir::policy;

  static constexpr std::string_view kPooledPolicyYaml = R"(
no_cross_tier_failover: true
listen:
  host: 127.0.0.1
  port: 3425
  workers: 1
upstreams:
  - id: zdr_a
    host: 127.0.0.1
    port: 9101
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: native
    trust_tier: enterprise_zdr
    weight: 2
    cooldown_sec: 60

  - id: zdr_b
    host: 127.0.0.1
    port: 9102
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: native
    trust_tier: enterprise_zdr
    weight: 1
    cooldown_sec: 60

  - id: web_sidecar
    host: 127.0.0.1
    port: 4982
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: native
    trust_tier: web_session_sidecar
    auth_mode: passthrough
    weight: 1
    cooldown_sec: 60

routes:
  - agent: zcode
    default_upstream: zdr_a
    allowed_tiers: [enterprise_zdr, web_session_sidecar]
    confidential_min_tier: enterprise_zdr
)";

  const auto loaded = parse_gateway_policy_yaml(kPooledPolicyYaml, 1);
  ASSERT_TRUE(loaded.ok) << loaded.error_message;
  EXPECT_EQ(loaded.policy->find_upstream_by_id("web_sidecar")->auth_mode,
            UpstreamAuthMode::kReplace);

  RcuGatewayPolicyManager policy_mgr(loaded.policy);
  GatewayServer gateway(policy_mgr);

  std::vector<std::uint16_t> dialed_ports;

  auto run_tx = [&](std::string_view body_payload,
                    std::uint16_t upstream_status_to_emit,
                    std::string_view upstream_json_body,
                    std::string_view extra_resp_headers,
                    bool expect_dial,
                    std::uint16_t& status_out,
                    std::string& resp_out) {
    int cli_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, cli_pair), 0);
    int up_pair[2]{-1, -1};
    std::thread upstream;
    if (expect_dial) {
      ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, up_pair), 0);
      upstream = std::thread([&]() {
        configure_stream_fd_nonblocking_nosigpipe(up_pair[1]);
        HttpRequestParser rp;
        std::array<std::byte, 4096> buf{};
        while (!rp.message_complete()) {
          const auto r = read_some_raw_fd(up_pair[1], buf, 5000);
          if (r.status != StreamIoStatus::kOk) {
            break;
          }
          (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
        }
        const std::string status_line =
            (upstream_status_to_emit == 429) ? "HTTP/1.1 429 Too Many Requests\r\n"
                                             : "HTTP/1.1 200 OK\r\n";
        const std::string resp =
            status_line + std::string(extra_resp_headers) +
            "Content-Type: application/json\r\nConnection: close\r\nContent-Length: " +
            std::to_string(upstream_json_body.size()) + "\r\n\r\n" +
            std::string(upstream_json_body);
        (void)send_all(up_pair[1], resp);
        ::close(up_pair[1]);
      });
    }

    std::thread client([&]() {
      configure_stream_fd_nonblocking_nosigpipe(cli_pair[0]);
      const std::string req =
          "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
          "Host: 127.0.0.1:3425\r\n"
          "Connection: close\r\n"
          "Content-Length: " +
          std::to_string(body_payload.size()) + "\r\n\r\n" +
          std::string(body_payload);
      (void)send_all(cli_pair[0], req);
      resp_out = read_full_http_response_body(cli_pair[0], &status_out);
      ::close(cli_pair[0]);
    });

    UpstreamPool pool([&](const UpstreamTargetSpec& spec, int) {
      dialed_ports.push_back(spec.port);
      return up_pair[0];
    });
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(cli_pair[1], pool, sa, ca);
    ::close(cli_pair[1]);

    client.join();
    if (upstream.joinable()) {
      upstream.join();
    }
  };

  static constexpr std::string_view kConfReq =
      R"({"model":"corp-pro","stream":false,"messages":[{"role":"user","content":"// @confidential\nvoid VaultKey();"}]})";
  static constexpr std::string_view kNormalReq =
      R"({"model":"corp-pro","stream":false,"messages":[{"role":"user","content":"hello world"}]})";

  std::uint16_t st = 0;
  std::string body;

  // 1. Primary zdr_a (port 9101) returns HTTP 429 with Retry-After: 5 -> enters ~5s cooldown (prefers Retry-After over 60s)
  const std::int64_t before_429_ms = GatewayServer::current_steady_ms();
  run_tx(kConfReq, 429, R"({"error":"rate_limited"})", "Retry-After: 5\r\n", true, st, body);
  EXPECT_EQ(st, 429);
  ASSERT_EQ(dialed_ports.size(), 1u);
  EXPECT_EQ(dialed_ports[0], 9101);
  const std::int64_t zdr_a_until = gateway.upstream_cooldown_until_ms("zdr_a");
  EXPECT_TRUE(zdr_a_until >= before_429_ms + 4000);
  EXPECT_TRUE(zdr_a_until <= before_429_ms + 15000);

  // 2. Next @confidential request automatically switches within Tier 1 to zdr_b (port 9102)
  run_tx(kConfReq, 200,
         R"({"id":"zdr_b_ok","choices":[{"message":{"content":"served_by_zdr_b"}}]})",
         "", true, st, body);
  EXPECT_EQ(st, 200);
  EXPECT_TRUE(body.find("served_by_zdr_b") != std::string::npos);
  ASSERT_EQ(dialed_ports.size(), 2u);
  EXPECT_EQ(dialed_ports[1], 9102);
  EXPECT_EQ(gateway.metrics_snapshot().failover_requests, 1u);

  // 3. zdr_b (port 9102) also triggers 429 -> all Tier 1 accounts now cooling down
  run_tx(kNormalReq, 429, R"({"error":"rate_limited_b"})", "", true, st, body);
  EXPECT_EQ(st, 429);
  ASSERT_EQ(dialed_ports.size(), 3u);
  EXPECT_EQ(dialed_ports[2], 9102);

  // 4. All Tier 1 peers cooling down: @confidential request MUST NOT return 400 confidential_*
  //    and MUST NEVER dial Tier 3 web_sidecar (4982)—routes back to Tier 1 primary zdr_a (9101)
  //    and passes upstream 429 through verbatim!
  run_tx(kConfReq, 429, R"({"error":"still_rate_limited"})", "", true, st, body);
  EXPECT_EQ(st, 429);
  EXPECT_TRUE(body.find("confidential_blocked") == std::string::npos);
  ASSERT_EQ(dialed_ports.size(), 4u);
  EXPECT_EQ(dialed_ports[3], 9101);

  // 5. Non-confidential request ALSO refuses Tier 3 web_sidecar (4982) under no_cross_tier_failover=true,
  //    routing back to primary zdr_a (9101) for transparent 429 passthrough!
  run_tx(kNormalReq, 429, R"({"error":"still_rate_limited_norm"})", "", true, st, body);
  EXPECT_EQ(st, 429);
  ASSERT_EQ(dialed_ports.size(), 5u);
  EXPECT_EQ(dialed_ports[4], 9101);
}

TEST(GatewayE2ETest, SingleUpstream429DoesNotCircuitBreakAndNextRequestDialsUpstream) {
  using namespace lexweir::net;
  using namespace lexweir::policy;

  static constexpr std::string_view kSingleUpstreamPolicyYaml = R"(
no_cross_tier_failover: true
listen:
  host: 127.0.0.1
  port: 3425
  workers: 1
upstreams:
  - id: solo_zdr
    host: 127.0.0.1
    port: 9201
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: native
    trust_tier: enterprise_zdr
    weight: 1
    cooldown_sec: 60

  - id: solo_paid
    host: 127.0.0.1
    port: 9202
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: native
    trust_tier: personal_paid
    weight: 1
    cooldown_sec: 60

routes:
  - agent: zcode
    default_upstream: solo_zdr
    confidential_min_tier: enterprise_zdr
  - agent: codex
    default_upstream: solo_paid
    confidential_min_tier: enterprise_zdr
)";

  const auto loaded = parse_gateway_policy_yaml(kSingleUpstreamPolicyYaml, 1);
  ASSERT_TRUE(loaded.ok) << loaded.error_message;
  RcuGatewayPolicyManager policy_mgr(loaded.policy);
  GatewayServer gateway(policy_mgr);

  std::vector<std::uint16_t> dialed_ports;

  auto run_req = [&](std::string_view path,
                     std::string_view body_payload,
                     std::uint16_t upstream_status,
                     std::string_view upstream_body,
                     bool expect_dial,
                     std::uint16_t& status_out,
                     std::string& resp_out) {
    int cli_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, cli_pair), 0);
    int up_pair[2]{-1, -1};
    std::thread upstream;
    if (expect_dial) {
      ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, up_pair), 0);
      upstream = std::thread([&]() {
        configure_stream_fd_nonblocking_nosigpipe(up_pair[1]);
        HttpRequestParser rp;
        std::array<std::byte, 4096> buf{};
        while (!rp.message_complete()) {
          const auto r = read_some_raw_fd(up_pair[1], buf, 5000);
          if (r.status != StreamIoStatus::kOk) {
            break;
          }
          (void)rp.feed(std::span<const std::byte>(buf.data(), r.bytes_transferred));
        }
        const std::string status_line =
            (upstream_status == 429) ? "HTTP/1.1 429 Too Many Requests\r\n"
                                     : "HTTP/1.1 200 OK\r\n";
        const std::string resp =
            status_line +
            "Content-Type: application/json\r\nConnection: close\r\nContent-Length: " +
            std::to_string(upstream_body.size()) + "\r\n\r\n" +
            std::string(upstream_body);
        (void)send_all(up_pair[1], resp);
        ::close(up_pair[1]);
      });
    }

    std::thread client([&]() {
      configure_stream_fd_nonblocking_nosigpipe(cli_pair[0]);
      const std::string req =
          "POST " + std::string(path) +
          " HTTP/1.1\r\nHost: 127.0.0.1:3425\r\nConnection: close\r\nContent-Length: " +
          std::to_string(body_payload.size()) + "\r\n\r\n" +
          std::string(body_payload);
      (void)send_all(cli_pair[0], req);
      resp_out = read_full_http_response_body(cli_pair[0], &status_out);
      ::close(cli_pair[0]);
    });

    UpstreamPool pool([&](const UpstreamTargetSpec& spec, int) {
      dialed_ports.push_back(spec.port);
      return up_pair[0];
    });
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(cli_pair[1], pool, sa, ca);
    ::close(cli_pair[1]);

    client.join();
    if (upstream.joinable()) {
      upstream.join();
    }
  };

  static constexpr std::string_view kConfReq =
      R"({"model":"corp-pro","stream":false,"messages":[{"role":"user","content":"// @confidential\nvoid SoloSecret();"}]})";

  std::uint16_t st = 0;
  std::string body;

  // 1. Single Tier-1 upstream returns 429: MUST pass 429 verbatim AND MUST NOT enter 60s cooldown!
  run_req("/agent/zcode/v1/chat/completions", kConfReq, 429,
          R"({"error":"solo_rate_limited"})", true, st, body);
  EXPECT_EQ(st, 429);
  ASSERT_EQ(dialed_ports.size(), 1u);
  EXPECT_EQ(dialed_ports[0], 9201);
  EXPECT_EQ(gateway.upstream_cooldown_until_ms("solo_zdr"), 0);

  // 2. Immediate next @confidential request MUST dial solo_zdr (9201) and succeed (never 503 or 400)!
  run_req("/agent/zcode/v1/chat/completions", kConfReq, 200,
          R"({"id":"solo_ok","choices":[{"message":{"content":"solo_recovered"}}]})",
          true, st, body);
  EXPECT_EQ(st, 200);
  EXPECT_TRUE(body.find("solo_recovered") != std::string::npos);
  ASSERT_EQ(dialed_ports.size(), 2u);
  EXPECT_EQ(dialed_ports[1], 9201);

  // 3. Genuine Tier insufficiency: @confidential targeting Tier 2 personal_paid (solo_paid)
  //    MUST still fail closed with 400 confidential_blocked_cross_tier and zero dials!
  run_req("/agent/codex/v1/chat/completions", kConfReq, 200, "{}", false, st, body);
  EXPECT_EQ(st, 400);
  EXPECT_TRUE(body.find("confidential_blocked_cross_tier") != std::string::npos);
  EXPECT_EQ(dialed_ports.size(), 2u);
}

TEST(GatewayE2ETest,
     RedactedTraceCollectionCapturesRouteModelUsageBreakdownAndSubMsOverhead) {
  using namespace lexweir::net;
  using namespace lexweir::policy;

  static constexpr std::string_view kTracePolicyYaml = R"(
listen:
  host: 127.0.0.1
  port: 3425
  workers: 1
no_cross_tier_failover: true
upstreams:
  - id: sidecar_think
    host: 127.0.0.1
    port: 9301
    tls: false
    base_path_prefix: /v1
    protocol: openai_chat
    tool_mode: native
    trust_tier: web_session_sidecar
    auth_mode: replace
routes:
  - agent: zcode
    default_upstream: sidecar_think
    override_model: gemini-2.5-pro
    reasoning_model_suffix: "@think=high"
    reasoning_effort_max: high
)";

  const auto loaded = parse_gateway_policy_yaml(kTracePolicyYaml, 3);
  ASSERT_TRUE(loaded.ok) << loaded.error_message;
  RcuGatewayPolicyManager policy_mgr(loaded.policy);
  GatewayServer gateway(policy_mgr);
  gateway.set_trace_emission_enabled(true);

  // 1. Proxied ZCode request with model+effort rewrite, stripped auth, delayed SSE with usage,
  //    and sensitive query param redaction.
  {
    int up_pair[2]{-1, -1};
    int cli_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, up_pair), 0);
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, cli_pair), 0);

    std::thread upstream([&]() {
      configure_stream_fd_nonblocking_nosigpipe(up_pair[1]);
      HttpRequestParser rp;
      std::array<std::byte, 4096> buf{};
      while (!rp.message_complete()) {
        const auto rd = read_some_raw_fd(up_pair[1], buf, 5000);
        if (rd.status != StreamIoStatus::kOk) {
          break;
        }
        (void)rp.feed(std::span<const std::byte>(buf.data(), rd.bytes_transferred));
      }
      // Simulate upstream model thinking TTFT delay (45ms) so we can verify
      // gateway_overhead_us excludes upstream wait!
      std::this_thread::sleep_for(std::chrono::milliseconds(45));
      const std::string sse1 =
          "data: {\"id\":\"cmpl_1\",\"choices\":[{\"delta\":{\"content\":\"ok\"}}],\"usage\":null}\n\n";
      const std::string sse2 =
          "data: {\"id\":\"cmpl_1\",\"choices\":[],\"usage\":{\"prompt_tokens\":1200,\"completion_tokens\":300,\"total_tokens\":1500,\"prompt_tokens_details\":{\"cached_tokens\":200},\"completion_tokens_details\":{\"reasoning_tokens\":80}}}\n\ndata: [DONE]\n\n";
      const std::string head =
          "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
          "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
      (void)send_all(up_pair[1], head);
      (void)send_all(up_pair[1], chunk_frame(sse1));
      // Split usage chunk in the middle of "usage" to verify split-safe zero-heap sniffer!
      (void)send_all(up_pair[1], chunk_frame(sse2.substr(0, 41)));
      (void)send_all(up_pair[1], chunk_frame(sse2.substr(41)));
      (void)send_all(up_pair[1], "0\r\n\r\n");
      ::close(up_pair[1]);
    });

    const std::string req_body =
        R"({"model":"gpt-4o","reasoning_effort":"xhigh","stream":true,"tools":[{"type":"function","function":{"name":"read_file","parameters":{"type":"object"}}}],"messages":[{"role":"system","content":"You are a coding assistant."},{"role":"user","content":"First turn question"},{"role":"assistant","content":"First turn answer"},{"role":"user","content":"Current turn prompt"}]})";

    std::uint16_t status = 0;
    std::string resp_body;
    std::thread client([&]() {
      const std::string raw_req =
          "POST /agent/zcode/v1/chat/completions?alt=sse&key=AIzaSySecretCanary12345678 HTTP/1.1\r\n"
          "Host: 127.0.0.1:3425\r\n"
          "Authorization: Bearer sk-ant-client-secret-999999\r\n"
          "x-api-key: sk-live-extra-secret-888888\r\n"
          "Content-Type: application/json\r\n"
          "Connection: close\r\n"
          "Content-Length: " +
          std::to_string(req_body.size()) + "\r\n\r\n" + req_body;
      (void)send_all(cli_pair[0], raw_req);
      resp_body = read_full_http_response_body(cli_pair[0], &status);
      ::close(cli_pair[0]);
    });

    UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return up_pair[0]; });
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(cli_pair[1], pool, sa, ca);
    ::close(cli_pair[1]);
    client.join();
    upstream.join();
    EXPECT_EQ(status, 200);
  }

  RedactedTraceEvent ev1{};
  ASSERT_TRUE(gateway.pop_trace_event(ev1));
  EXPECT_EQ(ev1.seq, 1u);
  EXPECT_EQ(ev1.policy_rev, 3u);
  EXPECT_TRUE(ev1.allowed);
  EXPECT_EQ(ev1.agent, AgentId::kZCode);
  EXPECT_EQ(ev1.ingress_proto, WireProto::kOpenAiChat);
  EXPECT_EQ(ev1.egress_proto, WireProto::kOpenAiChat);
  EXPECT_EQ(ev1.trust_tier, UpstreamTrustTier::kWebSessionSidecar);
  EXPECT_EQ(ev1.effective_auth_mode, UpstreamAuthMode::kReplace);
  EXPECT_TRUE(ev1.strip_client_credentials);
  EXPECT_TRUE((ev1.stripped_headers_mask & kStrippedHeaderAuthorization) != 0u);
  EXPECT_TRUE((ev1.stripped_headers_mask & kStrippedHeaderXApiKey) != 0u);
  EXPECT_EQ(std::string(ev1.upstream_id.data()), "sidecar_think");
  EXPECT_EQ(std::string(ev1.model_in.data()), "gpt-4o");
  EXPECT_EQ(std::string(ev1.model_out.data()), "gemini-2.5-pro@think=high");
  EXPECT_EQ(std::string(ev1.effort_in.data()), "xhigh");
  EXPECT_EQ(std::string(ev1.effort_out.data()), "high");
  EXPECT_FALSE(ev1.synthetic_self_test);
  EXPECT_EQ(ev1.confidential_rule_kind, ConfidentialRuleKind::kNone);
  EXPECT_EQ(ev1.prompt_tokens, 1200u);
  EXPECT_EQ(ev1.completion_tokens, 300u);
  EXPECT_EQ(ev1.reasoning_tokens, 80u);
  EXPECT_EQ(ev1.cache_read_tokens, 200u);
  EXPECT_EQ(ev1.total_tokens, 1500u);
  EXPECT_TRUE(ev1.system_bytes > 0u);
  EXPECT_TRUE(ev1.tools_bytes > 0u);
  EXPECT_TRUE(ev1.history_bytes > 0u);
  EXPECT_TRUE(ev1.current_turn_bytes > 0u);
  EXPECT_TRUE(ev1.ttft_ms >= 35u) << "ttft_ms=" << ev1.ttft_ms;
  EXPECT_TRUE(ev1.total_ms >= 35u) << "total_ms=" << ev1.total_ms;
  // Gateway overhead MUST exclude the 45ms upstream sleep!
  EXPECT_TRUE(ev1.gateway_overhead_us < 35000u)
      << "gateway_overhead_us should exclude 45ms upstream sleep, got "
      << ev1.gateway_overhead_us;
  const std::string fwd(ev1.forwarded_target.data());
  EXPECT_TRUE(fwd.find("alt=sse") != std::string::npos) << fwd;
  EXPECT_TRUE(fwd.find("key=[REDACTED]") != std::string::npos) << fwd;
  EXPECT_TRUE(fwd.find("AIzaSySecretCanary") == std::string::npos) << fwd;

  // 2. Confidential blocked synthetic self-test request -> fail_closed trace captured.
  {
    int cli_pair[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, cli_pair), 0);
    const std::string conf_body =
        R"({"model":"gpt-4o","messages":[{"role":"user","content":"// @confidential\nsecret_formula();"}]})";
    std::uint16_t status = 0;
    std::thread client([&]() {
      const std::string raw_req =
          "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
          "Host: 127.0.0.1:3425\r\n"
          "X-LexWeir-Synthetic: true\r\n"
          "Content-Type: application/json\r\n"
          "Connection: close\r\n"
          "Content-Length: " +
          std::to_string(conf_body.size()) + "\r\n\r\n" + conf_body;
      (void)send_all(cli_pair[0], raw_req);
      (void)read_full_http_response_body(cli_pair[0], &status);
      ::close(cli_pair[0]);
    });
    UpstreamPool pool([](const UpstreamTargetSpec&, int) { return -1; });
    lexweir::core::SessionArena sa;
    lexweir::core::ChunkArena ca;
    gateway.serve_client_connection(cli_pair[1], pool, sa, ca);
    ::close(cli_pair[1]);
    client.join();
    EXPECT_EQ(status, 400);
  }

  RedactedTraceEvent ev2{};
  ASSERT_TRUE(gateway.pop_trace_event(ev2));
  EXPECT_EQ(ev2.seq, 2u);
  EXPECT_FALSE(ev2.allowed);
  EXPECT_EQ(ev2.reject_http_status, 400u);
  EXPECT_EQ(std::string(ev2.reject_code.data()), "confidential_blocked_on_web_sidecar");
  EXPECT_EQ(ev2.confidential_rule_kind, ConfidentialRuleKind::kConfidentialCommentTag);
  EXPECT_TRUE(ev2.synthetic_self_test);
}

TEST(GatewayE2ETest,
     LockFreeTraceQueueOverflowNeverBlocksForwardingAndCountsDrops) {
  using namespace lexweir::net;
  using namespace lexweir::policy;

  static constexpr std::string_view kYaml = R"(
listen:
  host: 127.0.0.1
  port: 3425
  workers: 1
upstreams:
  - id: fast_local
    host: 127.0.0.1
    port: 9302
    tls: false
    protocol: openai_chat
    trust_tier: local_private
    auth_mode: none
routes:
  - agent: zcode
    default_upstream: fast_local
)";
  const auto loaded = parse_gateway_policy_yaml(kYaml, 1);
  ASSERT_TRUE(loaded.ok);
  RcuGatewayPolicyManager policy_mgr(loaded.policy);

  // Small 4-slot lock-free ring with NO consumer draining -> forces overflow under concurrency!
  GatewayServer gateway(policy_mgr, {}, 5000, 5000, /*trace_queue_capacity=*/4);
  gateway.set_trace_emission_enabled(true);

  constexpr int kThreads = 4;
  constexpr int kReqsPerThread = 8;
  constexpr int kTotalReqs = kThreads * kReqsPerThread;
  std::atomic<int> ok_count{0};

  std::vector<std::thread> workers;
  workers.reserve(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    workers.emplace_back([&]() {
      lexweir::core::SessionArena sa;
      lexweir::core::ChunkArena ca;
      for (int i = 0; i < kReqsPerThread; ++i) {
        int up_pair[2]{-1, -1};
        int cli_pair[2]{-1, -1};
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, up_pair) != 0 ||
            ::socketpair(AF_UNIX, SOCK_STREAM, 0, cli_pair) != 0) {
          return;
        }
        std::thread upstream([fd = up_pair[1]]() {
          configure_stream_fd_nonblocking_nosigpipe(fd);
          HttpRequestParser rp;
          std::array<std::byte, 2048> buf{};
          while (!rp.message_complete()) {
            const auto rd = read_some_raw_fd(fd, buf, 5000);
            if (rd.status != StreamIoStatus::kOk) {
              break;
            }
            (void)rp.feed(std::span<const std::byte>(buf.data(), rd.bytes_transferred));
          }
          static constexpr std::string_view kBody =
              R"({"id":"ok","choices":[{"message":{"content":"hi"}}],"usage":{"prompt_tokens":10,"completion_tokens":5,"total_tokens":15}})";
          const std::string resp =
              "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
              "Content-Length: " +
              std::to_string(kBody.size()) + "\r\n\r\n" + std::string(kBody);
          (void)send_all(fd, resp);
          ::close(fd);
        });
        std::uint16_t status = 0;
        std::thread client([fd = cli_pair[0], &status]() {
          static constexpr std::string_view kReqBody =
              R"({"model":"local-coder","messages":[{"role":"user","content":"ping"}]})";
          const std::string req =
              "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\nHost: 127.0.0.1:3425\r\n"
              "Content-Type: application/json\r\nConnection: close\r\nContent-Length: " +
              std::to_string(kReqBody.size()) + "\r\n\r\n" + std::string(kReqBody);
          (void)send_all(fd, req);
          (void)read_full_http_response_body(fd, &status);
          ::close(fd);
        });
        UpstreamPool pool([fd = up_pair[0]](const UpstreamTargetSpec&, int) { return fd; });
        gateway.serve_client_connection(cli_pair[1], pool, sa, ca);
        ::close(cli_pair[1]);
        client.join();
        upstream.join();
        if (status == 200) {
          ok_count.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
  }
  for (auto& w : workers) {
    w.join();
  }

  // Every single request must succeed with 0 blocking, while dropped_trace_count == 32 - 4 = 28!
  EXPECT_EQ(ok_count.load(), kTotalReqs);
  EXPECT_EQ(gateway.dropped_trace_count(), static_cast<std::uint64_t>(kTotalReqs - 4));
  EXPECT_EQ(gateway.metrics_snapshot().dropped_trace_count,
            static_cast<std::uint64_t>(kTotalReqs - 4));

  int popped = 0;
  RedactedTraceEvent ev{};
  while (gateway.pop_trace_event(ev)) {
    ++popped;
    EXPECT_EQ(ev.http_status, 200u);
    EXPECT_EQ(ev.total_tokens, 15u);
  }
  EXPECT_EQ(popped, 4);
}

TEST(GatewayE2ETest,
     RedactionAndSlimmingBridgeToSpscCapturesVaultRestorerWipeAndSlimming) {
  using namespace lexweir::net;
  using namespace lexweir::policy;

  static constexpr std::string_view kYaml = R"(
listen:
  host: 127.0.0.1
  port: 3425
  workers: 1
upstreams:
  - id: paid_openai
    host: 127.0.0.1
    port: 9305
    tls: false
    protocol: openai_chat
    trust_tier: personal_paid
    auth_mode: passthrough
routes:
  - agent: zcode
    default_upstream: paid_openai
)";
  const auto loaded = parse_gateway_policy_yaml(kYaml, 7);
  ASSERT_TRUE(loaded.ok) << loaded.error_message;
  RcuGatewayPolicyManager policy_mgr(loaded.policy);

  GatewayServer gateway(policy_mgr);
  gateway.set_trace_emission_enabled(true);
  gateway.set_redaction_bridge_config(
      RedactionBridgeConfig{.enable_secret_vault = true,
                            .enable_log_compactor = true,
                            .enable_ast_folding = false});

  static constexpr std::string_view kApiCanary =
      "sk-live-R9xK4mP2qW7nV5bC8zL3jH6fD1tY0gA4eS";
  static constexpr std::string_view kDbPassCanary =
      "P9xK4mQ2wZ7nV5bR8cL3jH6f";

  // Build >4KB repetitive compiler log so LogCompactor triggers cleanly alongside SecretVault.
  std::string big_log = "[INFO] Build started\n";
  for (int i = 0; i < 120; ++i) {
    big_log.append("[INFO] Compiling object unit_");
    big_log.append(std::to_string(i));
    big_log.append(" with default optimization flags -O2 -Wall -Wextra\n");
  }
  big_log.append("error: undefined reference to `billing_sign`\n");
  big_log.append("API_KEY=");
  big_log.append(kApiCanary);
  big_log.append(" DB=postgres://svc:");
  big_log.append(kDbPassCanary);
  big_log.append("@db.internal:5432/prod\n");

  std::string escaped_log;
  escaped_log.reserve(big_log.size() + 256);
  for (char ch : big_log) {
    if (ch == '\n') {
      escaped_log.append("\\n");
    } else if (ch == '"') {
      escaped_log.append("\\\"");
    } else if (ch == '\\') {
      escaped_log.append("\\\\");
    } else {
      escaped_log.push_back(ch);
    }
  }
  const std::string req_body =
      std::string(R"({"model":"gpt-4o","stream":true,"messages":[{"role":"user","content":")") +
      escaped_log + R"("}]})";

  int up_pair[2]{-1, -1};
  int cli_pair[2]{-1, -1};
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, up_pair), 0);
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, cli_pair), 0);

  std::string upstream_received_body;
  std::thread upstream([&]() {
    configure_stream_fd_nonblocking_nosigpipe(up_pair[1]);
    HttpRequestParser rp;
    std::array<std::byte, 8192> buf{};
    while (!rp.message_complete()) {
      const auto rd = read_some_raw_fd(up_pair[1], buf, 5000);
      if (rd.status != StreamIoStatus::kOk) {
        break;
      }
      (void)rp.feed(std::span<const std::byte>(buf.data(), rd.bytes_transferred));
    }
    upstream_received_body = rp.request().body;

    // Echo placeholders split across chunks on BOTH OpenAI delta.content and
    // delta.tool_calls[].function.arguments channels!
    const std::string sse =
        "data: {\"id\":\"cmpl_x\",\"object\":\"chat.completion.chunk\",\"model\":\"gpt-4o\","
        "\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Use __LEXW_SEC_0001_ and __LEXW_SEC_0002_\"},\"finish_reason\":null}]}\n\n"
        "data: {\"id\":\"cmpl_x\",\"object\":\"chat.completion.chunk\",\"model\":\"gpt-4o\","
        "\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"{\\\"key\\\":\\\"__LEXW_SEC_0001_\\\"}\"}}]},\"finish_reason\":null}]}\n\n"
        "data: [DONE]\n\n";

    const std::string head =
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
        "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
    (void)send_all(up_pair[1], head);
    // Split in 11-byte slices to force HoldBackRestorer cross-chunk placeholder holding!
    for (std::size_t off = 0; off < sse.size(); off += 11) {
      const std::size_t len = std::min<std::size_t>(11, sse.size() - off);
      (void)send_all(up_pair[1], chunk_frame(sse.substr(off, len)));
    }
    (void)send_all(up_pair[1], "0\r\n\r\n");
    ::close(up_pair[1]);
  });

  std::uint16_t status = 0;
  std::string client_resp_body;
  std::thread client([&]() {
    const std::string raw_req =
        "POST /agent/zcode/v1/chat/completions HTTP/1.1\r\n"
        "Host: 127.0.0.1:3425\r\n"
        "Content-Type: application/json\r\n"
        "Connection: close\r\n"
        "Content-Length: " +
        std::to_string(req_body.size()) + "\r\n\r\n" + req_body;
    (void)send_all(cli_pair[0], raw_req);
    client_resp_body = read_full_http_response_body(cli_pair[0], &status);
    ::close(cli_pair[0]);
  });

  UpstreamPool pool([&](const UpstreamTargetSpec&, int) { return up_pair[0]; });
  lexweir::core::SessionArena sa;
  lexweir::core::ChunkArena ca;
  gateway.serve_client_connection_spsc(cli_pair[1], pool, sa, ca);
  ::close(cli_pair[1]);
  client.join();
  upstream.join();

  EXPECT_EQ(status, 200u);
  // Upstream MUST NOT see plaintext secrets; only placeholders + compacted log!
  EXPECT_TRUE(upstream_received_body.find(kApiCanary) == std::string::npos);
  EXPECT_TRUE(upstream_received_body.find(kDbPassCanary) == std::string::npos);
  EXPECT_TRUE(upstream_received_body.find("__LEXW_SEC_0001_") != std::string::npos);
  EXPECT_TRUE(upstream_received_body.find("__LEXW_SEC_0002_") != std::string::npos);
  EXPECT_TRUE(upstream_received_body.size() < req_body.size());

  // Downstream Coding Agent MUST receive restored plaintext in SSE stream!
  EXPECT_TRUE(client_resp_body.find(kApiCanary) != std::string::npos) << client_resp_body;
  EXPECT_TRUE(client_resp_body.find(kDbPassCanary) != std::string::npos) << client_resp_body;

  // SessionArena MUST be physically scrubbed (zero residual canary bytes).
  const auto inline_view = sa.raw_inline_view();
  const std::string_view raw_arena(
      reinterpret_cast<const char*>(inline_view.data()), inline_view.size());
  EXPECT_TRUE(raw_arena.find("R9xK4mP2qW7nV5bC") == std::string_view::npos);
  EXPECT_TRUE(raw_arena.find("P9xK4mQ2wZ7nV5bR") == std::string_view::npos);

  // SPSC trace event MUST carry complete zero-plaintext MVP 1.2 summaries!
  RedactedTraceEvent ev{};
  ASSERT_TRUE(gateway.pop_trace_event(ev));
  EXPECT_EQ(ev.seq, 1u);
  EXPECT_EQ(ev.policy_rev, 7u);
  EXPECT_EQ(ev.vault_slots_count, 2u);
  EXPECT_EQ(ev.vault_slots_total, 2u);
  EXPECT_EQ(ev.vault_slots_truncated, 0u);
  for (std::uint32_t i = 0; i < ev.vault_slots_count; ++i) {
    const std::string_view sid(ev.vault_slots[i].slot_id.data(),
                               ev.vault_slots[i].slot_id_len);
    const std::string_view mask(ev.vault_slots[i].masked_preview.data(),
                                ev.vault_slots[i].masked_preview_len);
    EXPECT_TRUE(is_valid_vault_slot_id(sid)) << sid;
    EXPECT_TRUE(is_valid_masked_preview(mask, ev.vault_slots[i].original_byte_len))
        << mask;
    EXPECT_TRUE(mask.find("sk-live") == std::string_view::npos);
  }
  EXPECT_EQ(ev.restorer_stats.total_restored, 3u);
  EXPECT_EQ(ev.restorer_stats.openai_delta_content_restored, 2u);
  EXPECT_EQ(ev.restorer_stats.openai_function_arguments_restored, 1u);
  EXPECT_TRUE(ev.wipe_receipt.wiped);
  EXPECT_EQ(ev.wipe_receipt.slots_wiped, 2u);
  EXPECT_TRUE(ev.wipe_receipt.plaintext_bytes_wiped >= kApiCanary.size());
  EXPECT_EQ(ev.wipe_receipt.arena_inline_bytes_wiped,
            lexweir::core::SessionArena::kInlineBytes);
  EXPECT_TRUE(ev.slimming_summary.log_compactor_applied);
  EXPECT_FALSE(ev.slimming_summary.ast_folding_applied);
  EXPECT_TRUE(ev.slimming_summary.tokens_saved_log_compactor > 0u);
  EXPECT_TRUE(ev.slimming_summary.log_lines_compacted > 0u);
}

int main() {
  return lexweir::guards::harness::run_all_tests();
}
