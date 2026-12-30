#pragma once

#include "policy/agent_router.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lexweir::policy {

// Wire contract version for local/enterprise ControlPlane IPC (`lexweird` <-> Qt Studio / CLI).
// Pure C++20 data structures & error codes: zero I/O, zero mutexes, zero RocksDB/Qt dependencies.
inline constexpr std::uint32_t kControlPlaneProtocolVersion = 1;

// Capability negotiation bitmask advertised in ControlStatusResponse::supported_capabilities_mask.
inline constexpr std::uint64_t kCapabilityCoreControlPlane = 1ULL << 0;
inline constexpr std::uint64_t kCapabilityTrafficListQuery = 1ULL << 1;
inline constexpr std::uint64_t kCapabilityCostAndQuotaMetrics = 1ULL << 2;
inline constexpr std::uint64_t kCapabilityRedactedTrafficPipeline = 1ULL << 3;
inline constexpr std::uint64_t kCapabilitySyntheticSelfTestFilter = 1ULL << 4;
inline constexpr std::uint64_t kAllMvp11CapabilitiesMask =
    kCapabilityCoreControlPlane | kCapabilityTrafficListQuery |
    kCapabilityCostAndQuotaMetrics | kCapabilityRedactedTrafficPipeline |
    kCapabilitySyntheticSelfTestFilter;

enum class ControlPlaneOp : std::uint8_t {
  kStatusQuery = 1,
  kValidateDraft = 2,
  kPublishPolicy = 3,
  kSetKillSwitch = 4,
  kProbeUpstream = 5,
  kListFieldPermissions = 6,
  kQueryTrafficList = 7,
  kQueryCostAndQuotaMetrics = 8,
};

[[nodiscard]] constexpr std::string_view control_plane_op_label(
    ControlPlaneOp op) noexcept {
  switch (op) {
    case ControlPlaneOp::kStatusQuery:
      return "status_query";
    case ControlPlaneOp::kValidateDraft:
      return "validate_draft";
    case ControlPlaneOp::kPublishPolicy:
      return "publish_policy";
    case ControlPlaneOp::kSetKillSwitch:
      return "set_kill_switch";
    case ControlPlaneOp::kProbeUpstream:
      return "probe_upstream";
    case ControlPlaneOp::kListFieldPermissions:
      return "list_field_permissions";
    case ControlPlaneOp::kQueryTrafficList:
      return "query_traffic_list";
    case ControlPlaneOp::kQueryCostAndQuotaMetrics:
      return "query_cost_and_quota_metrics";
  }
  return "unknown";
}

enum class ControlPlaneErrorCode : std::uint16_t {
  kOk = 0,
  kInvalidRequest = 1,
  kUnauthorized = 2,
  kPolicySyntaxError = 3,
  kPolicyReferenceError = 4,
  kPolicyConstraintViolation = 5,
  kRevisionConflict = 6,
  kUpstreamNotFound = 7,
  kProbeFailed = 8,
  kGatewayKilled = 9,
  kInternalError = 10,
  kRedactionViolation = 11,
};

[[nodiscard]] constexpr std::string_view control_plane_error_label(
    ControlPlaneErrorCode code) noexcept {
  switch (code) {
    case ControlPlaneErrorCode::kOk:
      return "ok";
    case ControlPlaneErrorCode::kInvalidRequest:
      return "invalid_request";
    case ControlPlaneErrorCode::kUnauthorized:
      return "unauthorized";
    case ControlPlaneErrorCode::kPolicySyntaxError:
      return "policy_syntax_error";
    case ControlPlaneErrorCode::kPolicyReferenceError:
      return "policy_reference_error";
    case ControlPlaneErrorCode::kPolicyConstraintViolation:
      return "policy_constraint_violation";
    case ControlPlaneErrorCode::kRevisionConflict:
      return "revision_conflict";
    case ControlPlaneErrorCode::kUpstreamNotFound:
      return "upstream_not_found";
    case ControlPlaneErrorCode::kProbeFailed:
      return "probe_failed";
    case ControlPlaneErrorCode::kGatewayKilled:
      return "gateway_killed";
    case ControlPlaneErrorCode::kInternalError:
      return "internal_error";
    case ControlPlaneErrorCode::kRedactionViolation:
      return "redaction_violation";
  }
  return "unknown";
}

// Enterprise 3-level field governance model for ControlPlane UI & draft validators:
//   - editable:    user/operator may freely modify the field.
//   - constrained: user may modify only within enterprise bounds (e.g. min trust tier).
//   - locked:      read-only; enforced by enterprise policy and rejected on mutation.
enum class FieldPermissionLevel : std::uint8_t {
  kEditable = 0,
  kConstrained = 1,
  kLocked = 2,
};

[[nodiscard]] constexpr std::string_view field_permission_label(
    FieldPermissionLevel level) noexcept {
  switch (level) {
    case FieldPermissionLevel::kEditable:
      return "editable";
    case FieldPermissionLevel::kConstrained:
      return "constrained";
    case FieldPermissionLevel::kLocked:
      return "locked";
  }
  return "unknown";
}

[[nodiscard]] constexpr bool is_field_mutation_permitted(
    FieldPermissionLevel level) noexcept {
  return level != FieldPermissionLevel::kLocked;
}

struct FieldPermissionDescriptor {
  std::string field_path;
  FieldPermissionLevel level{FieldPermissionLevel::kEditable};
  std::string constraint_summary;
  std::string locked_by;
  std::string reason;
};

struct UpstreamPoolStatusEntry {
  std::string id;
  UpstreamTrustTier trust_tier{UpstreamTrustTier::kPersonalPaid};
  std::uint32_t weight{1};
  std::uint32_t cooldown_sec{60};
  bool in_cooldown{false};
  std::int64_t cooldown_remaining_ms{0};
};

// 1. Status & RCU rev query
struct ControlStatusRequest {
  bool include_upstreams{true};
  bool include_field_permissions{false};
};

struct ControlStatusResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  bool gateway_running{false};
  bool kill_switch_active{false};
  bool audit_only{false};
  bool no_cross_tier_failover{true};
  std::uint64_t active_rev{0};
  std::string listen_host;
  std::uint16_t listen_port{0};
  std::uint64_t total_requests{0};
  std::uint64_t policy_blocked_requests{0};
  std::uint64_t policy_audited_requests{0};
  std::uint64_t kill_switch_rejected_requests{0};
  std::uint64_t supported_capabilities_mask{kAllMvp11CapabilitiesMask};
  std::uint64_t gateway_overhead_p99_us{0};
  std::uint64_t dropped_trace_count{0};
  std::vector<UpstreamPoolStatusEntry> upstreams;
  std::vector<FieldPermissionDescriptor> field_permissions;
};

// 2. Policy draft validation (dry-run; never mutates active RCU snapshot)
struct PolicyDraftValidateRequest {
  std::string yaml_text;
};

struct PolicyDraftValidateResponse {
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::size_t error_line{0};
  std::string error_message;
  std::uint64_t active_rev{0};
};

// 3. Atomic RCU policy publish (supports optional expected_rev optimistic CAS when > 0)
struct PolicyPublishRequest {
  std::string yaml_text;
  std::uint64_t expected_rev{0};
};

struct PolicyPublishResponse {
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::size_t error_line{0};
  std::string error_message;
  std::uint64_t previous_rev{0};
  std::uint64_t published_rev{0};
};

// 4. Lock-free atomic Kill Switch toggle
struct KillSwitchToggleRequest {
  bool active{false};
  std::string reason;
};

struct KillSwitchToggleResponse {
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  bool previous_active{false};
  bool active{false};
  std::uint64_t active_rev{0};
  std::string error_message;
};

// 5. Lightweight liveness / upstream reachability probe
struct ProbeRequest {
  // Empty targets daemon/gateway liveness; non-empty targets a specific upstream id.
  std::string upstream_id;
  std::uint32_t timeout_ms{2000};
};

struct ProbeResponse {
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  bool reachable{false};
  std::uint32_t latency_ms{0};
  std::uint16_t http_status{0};
  std::uint64_t active_rev{0};
  std::string detail;
};

// -----------------------------------------------------------------------------
// MVP 1.1 Redacted Traffic Observability & Cost/Quota Metrics DTOs (Ops 7 & 8)
// Strictly zero plaintext: NEVER carries raw source code, prompts, API keys,
// cookies, or PEM private keys.
// -----------------------------------------------------------------------------

enum class TrafficStatusFilter : std::uint8_t {
  kAll = 0,
  kBlocked = 1,
  kFailover429 = 2,
  kConfidential = 3,
  kSlow = 4,
};

[[nodiscard]] constexpr std::string_view traffic_status_filter_label(
    TrafficStatusFilter filter) noexcept {
  switch (filter) {
    case TrafficStatusFilter::kAll:
      return "all";
    case TrafficStatusFilter::kBlocked:
      return "blocked";
    case TrafficStatusFilter::kFailover429:
      return "failover_429";
    case TrafficStatusFilter::kConfidential:
      return "confidential";
    case TrafficStatusFilter::kSlow:
      return "slow";
  }
  return "all";
}

enum class MetricsTimeWindow : std::uint8_t {
  kLast24Hours = 0,
  kLast7Days = 1,
  kLast30Days = 2,
};

[[nodiscard]] constexpr std::string_view metrics_time_window_label(
    MetricsTimeWindow w) noexcept {
  switch (w) {
    case MetricsTimeWindow::kLast24Hours:
      return "24h";
    case MetricsTimeWindow::kLast7Days:
      return "7d";
    case MetricsTimeWindow::kLast30Days:
      return "30d";
  }
  return "24h";
}

[[nodiscard]] constexpr std::int64_t metrics_time_window_ms(
    MetricsTimeWindow w) noexcept {
  switch (w) {
    case MetricsTimeWindow::kLast24Hours:
      return 24LL * 60LL * 60LL * 1000LL;
    case MetricsTimeWindow::kLast7Days:
      return 7LL * 24LL * 60LL * 60LL * 1000LL;
    case MetricsTimeWindow::kLast30Days:
      return 30LL * 24LL * 60LL * 60LL * 1000LL;
  }
  return 24LL * 60LL * 60LL * 1000LL;
}

enum class MetricsGroupBy : std::uint8_t {
  kTier = 0,
  kAgent = 1,
  kUpstream = 2,
};

[[nodiscard]] constexpr std::string_view metrics_group_by_label(
    MetricsGroupBy g) noexcept {
  switch (g) {
    case MetricsGroupBy::kTier:
      return "tier";
    case MetricsGroupBy::kAgent:
      return "agent";
    case MetricsGroupBy::kUpstream:
      return "upstream";
  }
  return "tier";
}

// ISO C++20 128-bit unsigned arithmetic helper (avoids non-standard __int128
// under -Wpedantic and MSVC) for exact largest-remainder conservation math.
struct ConservedUint128 {
  std::uint64_t hi{0};
  std::uint64_t lo{0};

  [[nodiscard]] static constexpr ConservedUint128 mul_u64(
      std::uint64_t a,
      std::uint64_t b) noexcept {
    const std::uint64_t a_lo = a & 0xFFFFFFFFULL;
    const std::uint64_t a_hi = a >> 32;
    const std::uint64_t b_lo = b & 0xFFFFFFFFULL;
    const std::uint64_t b_hi = b >> 32;
    const std::uint64_t p0 = a_lo * b_lo;
    const std::uint64_t p1 = a_lo * b_hi;
    const std::uint64_t p2 = a_hi * b_lo;
    const std::uint64_t p3 = a_hi * b_hi;
    const std::uint64_t mid =
        (p0 >> 32) + (p1 & 0xFFFFFFFFULL) + (p2 & 0xFFFFFFFFULL);
    const std::uint64_t out_hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
    const std::uint64_t out_lo = (p0 & 0xFFFFFFFFULL) | (mid << 32);
    return ConservedUint128{out_hi, out_lo};
  }

  constexpr void add_u64(std::uint64_t v) noexcept {
    const std::uint64_t next = lo + v;
    if (next < lo) {
      ++hi;
    }
    lo = next;
  }

  [[nodiscard]] constexpr bool is_zero() const noexcept {
    return hi == 0 && lo == 0;
  }

  [[nodiscard]] constexpr bool operator>(const ConservedUint128& o) const noexcept {
    return (hi != o.hi) ? (hi > o.hi) : (lo > o.lo);
  }

  [[nodiscard]] constexpr bool operator!=(const ConservedUint128& o) const noexcept {
    return hi != o.hi || lo != o.lo;
  }

  static constexpr void divmod(ConservedUint128 num,
                               ConservedUint128 den,
                               ConservedUint128& q_out,
                               ConservedUint128& r_out) noexcept {
    q_out = ConservedUint128{0, 0};
    r_out = ConservedUint128{0, 0};
    if (den.is_zero()) {
      return;
    }
    for (int bit = 127; bit >= 0; --bit) {
      r_out.hi = (r_out.hi << 1) | (r_out.lo >> 63);
      r_out.lo <<= 1;
      const std::uint64_t cur_bit =
          (bit >= 64) ? ((num.hi >> (bit - 64)) & 1ULL)
                      : ((num.lo >> bit) & 1ULL);
      r_out.lo |= cur_bit;
      if (!(den > r_out)) {
        const std::uint64_t borrow = (r_out.lo < den.lo) ? 1ULL : 0ULL;
        r_out.lo -= den.lo;
        r_out.hi -= den.hi + borrow;
        if (bit >= 64) {
          q_out.hi |= (1ULL << (bit - 64));
        } else {
          q_out.lo |= (1ULL << bit);
        }
      }
    }
  }
};

// Largest-remainder exact integer proportional allocator:
// Given non-negative weights and a target total, guarantees sum(out) == target_total
// when sum(weights) > 0, and all zeros when sum(weights) == 0.
template <std::size_t N>
[[nodiscard]] inline std::array<std::uint64_t, N> distribute_conserved_u64(
    const std::array<std::uint64_t, N>& weights,
    std::uint64_t target_total) noexcept {
  std::array<std::uint64_t, N> out{};
  ConservedUint128 sum_w{};
  for (std::size_t i = 0; i < N; ++i) {
    sum_w.add_u64(weights[i]);
  }
  if (sum_w.is_zero() || target_total == 0) {
    return out;
  }

  std::array<ConservedUint128, N> remainders{};
  std::uint64_t assigned = 0;
  for (std::size_t i = 0; i < N; ++i) {
    const ConservedUint128 num =
        ConservedUint128::mul_u64(weights[i], target_total);
    ConservedUint128 q{};
    ConservedUint128 r{};
    ConservedUint128::divmod(num, sum_w, q, r);
    out[i] = q.lo;
    remainders[i] = r;
    assigned += q.lo;
  }

  std::array<std::size_t, N> order{};
  for (std::size_t i = 0; i < N; ++i) {
    order[i] = i;
  }
  std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
    if (remainders[a] != remainders[b]) {
      return remainders[a] > remainders[b];
    }
    if (weights[a] != weights[b]) {
      return weights[a] > weights[b];
    }
    return a < b;
  });

  const std::uint64_t deficit =
      (target_total > assigned) ? (target_total - assigned) : 0;
  for (std::uint64_t k = 0; k < deficit && k < N; ++k) {
    ++out[order[static_cast<std::size_t>(k)]];
  }
  return out;
}

// Dynamic-size conserved basis-points allocator (sum == 10000 when sum(weights) > 0).
[[nodiscard]] inline std::vector<std::uint32_t> compute_conserved_ratio_bps_vec(
    const std::vector<std::uint64_t>& weights) {
  const std::size_t n = weights.size();
  std::vector<std::uint32_t> out(n, 0);
  ConservedUint128 sum_w{};
  for (std::uint64_t w : weights) {
    sum_w.add_u64(w);
  }
  if (sum_w.is_zero()) {
    return out;
  }

  std::vector<ConservedUint128> remainders(n);
  std::uint32_t assigned = 0;
  for (std::size_t i = 0; i < n; ++i) {
    const ConservedUint128 num =
        ConservedUint128::mul_u64(weights[i], 10000ULL);
    ConservedUint128 q{};
    ConservedUint128 r{};
    ConservedUint128::divmod(num, sum_w, q, r);
    out[i] = static_cast<std::uint32_t>(q.lo);
    remainders[i] = r;
    assigned += out[i];
  }

  std::vector<std::size_t> order(n, 0);
  for (std::size_t i = 0; i < n; ++i) {
    order[i] = i;
  }
  std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
    if (remainders[a] != remainders[b]) {
      return remainders[a] > remainders[b];
    }
    if (weights[a] != weights[b]) {
      return weights[a] > weights[b];
    }
    return a < b;
  });

  const std::uint32_t deficit = (10000u > assigned) ? (10000u - assigned) : 0u;
  for (std::uint32_t k = 0; k < deficit && k < n; ++k) {
    ++out[order[k]];
  }
  return out;
}

template <std::size_t N>
[[nodiscard]] inline std::array<std::uint32_t, N> compute_conserved_ratio_bps(
    const std::array<std::uint64_t, N>& weights) noexcept {
  const auto dist = distribute_conserved_u64<N>(weights, 10000ULL);
  std::array<std::uint32_t, N> out{};
  for (std::size_t i = 0; i < N; ++i) {
    out[i] = static_cast<std::uint32_t>(dist[i]);
  }
  return out;
}

// Per-request redacted traffic summary persisted in cf_traffic_redacted and returned by Op 7.
struct TrafficTraceSummary {
  std::uint64_t seq{0};
  std::int64_t timestamp_unix_ms{0};
  std::uint64_t policy_rev{0};

  // Full RouteDecision observability fields
  bool allowed{true};
  std::uint16_t reject_http_status{0};
  std::string reject_code;
  bool audit_logged_confidential{false};
  AgentId agent{AgentId::kUnknown};
  WireProto ingress_proto{WireProto::kOpenAiChat};
  WireProto egress_proto{WireProto::kOpenAiChat};
  UpstreamToolMode tool_mode{UpstreamToolMode::kNative};
  UpstreamAuthMode effective_auth_mode{UpstreamAuthMode::kPassthrough};
  bool strip_client_credentials{false};
  std::string stripped_subpath;
  std::string forwarded_target;

  // Upstream selection, Trust-Tier & 429 Failover metadata
  std::string upstream_id;
  UpstreamTrustTier trust_tier{UpstreamTrustTier::kPersonalPaid};
  bool failed_over{false};
  bool same_tier_failover{false};
  std::string failover_from_upstream;
  bool blocked_cross_tier{false};
  std::uint16_t http_status{0};

  // Request/response model & reasoning effort mapping
  std::string model_in;
  std::string model_out;
  std::string effort_in;
  std::string effort_out;

  // Security & synthetic self-test metadata (header NAMES only; never values)
  std::vector<std::string> stripped_headers;
  ConfidentialRuleKind confidential_rule_kind{ConfidentialRuleKind::kNone};
  bool synthetic_self_test{false};

  // Latency & zero-overhead telemetry
  std::uint64_t gateway_overhead_us{0};
  std::uint64_t ttft_ms{0};
  std::uint64_t total_ms{0};

  // Upstream SSE / non-streaming usage counters
  std::uint64_t prompt_tokens{0};
  std::uint64_t completion_tokens{0};
  std::uint64_t reasoning_tokens{0};
  std::uint64_t cache_read_tokens{0};
  std::uint64_t total_tokens{0};

  // Request structural block byte counts (zero prompt plaintext)
  std::uint64_t system_bytes{0};
  std::uint64_t tools_bytes{0};
  std::uint64_t history_bytes{0};
  std::uint64_t current_turn_bytes{0};

  std::uint32_t shimmed_tool_calls{0};
};

// 7. Redacted traffic trace list query with agent/status/synthetic filters & cursor pagination
struct TrafficListQueryRequest {
  // AgentId::kUnknown queries across all agents.
  AgentId agent_filter{AgentId::kUnknown};
  TrafficStatusFilter status_filter{TrafficStatusFilter::kAll};
  bool hide_synthetic{false};
  // Pagination cursor: return traces strictly older than after_seq (0 = newest page).
  std::uint64_t after_seq{0};
  std::uint32_t limit{50};
  // Slow-request threshold in ms when status_filter == kSlow.
  std::uint64_t slow_threshold_ms{3000};
};

struct TrafficListQueryResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  std::uint64_t total_matched{0};
  std::uint64_t next_after_seq{0};
  bool has_more{false};
  std::uint64_t dropped_trace_count{0};
  std::vector<TrafficTraceSummary> items;
};

struct PromptCompositionBreakdown {
  std::uint64_t system_bytes{0};
  std::uint64_t tools_bytes{0};
  std::uint64_t history_bytes{0};
  std::uint64_t current_turn_bytes{0};
  std::uint64_t system_tokens{0};
  std::uint64_t tools_tokens{0};
  std::uint64_t history_tokens{0};
  std::uint64_t current_turn_tokens{0};
  std::uint32_t system_pct_bps{0};
  std::uint32_t tools_pct_bps{0};
  std::uint32_t history_pct_bps{0};
  std::uint32_t current_turn_pct_bps{0};
  double system_pct{0.0};
  double tools_pct{0.0};
  double history_pct{0.0};
  double current_turn_pct{0.0};
};

inline void finalize_prompt_composition_breakdown(
    PromptCompositionBreakdown& b) noexcept {
  const std::array<std::uint64_t, 4> token_weights = {
      b.system_tokens,
      b.tools_tokens,
      b.history_tokens,
      b.current_turn_tokens,
  };
  const std::uint64_t tok_sum =
      token_weights[0] + token_weights[1] + token_weights[2] + token_weights[3];
  const std::array<std::uint64_t, 4> byte_weights = {
      b.system_bytes,
      b.tools_bytes,
      b.history_bytes,
      b.current_turn_bytes,
  };
  const auto bps = compute_conserved_ratio_bps<4>(
      tok_sum > 0 ? token_weights : byte_weights);
  b.system_pct_bps = bps[0];
  b.tools_pct_bps = bps[1];
  b.history_pct_bps = bps[2];
  b.current_turn_pct_bps = bps[3];
  b.system_pct = static_cast<double>(bps[0]) / 100.0;
  b.tools_pct = static_cast<double>(bps[1]) / 100.0;
  b.history_pct = static_cast<double>(bps[2]) / 100.0;
  b.current_turn_pct = static_cast<double>(bps[3]) / 100.0;
}

struct TierDistributionEntry {
  UpstreamTrustTier trust_tier{UpstreamTrustTier::kPersonalPaid};
  std::uint64_t request_count{0};
  std::uint64_t prompt_tokens{0};
  std::uint64_t completion_tokens{0};
  std::uint64_t reasoning_tokens{0};
  std::uint64_t cache_read_tokens{0};
  std::uint64_t total_tokens{0};
  std::uint32_t token_share_bps{0};
  double token_share_pct{0.0};
};

struct AgentPromptBreakdownEntry {
  AgentId agent{AgentId::kUnknown};
  std::uint64_t request_count{0};
  std::uint64_t prompt_tokens{0};
  std::uint64_t completion_tokens{0};
  std::uint64_t reasoning_tokens{0};
  std::uint64_t total_tokens{0};
  PromptCompositionBreakdown composition{};
};

struct MetricsGroupEntry {
  std::string group_key;
  std::uint64_t request_count{0};
  std::uint64_t blocked_count{0};
  std::uint64_t upstream_429_count{0};
  std::uint64_t failover_attempts{0};
  std::uint64_t failover_successes{0};
  std::uint64_t prompt_tokens{0};
  std::uint64_t completion_tokens{0};
  std::uint64_t reasoning_tokens{0};
  std::uint64_t cache_read_tokens{0};
  std::uint64_t total_tokens{0};
  std::uint32_t token_share_bps{0};
  double token_share_pct{0.0};
  PromptCompositionBreakdown composition{};
};

// 8. Token composition, 4-tier distribution & 429 same-tier failover metrics query
struct CostAndQuotaMetricsRequest {
  MetricsTimeWindow window{MetricsTimeWindow::kLast24Hours};
  MetricsGroupBy group_by{MetricsGroupBy::kTier};
  bool hide_synthetic{true};
  std::int64_t now_unix_ms_override{0};
};

struct CostAndQuotaMetricsResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  MetricsTimeWindow window{MetricsTimeWindow::kLast24Hours};
  MetricsGroupBy group_by{MetricsGroupBy::kTier};
  std::uint64_t total_requests{0};
  std::uint64_t blocked_requests{0};
  std::uint64_t confidential_requests{0};
  std::uint64_t upstream_429_count{0};
  std::uint64_t same_tier_failover_attempts{0};
  std::uint64_t same_tier_failover_successes{0};
  std::uint32_t same_tier_failover_success_rate_bps{0};
  double same_tier_failover_success_rate_pct{0.0};
  std::uint64_t total_prompt_tokens{0};
  std::uint64_t total_completion_tokens{0};
  std::uint64_t total_reasoning_tokens{0};
  std::uint64_t total_cache_read_tokens{0};
  std::uint64_t total_tokens{0};
  std::uint64_t gateway_overhead_p99_us{0};
  PromptCompositionBreakdown overall_composition{};
  std::vector<TierDistributionEntry> tier_distribution;
  std::vector<AgentPromptBreakdownEntry> agent_breakdowns;
  std::vector<MetricsGroupEntry> groups;
};

}  // namespace lexweir::policy
