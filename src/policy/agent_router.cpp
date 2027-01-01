#include "policy/agent_router.hpp"

#include <array>
#include <cctype>

namespace lexweir::policy {
namespace {

[[nodiscard]] char ascii_lower(char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] bool iequals(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (ascii_lower(a[i]) != ascii_lower(b[i])) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] bool icontains(std::string_view haystack, std::string_view needle) noexcept {
  if (needle.empty()) {
    return true;
  }
  if (haystack.size() < needle.size()) {
    return false;
  }
  for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
    if (iequals(haystack.substr(i, needle.size()), needle)) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] std::string_view trim_ascii(std::string_view s) noexcept {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
    s.remove_prefix(1);
  }
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
    s.remove_suffix(1);
  }
  return s;
}

[[nodiscard]] std::string_view strip_port_from_authority(std::string_view authority) noexcept {
  authority = trim_ascii(authority);
  if (authority.empty()) {
    return authority;
  }
  if (authority.front() == '[') {
    const std::size_t close_bracket = authority.find(']');
    if (close_bracket != std::string_view::npos) {
      return authority.substr(0, close_bracket + 1);
    }
    return authority;
  }
  const std::size_t colon = authority.find(':');
  if (colon != std::string_view::npos && authority.find(':', colon + 1) == std::string_view::npos) {
    return authority.substr(0, colon);
  }
  return authority;
}

[[nodiscard]] bool is_loopback_host_token(std::string_view host) noexcept {
  const std::string_view bare = strip_port_from_authority(host);
  return bare == "127.0.0.1" || bare == "::1" || bare == "[::1]" ||
         iequals(bare, "localhost");
}

[[nodiscard]] std::string_view extract_origin_authority(std::string_view origin) noexcept {
  origin = trim_ascii(origin);
  const std::size_t scheme_sep = origin.find("://");
  if (scheme_sep == std::string_view::npos) {
    return origin;
  }
  std::string_view rest = origin.substr(scheme_sep + 3);
  const std::size_t slash = rest.find('/');
  if (slash != std::string_view::npos) {
    rest = rest.substr(0, slash);
  }
  return rest;
}

[[nodiscard]] WireProto detect_proto_from_subpath(std::string_view subpath) noexcept {
  if (subpath.find("/messages") != std::string_view::npos) {
    return WireProto::kAnthropicMessages;
  }
  if (subpath.find("/responses") != std::string_view::npos) {
    return WireProto::kOpenAiResponses;
  }
  if (subpath.find(":streamGenerateContent") != std::string_view::npos ||
      subpath.find(":generateContent") != std::string_view::npos ||
      subpath.rfind("/v1beta/", 0) == 0) {
    return WireProto::kGeminiGenerate;
  }
  return WireProto::kOpenAiChat;
}

[[nodiscard]] AgentId sniff_agent_from_headers_and_proto(
    WireProto proto,
    std::span<const IncomingHeaderView> headers) noexcept {
  for (const auto& h : headers) {
    if (iequals(h.name, "user-agent")) {
      if (icontains(h.value, "zcode")) {
        return AgentId::kZCode;
      }
      if (icontains(h.value, "claude")) {
        return AgentId::kClaudeCode;
      }
      if (icontains(h.value, "codex")) {
        return AgentId::kCodexCli;
      }
      if (icontains(h.value, "gemini")) {
        return AgentId::kGeminiCli;
      }
    }
  }
  switch (proto) {
    case WireProto::kAnthropicMessages:
      return AgentId::kClaudeCode;
    case WireProto::kOpenAiResponses:
      return AgentId::kCodexCli;
    case WireProto::kGeminiGenerate:
      return AgentId::kGeminiCli;
    case WireProto::kOpenAiChat:
      return AgentId::kOpenAiGeneric;
  }
  return AgentId::kUnknown;
}

[[nodiscard]] std::string join_upstream_path(std::string_view base_prefix,
                                             std::string_view subpath,
                                             std::string_view raw_query) {
  while (!base_prefix.empty() && base_prefix.back() == '/') {
    base_prefix.remove_suffix(1);
  }
  std::string normalized_sub = subpath.empty() ? std::string("/") : std::string(subpath);
  if (normalized_sub.front() != '/') {
    normalized_sub.insert(normalized_sub.begin(), '/');
  }

  std::string out;
  if (!base_prefix.empty()) {
    // Deduplicate leading version segment when upstream base_path_prefix is e.g. "/v1"
    // and the stripped agent subpath already starts with "/v1/..."
    if (normalized_sub == base_prefix) {
      out.assign(normalized_sub);
    } else if (normalized_sub.size() > base_prefix.size() &&
               normalized_sub.compare(0, base_prefix.size(), base_prefix) == 0 &&
               normalized_sub[base_prefix.size()] == '/') {
      out.assign(normalized_sub);
    } else {
      out.reserve(base_prefix.size() + normalized_sub.size() + raw_query.size());
      out.append(base_prefix);
      out.append(normalized_sub);
    }
  } else {
    out = std::move(normalized_sub);
  }

  if (!raw_query.empty()) {
    out.append(raw_query);
  }
  return out;
}

}  // namespace

bool is_loopback_request_allowed(
    std::string_view listen_host,
    std::span<const IncomingHeaderView> headers) noexcept {
  if (!is_loopback_host_token(listen_host)) {
    return true;
  }

  bool saw_host = false;
  for (const auto& h : headers) {
    if (iequals(h.name, "host")) {
      saw_host = true;
      if (!is_loopback_host_token(h.value)) {
        return false;
      }
    } else if (iequals(h.name, "origin")) {
      const std::string_view trimmed = trim_ascii(h.value);
      if (iequals(trimmed, "null")) {
        return false;
      }
      const std::string_view authority = extract_origin_authority(trimmed);
      if (!is_loopback_host_token(authority)) {
        return false;
      }
    }
  }
  return saw_host;
}

ConfidentialRuleKind detect_confidential_rule_kind(
    std::string_view request_body) noexcept {
  static constexpr std::array<std::string_view, 4> kPemMarkers = {
      "-----BEGIN PRIVATE KEY-----",
      "-----BEGIN RSA PRIVATE KEY-----",
      "-----BEGIN EC PRIVATE KEY-----",
      "-----BEGIN OPENSSH PRIVATE KEY-----",
  };
  for (std::string_view marker : kPemMarkers) {
    if (request_body.find(marker) != std::string_view::npos) {
      return ConfidentialRuleKind::kPemPrivateKey;
    }
  }
  if (request_body.find(".env.prod") != std::string_view::npos) {
    return ConfidentialRuleKind::kEnvProd;
  }
  if (request_body.find("src/combat/formulas/") != std::string_view::npos) {
    return ConfidentialRuleKind::kProtectedPath;
  }

  auto skip_hws_backward = [](std::string_view s, std::size_t idx) noexcept -> std::size_t {
    while (idx > 0) {
      if (s[idx - 1] == ' ' || s[idx - 1] == '\t') {
        --idx;
      } else if (idx >= 2 && s[idx - 2] == '\\' && s[idx - 1] == 't') {
        idx -= 2;
      } else {
        break;
      }
    }
    return idx;
  };

  auto is_line_start = [](std::string_view s, std::size_t idx) noexcept -> bool {
    if (idx == 0) {
      return true;
    }
    if (s[idx - 1] == '\n' || s[idx - 1] == '\r') {
      return true;
    }
    if (idx >= 2 && s[idx - 2] == '\\' && (s[idx - 1] == 'n' || s[idx - 1] == 'r')) {
      return true;
    }
    return false;
  };

  static constexpr std::string_view kConfidentialTag = "@confidential";
  std::size_t search_pos = 0;
  while (search_pos < request_body.size()) {
    const std::size_t pos = request_body.find(kConfidentialTag, search_pos);
    if (pos == std::string_view::npos) {
      break;
    }
    search_pos = pos + kConfidentialTag.size();

    const std::size_t p = skip_hws_backward(request_body, pos);
    if ((p >= 2 && request_body.substr(p - 2, 2) == "//") ||
        (p >= 2 && request_body.substr(p - 2, 2) == "/*") ||
        (p >= 1 && request_body[p - 1] == '#') ||
        (p >= 2 && request_body.substr(p - 2, 2) == "--") ||
        (p >= 4 && request_body.substr(p - 4, 4) == "<!--")) {
      return ConfidentialRuleKind::kConfidentialCommentTag;
    }
    if (is_line_start(request_body, p)) {
      return ConfidentialRuleKind::kConfidentialCommentTag;
    }
    if (p >= 1 && request_body[p - 1] == '*') {
      std::size_t q = p;
      while (q > 0 && request_body[q - 1] == '*') {
        --q;
      }
      if (q >= 1 && request_body[q - 1] == '/') {
        return ConfidentialRuleKind::kConfidentialCommentTag;
      }
      q = skip_hws_backward(request_body, q);
      if (is_line_start(request_body, q)) {
        return ConfidentialRuleKind::kConfidentialCommentTag;
      }
    }
  }
  return ConfidentialRuleKind::kNone;
}

bool payload_contains_confidential_marker(std::string_view request_body) noexcept {
  return detect_confidential_rule_kind(request_body) != ConfidentialRuleKind::kNone;
}

bool should_strip_downstream_auth_header(
    std::string_view header_name,
    const RouteDecision& decision) noexcept {
  if (!decision.strip_client_credentials) {
    return false;
  }
  static constexpr std::array<std::string_view, 5> kSensitiveAuthHeaders = {
      "authorization",
      "x-api-key",
      "x-goog-api-key",
      "anthropic-beta",
      "anthropic-version",
  };
  for (std::string_view candidate : kSensitiveAuthHeaders) {
    if (iequals(header_name, candidate)) {
      return true;
    }
  }
  return false;
}

RouteDecision evaluate_agent_route(
    std::string_view listen_host,
    std::string_view raw_request_target,
    std::span<const IncomingHeaderView> headers,
    std::string_view request_body,
    const UpstreamEndpointPolicy& target_upstream,
    bool audit_only,
    RouteTrustConstraints trust_constraints) {
  RouteDecision out;
  out.egress_proto = target_upstream.protocol;
  out.tool_mode = target_upstream.tool_mode;
  out.effective_auth_mode =
      (target_upstream.trust_tier == UpstreamTrustTier::kWebSessionSidecar &&
       target_upstream.auth_mode == UpstreamAuthMode::kPassthrough)
          ? UpstreamAuthMode::kReplace
          : target_upstream.auth_mode;

  if (!is_loopback_request_allowed(listen_host, headers)) {
    out.allowed = false;
    out.reject_http_status = 403;
    out.reject_code = "dns_rebinding_blocked";
    return out;
  }

  std::string_view path = raw_request_target;
  std::string_view raw_query{};
  const std::size_t qpos = raw_request_target.find('?');
  if (qpos != std::string_view::npos) {
    path = raw_request_target.substr(0, qpos);
    raw_query = raw_request_target.substr(qpos);  // includes leading '?'
  }

  static constexpr std::string_view kAgentPrefix = "/agent/";
  if (path.rfind(kAgentPrefix, 0) == 0) {
    const std::string_view rest = path.substr(kAgentPrefix.size());
    const std::size_t slash = rest.find('/');
    const std::string_view agent_slug =
        (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
    const std::string_view remaining =
        (slash == std::string_view::npos) ? std::string_view("/") : rest.substr(slash);

    out.stripped_subpath.assign(remaining);
    out.ingress_proto = detect_proto_from_subpath(remaining);

    if (iequals(agent_slug, "zcode")) {
      out.agent = AgentId::kZCode;
    } else if (iequals(agent_slug, "claude")) {
      out.agent = AgentId::kClaudeCode;
      if (remaining == "/" || remaining.find("/chat/completions") == std::string_view::npos) {
        out.ingress_proto = WireProto::kAnthropicMessages;
      }
    } else if (iequals(agent_slug, "codex")) {
      out.agent = AgentId::kCodexCli;
    } else if (iequals(agent_slug, "gemini")) {
      out.agent = AgentId::kGeminiCli;
      out.ingress_proto = WireProto::kGeminiGenerate;
    } else {
      out.agent = AgentId::kOpenAiGeneric;
    }
  } else {
    out.stripped_subpath.assign(path.empty() ? std::string_view("/") : path);
    out.ingress_proto = detect_proto_from_subpath(out.stripped_subpath);
    out.agent = sniff_agent_from_headers_and_proto(out.ingress_proto, headers);
  }

  // Enforce accidental /v1/v1/... double-prefix guard so broken client base URLs
  // fail loudly rather than silently misrouting upstream.
  if (out.stripped_subpath.rfind("/v1/v1/", 0) == 0) {
    out.allowed = false;
    out.reject_http_status = 400;
    out.reject_code = "duplicate_v1_prefix";
    return out;
  }

  // Route trust-tier allowlist fence.
  if (!trust_tier_in_mask(target_upstream.trust_tier,
                          trust_constraints.allowed_tiers_mask)) {
    out.allowed = false;
    out.reject_http_status = 403;
    out.reject_code = "tier_not_allowed";
    return out;
  }

  // Classify confidential payload rule once so redacted traffic traces accurately
  // record rule kind across allowed (Tier 0/1), audited, and fail_closed decisions.
  out.confidential_rule_kind = detect_confidential_rule_kind(request_body);

  // Hard security fence: comment-scoped @confidential, .env.prod, or private key
  // payloads must stay at or above confidential_min_tier (default: Tier 1 enterprise_zdr)
  // and must NEVER downgrade to lower-trust tiers (Tier 2/3) unless audit_only is enabled.
  if (!trust_tier_meets_min(target_upstream.trust_tier,
                            trust_constraints.confidential_min_tier) &&
      out.confidential_rule_kind != ConfidentialRuleKind::kNone) {
    if (audit_only) {
      out.audit_logged_confidential = true;
    } else {
      out.allowed = false;
      out.reject_http_status = 400;
      out.reject_code =
          (target_upstream.trust_tier == UpstreamTrustTier::kWebSessionSidecar)
              ? "confidential_blocked_on_web_sidecar"
              : "confidential_blocked_cross_tier";
      return out;
    }
  }

  // Tier 3 (web_session_sidecar) ALWAYS strips downstream auth headers and forbids passthrough.
  out.strip_client_credentials =
      (out.effective_auth_mode != UpstreamAuthMode::kPassthrough) ||
      (out.ingress_proto != target_upstream.protocol) ||
      (target_upstream.trust_tier == UpstreamTrustTier::kWebSessionSidecar);

  out.forwarded_target = join_upstream_path(
      target_upstream.base_path_prefix, out.stripped_subpath, raw_query);
  return out;
}

}  // namespace lexweir::policy
