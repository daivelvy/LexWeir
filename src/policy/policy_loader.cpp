#include "policy/policy_loader.hpp"

#include <charconv>
#include <utility>

namespace lexweir::policy {
namespace {

[[nodiscard]] std::string_view trim_ws(std::string_view s) noexcept {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) {
    s.remove_prefix(1);
  }
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
    s.remove_suffix(1);
  }
  return s;
}

[[nodiscard]] std::string_view strip_quotes(std::string_view s) noexcept {
  s = trim_ws(s);
  if (s.size() >= 2 &&
      ((s.front() == '"' && s.back() == '"') ||
       (s.front() == '\'' && s.back() == '\''))) {
    return s.substr(1, s.size() - 2);
  }
  return s;
}

[[nodiscard]] std::string_view strip_inline_comment(std::string_view line) noexcept {
  bool in_single = false;
  bool in_double = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (c == '\'' && !in_double) {
      in_single = !in_single;
    } else if (c == '"' && !in_single) {
      in_double = !in_double;
    } else if (c == '#' && !in_single && !in_double) {
      return line.substr(0, i);
    }
  }
  return line;
}

[[nodiscard]] bool parse_bool_str(std::string_view val, bool& out) noexcept {
  val = strip_quotes(val);
  if (val == "true" || val == "yes" || val == "on") {
    out = true;
    return true;
  }
  if (val == "false" || val == "no" || val == "off") {
    out = false;
    return true;
  }
  return false;
}

[[nodiscard]] bool parse_u32_str(std::string_view val, std::uint32_t& out) noexcept {
  val = strip_quotes(val);
  if (val.empty()) {
    return false;
  }
  std::uint32_t tmp = 0;
  auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), tmp);
  if (ec != std::errc{} || ptr != val.data() + val.size()) {
    return false;
  }
  out = tmp;
  return true;
}

[[nodiscard]] bool parse_wire_proto(std::string_view s, WireProto& out) noexcept {
  s = strip_quotes(s);
  if (s == "anthropic_messages") {
    out = WireProto::kAnthropicMessages;
    return true;
  }
  if (s == "openai_chat") {
    out = WireProto::kOpenAiChat;
    return true;
  }
  if (s == "openai_responses") {
    out = WireProto::kOpenAiResponses;
    return true;
  }
  if (s == "gemini_generate") {
    out = WireProto::kGeminiGenerate;
    return true;
  }
  return false;
}

[[nodiscard]] bool parse_tool_mode(std::string_view s, UpstreamToolMode& out) noexcept {
  s = strip_quotes(s);
  if (s == "native") {
    out = UpstreamToolMode::kNative;
    return true;
  }
  if (s == "xml_shim") {
    out = UpstreamToolMode::kXmlShim;
    return true;
  }
  return false;
}

[[nodiscard]] bool parse_trust_tier(std::string_view s, UpstreamTrustTier& out) noexcept {
  s = strip_quotes(s);
  if (s == "local_private" || s == "internal_trusted") {
    out = UpstreamTrustTier::kLocalPrivate;
    return true;
  }
  if (s == "enterprise_zdr") {
    out = UpstreamTrustTier::kEnterpriseZdr;
    return true;
  }
  if (s == "personal_paid" || s == "public_cloud") {
    out = UpstreamTrustTier::kPersonalPaid;
    return true;
  }
  if (s == "web_session_sidecar") {
    out = UpstreamTrustTier::kWebSessionSidecar;
    return true;
  }
  return false;
}

[[nodiscard]] bool parse_inline_trust_tier_list(std::string_view raw,
                                                std::uint8_t& mask_out,
                                                std::string& err_out) {
  raw = trim_ws(raw);
  if (raw.empty()) {
    err_out = "route allowed_tiers cannot be empty";
    return false;
  }
  const bool starts_bracket = (raw.front() == '[');
  const bool ends_bracket = (raw.back() == ']');
  if (starts_bracket != ends_bracket) {
    err_out = "mismatched brackets in route allowed_tiers";
    return false;
  }
  if (starts_bracket) {
    raw = trim_ws(raw.substr(1, raw.size() - 2));
  }
  if (raw.empty()) {
    err_out = "route allowed_tiers cannot be empty";
    return false;
  }

  std::uint8_t mask = 0;
  std::size_t pos = 0;
  while (pos <= raw.size()) {
    const std::size_t comma = raw.find(',', pos);
    const std::string_view tok =
        (comma == std::string_view::npos) ? raw.substr(pos)
                                          : raw.substr(pos, comma - pos);
    const std::string_view cleaned = strip_quotes(tok);
    if (cleaned.empty()) {
      err_out = "empty tier token in route allowed_tiers";
      return false;
    }
    UpstreamTrustTier tier{};
    if (!parse_trust_tier(cleaned, tier)) {
      err_out = "invalid trust_tier in route allowed_tiers: " + std::string(cleaned);
      return false;
    }
    mask |= trust_tier_bit(tier);
    if (comma == std::string_view::npos) {
      break;
    }
    pos = comma + 1;
  }
  if (mask == 0) {
    err_out = "route allowed_tiers cannot be empty";
    return false;
  }
  mask_out = mask;
  return true;
}

[[nodiscard]] bool parse_auth_mode(std::string_view s, UpstreamAuthMode& out) noexcept {
  s = strip_quotes(s);
  if (s == "passthrough") {
    out = UpstreamAuthMode::kPassthrough;
    return true;
  }
  if (s == "replace") {
    out = UpstreamAuthMode::kReplace;
    return true;
  }
  if (s == "none") {
    out = UpstreamAuthMode::kNone;
    return true;
  }
  return false;
}

[[nodiscard]] bool parse_agent_id(std::string_view s, AgentId& out) noexcept {
  s = strip_quotes(s);
  if (s == "zcode") {
    out = AgentId::kZCode;
    return true;
  }
  if (s == "claude") {
    out = AgentId::kClaudeCode;
    return true;
  }
  if (s == "codex") {
    out = AgentId::kCodexCli;
    return true;
  }
  if (s == "gemini") {
    out = AgentId::kGeminiCli;
    return true;
  }
  if (s == "default" || s == "openai_generic") {
    out = AgentId::kOpenAiGeneric;
    return true;
  }
  return false;
}

[[nodiscard]] bool is_valid_reasoning_effort_max(std::string_view s) noexcept {
  return s == "low" || s == "medium" || s == "high" || s == "xhigh";
}

PolicyLoadResult make_err(std::size_t line_no, std::string msg) {
  return PolicyLoadResult{false, line_no, std::move(msg), nullptr};
}

}  // namespace

const UpstreamEndpointPolicy* RuntimeGatewayPolicy::find_upstream_by_id(
    std::string_view id) const noexcept {
  for (const auto& u : upstreams) {
    if (u.id == id) {
      return &u;
    }
  }
  return nullptr;
}

const AgentRouteBinding* RuntimeGatewayPolicy::resolve_route_for_agent(
    AgentId agent) const noexcept {
  for (const auto& r : routes) {
    if (r.agent == agent) {
      return &r;
    }
  }
  for (const auto& r : routes) {
    if (r.agent == AgentId::kOpenAiGeneric) {
      return &r;
    }
  }
  return nullptr;
}

const UpstreamEndpointPolicy* RuntimeGatewayPolicy::resolve_upstream_for_agent(
    AgentId agent) const noexcept {
  if (const auto* r = resolve_route_for_agent(agent); r != nullptr) {
    return find_upstream_by_id(r->default_upstream_id);
  }
  return upstreams.empty() ? nullptr : &upstreams.front();
}

FailoverSelectionResult RuntimeGatewayPolicy::select_upstream_with_failover(
    AgentId agent,
    std::string_view request_body,
    std::span<const UpstreamCooldownView> cooldowns,
    std::int64_t now_ms,
    std::uint64_t rr_hint) const noexcept {
  FailoverSelectionResult res{};
  const AgentRouteBinding* route = resolve_route_for_agent(agent);
  const UpstreamEndpointPolicy* primary = resolve_upstream_for_agent(agent);
  if (primary == nullptr) {
    res.reject_http_status = 404;
    res.reject_code = "no_upstream_configured_for_agent";
    return res;
  }

  const std::uint8_t allowed_mask =
      (route != nullptr) ? route->allowed_tiers_mask : kAllTrustTiersMask;
  const UpstreamTrustTier conf_min_tier =
      (route != nullptr) ? route->confidential_min_tier
                         : UpstreamTrustTier::kEnterpriseZdr;

  const ConfidentialRuleKind conf_kind = detect_confidential_rule_kind(request_body);
  const bool is_confidential = (conf_kind != ConfidentialRuleKind::kNone);
  res.confidential_payload = is_confidential;
  res.confidential_rule_kind = conf_kind;
  const bool enforce_confidential = is_confidential && !audit_only;

  auto is_cooling_down = [&](std::string_view id) noexcept -> bool {
    for (const auto& cd : cooldowns) {
      if (cd.upstream_id == id && cd.cooldown_until_ms > now_ms) {
        return true;
      }
    }
    return false;
  };

  auto candidate_trust_ok = [&](const UpstreamEndpointPolicy& u) noexcept -> bool {
    if (!trust_tier_in_mask(u.trust_tier, allowed_mask)) {
      return false;
    }
    if (enforce_confidential && !trust_tier_meets_min(u.trust_tier, conf_min_tier)) {
      return false;
    }
    return true;
  };

  const bool primary_allowed =
      trust_tier_in_mask(primary->trust_tier, allowed_mask);
  const bool primary_meets_conf =
      !enforce_confidential ||
      trust_tier_meets_min(primary->trust_tier, conf_min_tier);
  const bool primary_trust_ok = primary_allowed && primary_meets_conf;

  if (primary_trust_ok && !is_cooling_down(primary->id)) {
    res.selected = primary;
    if (is_confidential && audit_only &&
        !trust_tier_meets_min(primary->trust_tier, conf_min_tier)) {
      res.audit_logged_confidential = true;
    }
    return res;
  }

  if (!primary_allowed && no_cross_tier_failover) {
    res.reject_http_status = 403;
    res.reject_code = "tier_not_allowed";
    return res;
  }
  if (!primary_meets_conf && no_cross_tier_failover) {
    res.blocked_cross_tier = true;
    res.reject_http_status = 400;
    res.reject_code =
        (primary->trust_tier == UpstreamTrustTier::kWebSessionSidecar)
            ? "confidential_blocked_on_web_sidecar"
            : "confidential_blocked_cross_tier";
    return res;
  }

  auto pick_weighted_in_tier =
      [&](UpstreamTrustTier target_tier) noexcept -> const UpstreamEndpointPolicy* {
    std::uint64_t total_weight = 0;
    for (const auto& u : upstreams) {
      if (u.id == primary->id || u.trust_tier != target_tier ||
          u.protocol != primary->protocol) {
        continue;
      }
      if (!candidate_trust_ok(u) || is_cooling_down(u.id)) {
        continue;
      }
      total_weight += (u.weight == 0 ? 1u : u.weight);
    }
    if (total_weight == 0) {
      return nullptr;
    }
    std::uint64_t pick = rr_hint % total_weight;
    for (const auto& u : upstreams) {
      if (u.id == primary->id || u.trust_tier != target_tier ||
          u.protocol != primary->protocol) {
        continue;
      }
      if (!candidate_trust_ok(u) || is_cooling_down(u.id)) {
        continue;
      }
      const std::uint64_t w = (u.weight == 0 ? 1u : u.weight);
      if (pick < w) {
        return &u;
      }
      pick -= w;
    }
    return nullptr;
  };

  // Same-tier weighted failover first (always permitted when peers share the same trust tier).
  if (const auto* same_tier_peer = pick_weighted_in_tier(primary->trust_tier);
      same_tier_peer != nullptr) {
    res.selected = same_tier_peer;
    res.failed_over = true;
    res.same_tier_failover = true;
    res.failover_from_upstream_id = primary->id;
    if (is_confidential && audit_only &&
        !trust_tier_meets_min(same_tier_peer->trust_tier, conf_min_tier)) {
      res.audit_logged_confidential = true;
    }
    return res;
  }

  // Global cross-tier failover fence (defaults to fail_closed = true).
  if (no_cross_tier_failover) {
    for (const auto& u : upstreams) {
      if (u.id != primary->id && u.trust_tier != primary->trust_tier &&
          !is_cooling_down(u.id)) {
        res.blocked_cross_tier = true;
        break;
      }
    }
    // Primary satisfies allowed_tiers and confidential_min_tier; when no healthy
    // same-tier peer exists (single upstream or all same-tier peers cooling),
    // do not circuit-break or emit a bogus 400 confidential_* error—route to
    // primary so upstream 429 passes through verbatim for client-side backoff
    // while strictly refusing any cross-tier downgrade.
    res.selected = primary;
    if (is_confidential && audit_only &&
        !trust_tier_meets_min(primary->trust_tier, conf_min_tier)) {
      res.audit_logged_confidential = true;
    }
    return res;
  }

  // When no_cross_tier_failover == false, try remaining allowed tiers in descending
  // trust order (Tier 0 -> Tier 3), still strictly bounded by confidential_min_tier.
  static constexpr UpstreamTrustTier kOrderedTiers[4] = {
      UpstreamTrustTier::kLocalPrivate,
      UpstreamTrustTier::kEnterpriseZdr,
      UpstreamTrustTier::kPersonalPaid,
      UpstreamTrustTier::kWebSessionSidecar,
  };
  for (UpstreamTrustTier tier : kOrderedTiers) {
    if (tier == primary->trust_tier) {
      continue;
    }
    if (const auto* cross_peer = pick_weighted_in_tier(tier);
        cross_peer != nullptr) {
      res.selected = cross_peer;
      res.failed_over = true;
      res.same_tier_failover = false;
      res.failover_from_upstream_id = primary->id;
      if (is_confidential && audit_only &&
          !trust_tier_meets_min(cross_peer->trust_tier, conf_min_tier)) {
        res.audit_logged_confidential = true;
      }
      return res;
    }
  }

  // No healthy cross-tier peer satisfied trust constraints. If primary itself
  // satisfies allowed_tiers and confidential_min_tier (merely cooling), route to
  // primary for transparent 429 passthrough rather than returning 400 confidential_*.
  if (primary_trust_ok) {
    for (const auto& u : upstreams) {
      if (u.id != primary->id && u.trust_tier != primary->trust_tier &&
          !is_cooling_down(u.id)) {
        res.blocked_cross_tier = true;
        break;
      }
    }
    res.selected = primary;
    if (is_confidential && audit_only &&
        !trust_tier_meets_min(primary->trust_tier, conf_min_tier)) {
      res.audit_logged_confidential = true;
    }
    return res;
  }

  if (!primary_meets_conf) {
    res.blocked_cross_tier = true;
    res.reject_http_status = 400;
    res.reject_code =
        (primary->trust_tier == UpstreamTrustTier::kWebSessionSidecar)
            ? "confidential_blocked_on_web_sidecar"
            : "confidential_blocked_cross_tier";
  } else {
    res.reject_http_status = 403;
    res.reject_code = "tier_not_allowed";
  }
  return res;
}

PolicyLoadResult parse_gateway_policy_yaml(std::string_view yaml_text,
                                           std::uint64_t next_generation) {
  enum class Section { kRoot, kListen, kUpstreams, kRoutes };
  Section sec = Section::kRoot;

  auto cfg = std::make_shared<RuntimeGatewayPolicy>();
  cfg->generation = next_generation;

  struct RouteLineRef {
    std::size_t line_no{0};
    std::string target_id;
  };
  std::vector<RouteLineRef> route_refs;

  bool in_allowed_tiers_list = false;
  std::size_t route_item_indent = 0;
  std::size_t allowed_tiers_decl_line = 0;

  std::size_t pos = 0;
  std::size_t line_no = 0;

  while (pos <= yaml_text.size()) {
    const std::size_t nl = yaml_text.find('\n', pos);
    const std::string_view raw_line =
        (nl == std::string_view::npos)
            ? yaml_text.substr(pos)
            : yaml_text.substr(pos, nl - pos);
    pos = (nl == std::string_view::npos) ? (yaml_text.size() + 1) : (nl + 1);
    ++line_no;

    const std::string_view clean = strip_inline_comment(raw_line);
    const std::string_view trimmed = trim_ws(clean);
    if (trimmed.empty()) {
      continue;
    }

    std::size_t indent = 0;
    while (indent < clean.size() && clean[indent] == ' ') {
      ++indent;
    }
    if (indent < clean.size() && clean[indent] == '\t') {
      return make_err(line_no, "tabs are not permitted for YAML indentation");
    }

    if (indent == 0) {
      if (in_allowed_tiers_list) {
        if (cfg->routes.empty() || cfg->routes.back().allowed_tiers_mask == 0) {
          return make_err(allowed_tiers_decl_line, "route allowed_tiers cannot be empty");
        }
        in_allowed_tiers_list = false;
      }
      const std::size_t colon = trimmed.find(':');
      if (colon == std::string_view::npos) {
        return make_err(line_no, "expected top-level YAML key: value or section:");
      }
      const std::string_view key = trim_ws(trimmed.substr(0, colon));
      const std::string_view val = trim_ws(trimmed.substr(colon + 1));

      if (key == "listen" && val.empty()) {
        sec = Section::kListen;
        continue;
      }
      if (key == "upstreams" && val.empty()) {
        sec = Section::kUpstreams;
        continue;
      }
      if (key == "routes" && val.empty()) {
        sec = Section::kRoutes;
        continue;
      }
      if (key == "audit_only") {
        if (!parse_bool_str(val, cfg->audit_only)) {
          return make_err(line_no, "invalid boolean for audit_only");
        }
        sec = Section::kRoot;
        continue;
      }
      if (key == "no_cross_tier_failover") {
        if (!parse_bool_str(val, cfg->no_cross_tier_failover)) {
          return make_err(line_no, "invalid boolean for no_cross_tier_failover");
        }
        sec = Section::kRoot;
        continue;
      }
      return make_err(line_no, "unknown top-level policy key: " + std::string(key));
    }

    if (sec == Section::kListen) {
      const std::size_t colon = trimmed.find(':');
      if (colon == std::string_view::npos) {
        return make_err(line_no, "invalid key: value under listen:");
      }
      const std::string_view k = trim_ws(trimmed.substr(0, colon));
      const std::string_view v = strip_quotes(trimmed.substr(colon + 1));
      if (k == "host") {
        if (v.empty()) {
          return make_err(line_no, "listen.host cannot be empty");
        }
        cfg->listen_host.assign(v);
      } else if (k == "port") {
        std::uint32_t p = 0;
        if (!parse_u32_str(v, p) || p == 0 || p > 65535) {
          return make_err(line_no, "listen.port must be in 1..65535");
        }
        cfg->listen_port = static_cast<std::uint16_t>(p);
      } else if (k == "workers") {
        std::uint32_t w = 0;
        if (!parse_u32_str(v, w) || w == 0 || w > 256) {
          return make_err(line_no, "listen.workers must be in 1..256");
        }
        cfg->workers = w;
      } else {
        return make_err(line_no, "unknown listen key: " + std::string(k));
      }
      continue;
    }

    if (sec == Section::kUpstreams) {
      std::string_view kv = trimmed;
      if (kv.rfind("- ", 0) == 0 || kv == "-") {
        cfg->upstreams.emplace_back();
        kv = trim_ws(kv.substr(1));
        if (kv.empty()) {
          continue;
        }
      }
      if (cfg->upstreams.empty()) {
        return make_err(line_no, "upstreams entries must start with '- id: ...'");
      }
      const std::size_t colon = kv.find(':');
      if (colon == std::string_view::npos) {
        return make_err(line_no, "invalid field in upstreams item");
      }
      const std::string_view k = trim_ws(kv.substr(0, colon));
      const std::string_view v = strip_quotes(kv.substr(colon + 1));
      UpstreamEndpointPolicy& cur = cfg->upstreams.back();

      if (k == "id") {
        if (v.empty()) {
          return make_err(line_no, "upstream id cannot be empty");
        }
        for (std::size_t idx = 0; idx + 1 < cfg->upstreams.size(); ++idx) {
          if (cfg->upstreams[idx].id == v) {
            return make_err(line_no, "duplicate upstream id: " + std::string(v));
          }
        }
        cur.id.assign(v);
      } else if (k == "host") {
        if (v.empty()) {
          return make_err(line_no, "upstream host cannot be empty");
        }
        cur.host.assign(v);
      } else if (k == "port") {
        std::uint32_t p = 0;
        if (!parse_u32_str(v, p) || p == 0 || p > 65535) {
          return make_err(line_no, "upstream port must be in 1..65535");
        }
        cur.port = static_cast<std::uint16_t>(p);
      } else if (k == "tls") {
        if (!parse_bool_str(v, cur.tls)) {
          return make_err(line_no, "invalid boolean for upstream.tls");
        }
      } else if (k == "base_path_prefix") {
        cur.base_path_prefix.assign(v);
      } else if (k == "plugin" || k == "managed_plugin") {
        if (v.empty()) {
          return make_err(line_no, "upstream plugin name cannot be empty");
        }
        if (v != "gemini-web") {
          return make_err(line_no, "unsupported managed plugin: " + std::string(v));
        }
        cur.managed_plugin.assign(v);
      } else if (k == "protocol") {
        if (!parse_wire_proto(v, cur.protocol)) {
          return make_err(line_no, "invalid upstream.protocol: " + std::string(v));
        }
      } else if (k == "tool_mode") {
        if (!parse_tool_mode(v, cur.tool_mode)) {
          return make_err(line_no, "invalid upstream.tool_mode: " + std::string(v));
        }
      } else if (k == "trust_tier") {
        if (!parse_trust_tier(v, cur.trust_tier)) {
          return make_err(line_no, "invalid upstream.trust_tier: " + std::string(v));
        }
      } else if (k == "auth_mode") {
        if (!parse_auth_mode(v, cur.auth_mode)) {
          return make_err(line_no, "invalid upstream.auth_mode: " + std::string(v));
        }
      } else if (k == "weight") {
        std::uint32_t w = 0;
        if (!parse_u32_str(v, w) || w == 0 || w > 10000) {
          return make_err(line_no, "upstream.weight must be in 1..10000");
        }
        cur.weight = w;
      } else if (k == "cooldown_sec") {
        std::uint32_t c = 0;
        if (!parse_u32_str(v, c) || c > 86400) {
          return make_err(line_no, "upstream.cooldown_sec must be in 0..86400");
        }
        cur.cooldown_sec = c;
      } else {
        return make_err(line_no, "unknown upstream key: " + std::string(k));
      }
      continue;
    }

    if (sec == Section::kRoutes) {
      if (in_allowed_tiers_list) {
        if (indent > route_item_indent && trimmed.rfind("- ", 0) == 0) {
          const std::string_view item_val = strip_quotes(trimmed.substr(2));
          UpstreamTrustTier tier{};
          if (!parse_trust_tier(item_val, tier)) {
            return make_err(line_no,
                            "invalid trust_tier in route allowed_tiers: " +
                                std::string(item_val));
          }
          cfg->routes.back().allowed_tiers_mask |= trust_tier_bit(tier);
          continue;
        }
        if (cfg->routes.empty() || cfg->routes.back().allowed_tiers_mask == 0) {
          return make_err(allowed_tiers_decl_line, "route allowed_tiers cannot be empty");
        }
        in_allowed_tiers_list = false;
      }

      std::string_view kv = trimmed;
      if (kv.rfind("- ", 0) == 0 || kv == "-") {
        cfg->routes.emplace_back();
        route_item_indent = indent;
        kv = trim_ws(kv.substr(1));
        if (kv.empty()) {
          continue;
        }
      }
      if (cfg->routes.empty()) {
        return make_err(line_no, "routes entries must start with '- agent: ...'");
      }
      const std::size_t colon = kv.find(':');
      if (colon == std::string_view::npos) {
        return make_err(line_no, "invalid field in routes item");
      }
      const std::string_view k = trim_ws(kv.substr(0, colon));
      const std::string_view raw_v = trim_ws(kv.substr(colon + 1));
      const std::string_view v = strip_quotes(raw_v);
      AgentRouteBinding& cur = cfg->routes.back();

      if (k == "agent") {
        if (!parse_agent_id(v, cur.agent)) {
          return make_err(line_no, "unknown route agent: " + std::string(v));
        }
      } else if (k == "default_upstream") {
        if (v.empty()) {
          return make_err(line_no, "route default_upstream cannot be empty");
        }
        cur.default_upstream_id.assign(v);
        route_refs.push_back(RouteLineRef{line_no, std::string(v)});
      } else if (k == "override_model") {
        cur.override_model.assign(v);
      } else if (k == "reasoning_override_model") {
        cur.reasoning_override_model.assign(v);
      } else if (k == "reasoning_model_suffix") {
        cur.reasoning_model_suffix.assign(v);
      } else if (k == "reasoning_effort_max") {
        if (!v.empty() && !is_valid_reasoning_effort_max(v)) {
          return make_err(
              line_no,
              "invalid route reasoning_effort_max (expected low|medium|high|xhigh): " +
                  std::string(v));
        }
        cur.reasoning_effort_max.assign(v);
      } else if (k == "allowed_tiers") {
        cur.has_explicit_allowed_tiers = true;
        cur.allowed_tiers_mask = 0;
        if (raw_v.empty()) {
          in_allowed_tiers_list = true;
          allowed_tiers_decl_line = line_no;
        } else {
          std::string list_err;
          if (!parse_inline_trust_tier_list(raw_v, cur.allowed_tiers_mask, list_err)) {
            return make_err(line_no, std::move(list_err));
          }
        }
      } else if (k == "confidential_min_tier") {
        if (!parse_trust_tier(v, cur.confidential_min_tier)) {
          return make_err(line_no,
                          "invalid route confidential_min_tier: " + std::string(v));
        }
      } else {
        return make_err(line_no, "unknown route key: " + std::string(k));
      }
      continue;
    }
  }

  if (in_allowed_tiers_list &&
      (cfg->routes.empty() || cfg->routes.back().allowed_tiers_mask == 0)) {
    return make_err(allowed_tiers_decl_line, "route allowed_tiers cannot be empty");
  }

  if (cfg->upstreams.empty()) {
    return make_err(line_no, "policy.yaml must define at least one upstream");
  }
  for (auto& u : cfg->upstreams) {
    if (u.id.empty() || u.host.empty()) {
      return make_err(line_no, "every upstream must specify non-empty id and host");
    }
    // Tier 3 (web_session_sidecar) strictly forbids auth passthrough; enforce replace.
    if (u.trust_tier == UpstreamTrustTier::kWebSessionSidecar &&
        u.auth_mode == UpstreamAuthMode::kPassthrough) {
      u.auth_mode = UpstreamAuthMode::kReplace;
    }
  }

  // Referential integrity validation: every route's default_upstream MUST exist!
  for (const auto& ref : route_refs) {
    if (cfg->find_upstream_by_id(ref.target_id) == nullptr) {
      return make_err(
          ref.line_no,
          "route references non-existent upstream id '" + ref.target_id + "'");
    }
  }

  return PolicyLoadResult{true, 0, {}, std::move(cfg)};
}

RcuGatewayPolicyManager::RcuGatewayPolicyManager(
    std::shared_ptr<const RuntimeGatewayPolicy> initial) noexcept
    : generation_(initial ? initial->generation : 1),
      current_(std::move(initial)) {}

std::shared_ptr<const RuntimeGatewayPolicy>
RcuGatewayPolicyManager::active() const noexcept {
#if defined(__cpp_lib_atomic_shared_ptr) && (__cpp_lib_atomic_shared_ptr >= 201711L)
  return current_.load(std::memory_order_acquire);
#else
  while (spin_.test_and_set(std::memory_order_acquire)) {
  }
  std::shared_ptr<const RuntimeGatewayPolicy> copy = current_;
  spin_.clear(std::memory_order_release);
  return copy;
#endif
}

void RcuGatewayPolicyManager::store_snapshot(
    std::shared_ptr<const RuntimeGatewayPolicy> next) noexcept {
#if defined(__cpp_lib_atomic_shared_ptr) && (__cpp_lib_atomic_shared_ptr >= 201711L)
  current_.store(std::move(next), std::memory_order_release);
#else
  while (spin_.test_and_set(std::memory_order_acquire)) {
  }
  current_ = std::move(next);
  spin_.clear(std::memory_order_release);
#endif
}

std::uint64_t RcuGatewayPolicyManager::rev() const noexcept {
  return generation_.load(std::memory_order_acquire);
}

PolicyLoadResult RcuGatewayPolicyManager::validate_yaml_draft(
    std::string_view yaml_text) const {
  const std::uint64_t preview_gen =
      generation_.load(std::memory_order_acquire) + 1;
  return parse_gateway_policy_yaml(yaml_text, preview_gen);
}

PolicyLoadResult RcuGatewayPolicyManager::reload_from_yaml(
    std::string_view yaml_text,
    const PostParseBinder& binder) {
  return reload_from_yaml_cas(yaml_text, /*expected_rev=*/0, binder);
}

PolicyLoadResult RcuGatewayPolicyManager::reload_from_yaml_cas(
    std::string_view yaml_text,
    std::uint64_t expected_rev,
    const PostParseBinder& binder) {
  const std::uint64_t cur_gen = generation_.load(std::memory_order_acquire);
  if (expected_rev != 0 && cur_gen != expected_rev) {
    return PolicyLoadResult{
        false,
        0,
        "revision_conflict: expected_rev=" + std::to_string(expected_rev) +
            " does not match active rev=" + std::to_string(cur_gen),
        nullptr};
  }
  const std::uint64_t next_gen = cur_gen + 1;
  auto res = parse_gateway_policy_yaml(yaml_text, next_gen);
  if (!res.ok) {
    // TestBrokenFileIsKept: do NOT overwrite current_ or increment generation_!
    return res;
  }
  if (binder && res.policy) {
    auto mutable_copy = std::make_shared<RuntimeGatewayPolicy>(*res.policy);
    std::string bind_err;
    if (!binder(*mutable_copy, bind_err)) {
      return PolicyLoadResult{false, 0, std::move(bind_err), nullptr};
    }
    res.policy = std::move(mutable_copy);
  }
  std::uint64_t cas_expected = cur_gen;
  if (!generation_.compare_exchange_strong(
          cas_expected, next_gen, std::memory_order_acq_rel)) {
    return PolicyLoadResult{
        false,
        0,
        "revision_conflict: concurrent policy update advanced rev to " +
            std::to_string(cas_expected),
        nullptr};
  }
  store_snapshot(res.policy);
  return res;
}

}  // namespace lexweir::policy
