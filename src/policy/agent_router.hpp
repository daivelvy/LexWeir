#pragma once

#include "core/arena.hpp"
#include "policy/policy_snapshot.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace lexweir::policy {

enum class AgentId : std::uint8_t {
  kUnknown = 0,
  kZCode = 1,
  kClaudeCode = 2,
  kCodexCli = 3,
  kGeminiCli = 4,
  kOpenAiGeneric = 5,
};

enum class WireProto : std::uint8_t {
  kAnthropicMessages = 0,
  kOpenAiChat = 1,
  kOpenAiResponses = 2,
  kGeminiGenerate = 3,
};

enum class UpstreamTrustTier : std::uint8_t {
  kPublicCloud = 1,
  kInternalTrusted = 2,
  kEnterpriseZdr = 3,
  kWebSessionSidecar = 4,
};

enum class UpstreamAuthMode : std::uint8_t {
  kPassthrough = 0,
  kReplace = 1,
  kNone = 2,
};

enum class UpstreamToolMode : std::uint8_t {
  kNative = 0,
  kXmlShim = 1,
};

struct UpstreamEndpointPolicy {
  std::string id;
  std::string host;
  std::uint16_t port{443};
  bool tls{true};
  std::string base_path_prefix;
  std::string managed_plugin;
  std::string upstream_bearer_token;
  WireProto protocol{WireProto::kOpenAiChat};
  UpstreamToolMode tool_mode{UpstreamToolMode::kNative};
  UpstreamTrustTier trust_tier{UpstreamTrustTier::kPublicCloud};
  UpstreamAuthMode auth_mode{UpstreamAuthMode::kPassthrough};
};

struct IncomingHeaderView {
  std::string_view name;
  std::string_view value;
};

struct RouteDecision {
  bool allowed{true};
  std::uint16_t reject_http_status{0};
  std::string_view reject_code{};
  bool audit_logged_confidential{false};
  AgentId agent{AgentId::kUnknown};
  WireProto ingress_proto{WireProto::kOpenAiChat};
  WireProto egress_proto{WireProto::kOpenAiChat};
  UpstreamToolMode tool_mode{UpstreamToolMode::kNative};
  bool strip_client_credentials{false};
  std::string stripped_subpath;
  std::string forwarded_target;
};

[[nodiscard]] constexpr std::string_view agent_id_label(AgentId id) noexcept {
  switch (id) {
    case AgentId::kZCode:
      return "zcode";
    case AgentId::kClaudeCode:
      return "claude";
    case AgentId::kCodexCli:
      return "codex";
    case AgentId::kGeminiCli:
      return "gemini";
    case AgentId::kOpenAiGeneric:
      return "openai_generic";
    case AgentId::kUnknown:
      return "unknown";
  }
  return "unknown";
}

// Validates Host and Origin headers against DNS-rebinding / cross-origin browser
// abuse whenever the gateway listens on a loopback address (127.0.0.1 / ::1 / localhost).
[[nodiscard]] bool is_loopback_request_allowed(
    std::string_view listen_host,
    std::span<const IncomingHeaderView> headers) noexcept;

// Detects comment-scoped @confidential tags or high-risk private key / production
// env blocks that must never enter a non-ZDR web_session_sidecar upstream.
[[nodiscard]] bool payload_contains_confidential_marker(
    std::string_view request_body) noexcept;

// Returns true if a downstream authentication or vendor-beta header must be
// stripped prior to upstream forwarding (cross-protocol or web sidecar isolation).
[[nodiscard]] bool should_strip_downstream_auth_header(
    std::string_view header_name,
    const RouteDecision& decision) noexcept;

// Evaluates /agent/<id>/... prefix routing + native endpoint fallback, preserves
// query strings (?alt=sse) verbatim, enforces loopback DNS-rebinding checks,
// and blocks (or audits when audit_only is true) confidential payloads targeting
// kWebSessionSidecar.
[[nodiscard]] RouteDecision evaluate_agent_route(
    std::string_view listen_host,
    std::string_view raw_request_target,
    std::span<const IncomingHeaderView> headers,
    std::string_view request_body,
    const UpstreamEndpointPolicy& target_upstream,
    bool audit_only = false);

}  // namespace lexweir::policy
