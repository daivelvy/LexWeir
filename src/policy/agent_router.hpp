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

[[nodiscard]] constexpr std::string_view wire_proto_label(
    WireProto proto) noexcept {
  switch (proto) {
    case WireProto::kAnthropicMessages:
      return "anthropic_messages";
    case WireProto::kOpenAiChat:
      return "openai_chat";
    case WireProto::kOpenAiResponses:
      return "openai_responses";
    case WireProto::kGeminiGenerate:
      return "gemini_generate";
  }
  return "openai_chat";
}

// Ordered 4-tier trust hierarchy (lower numeric rank = higher trust):
//   Tier 0: local_private       (local/intranet private model, highest trust)
//   Tier 1: enterprise_zdr      (enterprise Zero-Data-Retention API)
//   Tier 2: personal_paid       (personal paid / public commercial cloud API)
//   Tier 3: web_session_sidecar (consumer web-session sidecar, lowest trust)
enum class UpstreamTrustTier : std::uint8_t {
  kLocalPrivate = 0,
  kEnterpriseZdr = 1,
  kPersonalPaid = 2,
  kWebSessionSidecar = 3,

  // Backward-compatible legacy aliases for older callers/configs.
  kInternalTrusted = kLocalPrivate,
  kPublicCloud = kPersonalPaid,
};

inline constexpr std::uint8_t kAllTrustTiersMask = 0x0Fu;

[[nodiscard]] constexpr std::uint8_t trust_tier_rank(UpstreamTrustTier tier) noexcept {
  return static_cast<std::uint8_t>(tier);
}

[[nodiscard]] constexpr std::uint8_t trust_tier_bit(UpstreamTrustTier tier) noexcept {
  return static_cast<std::uint8_t>(1u << trust_tier_rank(tier));
}

[[nodiscard]] constexpr bool trust_tier_in_mask(UpstreamTrustTier tier,
                                                std::uint8_t mask) noexcept {
  return (mask & trust_tier_bit(tier)) != 0u;
}

// Returns true when `candidate` is at least as trusted as `min_required`
// (i.e. candidate rank <= min_required rank; Tier 0 > Tier 1 > Tier 2 > Tier 3).
[[nodiscard]] constexpr bool trust_tier_meets_min(
    UpstreamTrustTier candidate,
    UpstreamTrustTier min_required) noexcept {
  return trust_tier_rank(candidate) <= trust_tier_rank(min_required);
}

[[nodiscard]] constexpr std::string_view trust_tier_label(UpstreamTrustTier tier) noexcept {
  switch (tier) {
    case UpstreamTrustTier::kLocalPrivate:
      return "local_private";
    case UpstreamTrustTier::kEnterpriseZdr:
      return "enterprise_zdr";
    case UpstreamTrustTier::kPersonalPaid:
      return "personal_paid";
    case UpstreamTrustTier::kWebSessionSidecar:
      return "web_session_sidecar";
  }
  return "unknown";
}

enum class UpstreamAuthMode : std::uint8_t {
  kPassthrough = 0,
  kReplace = 1,
  kNone = 2,
};

[[nodiscard]] constexpr std::string_view auth_mode_label(
    UpstreamAuthMode mode) noexcept {
  switch (mode) {
    case UpstreamAuthMode::kPassthrough:
      return "passthrough";
    case UpstreamAuthMode::kReplace:
      return "replace";
    case UpstreamAuthMode::kNone:
      return "none";
  }
  return "passthrough";
}

enum class UpstreamToolMode : std::uint8_t {
  kNative = 0,
  kXmlShim = 1,
};

[[nodiscard]] constexpr std::string_view tool_mode_label(
    UpstreamToolMode mode) noexcept {
  switch (mode) {
    case UpstreamToolMode::kNative:
      return "native";
    case UpstreamToolMode::kXmlShim:
      return "xml_shim";
  }
  return "native";
}

enum class ConfidentialRuleKind : std::uint8_t {
  kNone = 0,
  kConfidentialCommentTag = 1,
  kPemPrivateKey = 2,
  kEnvProd = 3,
  kProtectedPath = 4,
};

[[nodiscard]] constexpr std::string_view confidential_rule_kind_label(
    ConfidentialRuleKind kind) noexcept {
  switch (kind) {
    case ConfidentialRuleKind::kNone:
      return "none";
    case ConfidentialRuleKind::kConfidentialCommentTag:
      return "confidential_comment";
    case ConfidentialRuleKind::kPemPrivateKey:
      return "pem_private_key";
    case ConfidentialRuleKind::kEnvProd:
      return "env_prod";
    case ConfidentialRuleKind::kProtectedPath:
      return "protected_path";
  }
  return "none";
}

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
  UpstreamTrustTier trust_tier{UpstreamTrustTier::kPersonalPaid};
  UpstreamAuthMode auth_mode{UpstreamAuthMode::kPassthrough};
  std::uint32_t weight{1};
  std::uint32_t cooldown_sec{60};
};

struct RouteTrustConstraints {
  std::uint8_t allowed_tiers_mask{kAllTrustTiersMask};
  UpstreamTrustTier confidential_min_tier{UpstreamTrustTier::kEnterpriseZdr};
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
  ConfidentialRuleKind confidential_rule_kind{ConfidentialRuleKind::kNone};
  AgentId agent{AgentId::kUnknown};
  WireProto ingress_proto{WireProto::kOpenAiChat};
  WireProto egress_proto{WireProto::kOpenAiChat};
  UpstreamToolMode tool_mode{UpstreamToolMode::kNative};
  UpstreamAuthMode effective_auth_mode{UpstreamAuthMode::kPassthrough};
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

// Classifies which confidential fence rule matched the request payload, if any.
[[nodiscard]] ConfidentialRuleKind detect_confidential_rule_kind(
    std::string_view request_body) noexcept;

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
// allowed_tiers constraints, Tier 3 auth_mode:replace + credential stripping,
// and blocks (or audits when audit_only is true) confidential payloads targeting
// upstreams below confidential_min_tier.
[[nodiscard]] RouteDecision evaluate_agent_route(
    std::string_view listen_host,
    std::string_view raw_request_target,
    std::span<const IncomingHeaderView> headers,
    std::string_view request_body,
    const UpstreamEndpointPolicy& target_upstream,
    bool audit_only = false,
    RouteTrustConstraints trust_constraints = {});

}  // namespace lexweir::policy
