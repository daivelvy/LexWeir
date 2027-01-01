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

// MVP 1.2 capability negotiation bits (Op 9..19 & SPSC zero-plaintext bridge).
// Legacy clients/servers negotiate via bitwise AND and fail gracefully with
// ControlPlaneErrorCode::kUnsupportedCapability instead of crashing.
inline constexpr std::uint64_t kCapabilitySpscRedactionBridge = 1ULL << 5;
inline constexpr std::uint64_t kCapabilityTrafficXRayDetail = 1ULL << 6;
inline constexpr std::uint64_t kCapabilitySandboxXRay = 1ULL << 7;
inline constexpr std::uint64_t kCapabilityAuditChainVerify = 1ULL << 8;
inline constexpr std::uint64_t kCapabilityComplianceBundleExport = 1ULL << 9;
inline constexpr std::uint64_t kCapabilityPolicyBlastRadius = 1ULL << 10;
inline constexpr std::uint64_t kCapabilityFleetDriftReconcile = 1ULL << 11;
inline constexpr std::uint64_t kCapabilitySanitizedReproBundle = 1ULL << 12;

// Default capabilities active once the MVP 1.2 contract, SPSC bridge & X-Ray detail
// storage are enabled (feature handlers Op 10..19 advertise their bits when wired).
inline constexpr std::uint64_t kMvp12BridgeCapabilitiesMask =
    kAllMvp11CapabilitiesMask | kCapabilitySpscRedactionBridge |
    kCapabilityTrafficXRayDetail;

inline constexpr std::uint64_t kAllMvp12CapabilitiesMask =
    kAllMvp11CapabilitiesMask | kCapabilitySpscRedactionBridge |
    kCapabilityTrafficXRayDetail | kCapabilitySandboxXRay |
    kCapabilityAuditChainVerify | kCapabilityComplianceBundleExport |
    kCapabilityPolicyBlastRadius | kCapabilityFleetDriftReconcile |
    kCapabilitySanitizedReproBundle;

enum class ControlPlaneOp : std::uint8_t {
  kStatusQuery = 1,
  kValidateDraft = 2,
  kPublishPolicy = 3,
  kSetKillSwitch = 4,
  kProbeUpstream = 5,
  kListFieldPermissions = 6,
  kQueryTrafficList = 7,
  kQueryCostAndQuotaMetrics = 8,
  // MVP 1.2 ControlPlane IPC extensions (Op 9..19)
  kQueryTrafficXRayDetail = 9,
  kRunSandboxXRay = 10,
  kQueryAuditChain = 11,
  kVerifyAuditChain = 12,
  kExportComplianceBundle = 13,
  kSimulatePolicyBlastRadius = 14,
  kQueryFleetDriftStatus = 15,
  kSendReconcileInvite = 16,
  kRespondReconcileInvite = 17,
  kExportSanitizedReproBundle = 18,
  kReplaySanitizedReproBundle = 19,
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
    case ControlPlaneOp::kQueryTrafficXRayDetail:
      return "query_traffic_xray_detail";
    case ControlPlaneOp::kRunSandboxXRay:
      return "run_sandbox_xray";
    case ControlPlaneOp::kQueryAuditChain:
      return "query_audit_chain";
    case ControlPlaneOp::kVerifyAuditChain:
      return "verify_audit_chain";
    case ControlPlaneOp::kExportComplianceBundle:
      return "export_compliance_bundle";
    case ControlPlaneOp::kSimulatePolicyBlastRadius:
      return "simulate_policy_blast_radius";
    case ControlPlaneOp::kQueryFleetDriftStatus:
      return "query_fleet_drift_status";
    case ControlPlaneOp::kSendReconcileInvite:
      return "send_reconcile_invite";
    case ControlPlaneOp::kRespondReconcileInvite:
      return "respond_reconcile_invite";
    case ControlPlaneOp::kExportSanitizedReproBundle:
      return "export_sanitized_repro_bundle";
    case ControlPlaneOp::kReplaySanitizedReproBundle:
      return "replay_sanitized_repro_bundle";
  }
  return "unknown";
}

[[nodiscard]] constexpr bool parse_control_plane_op(
    std::string_view label,
    ControlPlaneOp& op_out) noexcept {
  if (label == "status_query") {
    op_out = ControlPlaneOp::kStatusQuery;
    return true;
  }
  if (label == "validate_draft") {
    op_out = ControlPlaneOp::kValidateDraft;
    return true;
  }
  if (label == "publish_policy") {
    op_out = ControlPlaneOp::kPublishPolicy;
    return true;
  }
  if (label == "set_kill_switch") {
    op_out = ControlPlaneOp::kSetKillSwitch;
    return true;
  }
  if (label == "probe_upstream") {
    op_out = ControlPlaneOp::kProbeUpstream;
    return true;
  }
  if (label == "list_field_permissions") {
    op_out = ControlPlaneOp::kListFieldPermissions;
    return true;
  }
  if (label == "query_traffic_list") {
    op_out = ControlPlaneOp::kQueryTrafficList;
    return true;
  }
  if (label == "query_cost_and_quota_metrics") {
    op_out = ControlPlaneOp::kQueryCostAndQuotaMetrics;
    return true;
  }
  if (label == "query_traffic_xray_detail") {
    op_out = ControlPlaneOp::kQueryTrafficXRayDetail;
    return true;
  }
  if (label == "run_sandbox_xray") {
    op_out = ControlPlaneOp::kRunSandboxXRay;
    return true;
  }
  if (label == "query_audit_chain") {
    op_out = ControlPlaneOp::kQueryAuditChain;
    return true;
  }
  if (label == "verify_audit_chain") {
    op_out = ControlPlaneOp::kVerifyAuditChain;
    return true;
  }
  if (label == "export_compliance_bundle") {
    op_out = ControlPlaneOp::kExportComplianceBundle;
    return true;
  }
  if (label == "simulate_policy_blast_radius") {
    op_out = ControlPlaneOp::kSimulatePolicyBlastRadius;
    return true;
  }
  if (label == "query_fleet_drift_status") {
    op_out = ControlPlaneOp::kQueryFleetDriftStatus;
    return true;
  }
  if (label == "send_reconcile_invite") {
    op_out = ControlPlaneOp::kSendReconcileInvite;
    return true;
  }
  if (label == "respond_reconcile_invite") {
    op_out = ControlPlaneOp::kRespondReconcileInvite;
    return true;
  }
  if (label == "export_sanitized_repro_bundle") {
    op_out = ControlPlaneOp::kExportSanitizedReproBundle;
    return true;
  }
  if (label == "replay_sanitized_repro_bundle") {
    op_out = ControlPlaneOp::kReplaySanitizedReproBundle;
    return true;
  }
  return false;
}

[[nodiscard]] constexpr std::uint64_t required_capability_for_op(
    ControlPlaneOp op) noexcept {
  switch (op) {
    case ControlPlaneOp::kStatusQuery:
    case ControlPlaneOp::kValidateDraft:
    case ControlPlaneOp::kPublishPolicy:
    case ControlPlaneOp::kSetKillSwitch:
    case ControlPlaneOp::kProbeUpstream:
    case ControlPlaneOp::kListFieldPermissions:
      return kCapabilityCoreControlPlane;
    case ControlPlaneOp::kQueryTrafficList:
      return kCapabilityTrafficListQuery;
    case ControlPlaneOp::kQueryCostAndQuotaMetrics:
      return kCapabilityCostAndQuotaMetrics;
    case ControlPlaneOp::kQueryTrafficXRayDetail:
      return kCapabilityTrafficXRayDetail;
    case ControlPlaneOp::kRunSandboxXRay:
      return kCapabilitySandboxXRay;
    case ControlPlaneOp::kQueryAuditChain:
    case ControlPlaneOp::kVerifyAuditChain:
      return kCapabilityAuditChainVerify;
    case ControlPlaneOp::kExportComplianceBundle:
      return kCapabilityComplianceBundleExport;
    case ControlPlaneOp::kSimulatePolicyBlastRadius:
      return kCapabilityPolicyBlastRadius;
    case ControlPlaneOp::kQueryFleetDriftStatus:
    case ControlPlaneOp::kSendReconcileInvite:
    case ControlPlaneOp::kRespondReconcileInvite:
      return kCapabilityFleetDriftReconcile;
    case ControlPlaneOp::kExportSanitizedReproBundle:
    case ControlPlaneOp::kReplaySanitizedReproBundle:
      return kCapabilitySanitizedReproBundle;
  }
  return 0ULL;
}

[[nodiscard]] constexpr std::uint64_t negotiate_capabilities_mask(
    std::uint64_t client_mask,
    std::uint64_t server_mask) noexcept {
  return client_mask & server_mask;
}

[[nodiscard]] constexpr bool is_op_supported(
    std::uint64_t capabilities_mask,
    ControlPlaneOp op) noexcept {
  const std::uint64_t required = required_capability_for_op(op);
  return required != 0ULL && ((capabilities_mask & required) == required);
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
  // MVP 1.2 locked error codes (11..13)
  kAuditChainBroken = 11,
  kPlaintextLeakBlocked = 12,
  kUnsupportedCapability = 13,
  // Preserved MVP 1.1 label compatibility
  kRedactionViolation = 14,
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
    case ControlPlaneErrorCode::kAuditChainBroken:
      return "audit_chain_broken";
    case ControlPlaneErrorCode::kPlaintextLeakBlocked:
      return "plaintext_leak_blocked";
    case ControlPlaneErrorCode::kUnsupportedCapability:
      return "unsupported_capability";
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
  std::uint64_t supported_capabilities_mask{kMvp12BridgeCapabilitiesMask};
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

// -----------------------------------------------------------------------------
// MVP 1.2 Zero-Plaintext Redaction, Restoration, Wipe, Slimming, Audit & Fleet
// ControlPlane DTOs (Ops 9..19)
// Pure C++20 header contract: zero I/O, zero L1A/L2/RocksDB/Qt dependencies.
// -----------------------------------------------------------------------------

inline constexpr std::size_t kVaultSlotIdLength = 16;  // "__LEXW_SEC_XXXX_"

// Mirrors L1A pipeline::SecretDetectorKind (locked via static_assert in L3/L4).
enum class VaultDetectorKind : std::uint8_t {
  kProviderApiKey = 0,
  kJwtToken = 1,
  kPemPrivateKey = 2,
  kConnectionStringCredential = 3,
  kBearerToken = 4,
  kGenericAssignment = 5,
  kManualRegistration = 6,
};

[[nodiscard]] constexpr std::string_view vault_detector_kind_label(
    VaultDetectorKind kind) noexcept {
  switch (kind) {
    case VaultDetectorKind::kProviderApiKey:
      return "provider_api_key";
    case VaultDetectorKind::kJwtToken:
      return "jwt_token";
    case VaultDetectorKind::kPemPrivateKey:
      return "pem_private_key";
    case VaultDetectorKind::kConnectionStringCredential:
      return "connection_string_credential";
    case VaultDetectorKind::kBearerToken:
      return "bearer_token";
    case VaultDetectorKind::kGenericAssignment:
      return "generic_assignment";
    case VaultDetectorKind::kManualRegistration:
      return "manual_registration";
  }
  return "unknown";
}

[[nodiscard]] constexpr bool parse_vault_detector_kind(
    std::string_view label,
    VaultDetectorKind& out) noexcept {
  if (label == "provider_api_key") {
    out = VaultDetectorKind::kProviderApiKey;
    return true;
  }
  if (label == "jwt_token") {
    out = VaultDetectorKind::kJwtToken;
    return true;
  }
  if (label == "pem_private_key") {
    out = VaultDetectorKind::kPemPrivateKey;
    return true;
  }
  if (label == "connection_string_credential") {
    out = VaultDetectorKind::kConnectionStringCredential;
    return true;
  }
  if (label == "bearer_token") {
    out = VaultDetectorKind::kBearerToken;
    return true;
  }
  if (label == "generic_assignment") {
    out = VaultDetectorKind::kGenericAssignment;
    return true;
  }
  if (label == "manual_registration") {
    out = VaultDetectorKind::kManualRegistration;
    return true;
  }
  return false;
}

// Mirrors L1A pipeline::CharsetClass (locked via static_assert in L3/L4).
enum class VaultCharsetClass : std::uint8_t {
  kHex = 0,
  kBase64 = 1,
  kMixed = 2,
};

[[nodiscard]] constexpr std::string_view vault_charset_class_label(
    VaultCharsetClass cls) noexcept {
  switch (cls) {
    case VaultCharsetClass::kHex:
      return "hex";
    case VaultCharsetClass::kBase64:
      return "base64";
    case VaultCharsetClass::kMixed:
      return "mixed";
  }
  return "mixed";
}

[[nodiscard]] constexpr bool parse_vault_charset_class(
    std::string_view label,
    VaultCharsetClass& out) noexcept {
  if (label == "hex") {
    out = VaultCharsetClass::kHex;
    return true;
  }
  if (label == "base64") {
    out = VaultCharsetClass::kBase64;
    return true;
  }
  if (label == "mixed") {
    out = VaultCharsetClass::kMixed;
    return true;
  }
  return false;
}

// Mirrors L1A pipeline::SlimmingFallbackReason (locked via static_assert in L3/L4).
enum class SlimmingFallbackCode : std::uint8_t {
  kNone = 0,
  kParseError = 1,
  kTimeout = 2,
  kBudgetExceeded = 3,
  kOutputNotSmaller = 4,
  kDisabled = 5,
};

[[nodiscard]] constexpr std::string_view slimming_fallback_code_label(
    SlimmingFallbackCode code) noexcept {
  switch (code) {
    case SlimmingFallbackCode::kNone:
      return "none";
    case SlimmingFallbackCode::kParseError:
      return "parse_error";
    case SlimmingFallbackCode::kTimeout:
      return "timeout";
    case SlimmingFallbackCode::kBudgetExceeded:
      return "budget_exceeded";
    case SlimmingFallbackCode::kOutputNotSmaller:
      return "output_not_smaller";
    case SlimmingFallbackCode::kDisabled:
      return "disabled";
  }
  return "unknown";
}

[[nodiscard]] constexpr bool parse_slimming_fallback_code(
    std::string_view label,
    SlimmingFallbackCode& out) noexcept {
  if (label == "none" || label.empty()) {
    out = SlimmingFallbackCode::kNone;
    return true;
  }
  if (label == "parse_error") {
    out = SlimmingFallbackCode::kParseError;
    return true;
  }
  if (label == "timeout") {
    out = SlimmingFallbackCode::kTimeout;
    return true;
  }
  if (label == "budget_exceeded") {
    out = SlimmingFallbackCode::kBudgetExceeded;
    return true;
  }
  if (label == "output_not_smaller") {
    out = SlimmingFallbackCode::kOutputNotSmaller;
    return true;
  }
  if (label == "disabled") {
    out = SlimmingFallbackCode::kDisabled;
    return true;
  }
  return false;
}

// Mirrors L2 audit::AuditVerifyFailure (locked via static_assert in L4).
enum class AuditChainVerifyStatus : std::uint8_t {
  kOk = 0,
  kInvalidKey = 1,
  kMalformedJson = 2,
  kInvalidField = 3,
  kNonCanonicalFormat = 4,
  kPrevHmacMismatch = 5,
  kSequenceMismatch = 6,
  kHmacMismatch = 7,
};

[[nodiscard]] constexpr std::string_view audit_chain_verify_status_label(
    AuditChainVerifyStatus code) noexcept {
  switch (code) {
    case AuditChainVerifyStatus::kOk:
      return "ok";
    case AuditChainVerifyStatus::kInvalidKey:
      return "invalid_key";
    case AuditChainVerifyStatus::kMalformedJson:
      return "malformed_json";
    case AuditChainVerifyStatus::kInvalidField:
      return "invalid_field";
    case AuditChainVerifyStatus::kNonCanonicalFormat:
      return "non_canonical_format";
    case AuditChainVerifyStatus::kPrevHmacMismatch:
      return "prev_hmac_mismatch";
    case AuditChainVerifyStatus::kSequenceMismatch:
      return "sequence_mismatch";
    case AuditChainVerifyStatus::kHmacMismatch:
      return "hmac_mismatch";
  }
  return "unknown";
}

// Validates fixed 16-byte `__LEXW_SEC_XXXX_` slot IDs.
[[nodiscard]] constexpr bool is_valid_vault_slot_id(
    std::string_view slot_id) noexcept {
  if (slot_id.size() != kVaultSlotIdLength) {
    return false;
  }
  constexpr std::string_view kPrefix = "__LEXW_SEC_";
  for (std::size_t i = 0; i < kPrefix.size(); ++i) {
    if (slot_id[i] != kPrefix[i]) {
      return false;
    }
  }
  for (std::size_t i = 11; i < 15; ++i) {
    const char c = slot_id[i];
    const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                     (c >= 'A' && c <= 'F');
    if (!hex) {
      return false;
    }
  }
  return slot_id[15] == '_';
}

// Canonical zero-plaintext secret masking rule:
//   - plaintext.size() <= 8 -> strictly "****"
//   - plaintext.size() > 8  -> "****" + last 4 printable non-whitespace ASCII bytes
//                              (falls back to "****" if tail has control/whitespace bytes)
[[nodiscard]] inline std::string format_masked_secret_preview(
    std::string_view plaintext) {
  if (plaintext.size() <= 8) {
    return "****";
  }
  const std::string_view tail = plaintext.substr(plaintext.size() - 4);
  for (unsigned char c : tail) {
    if (c < 0x21 || c > 0x7E) {
      return "****";
    }
  }
  std::string out;
  out.reserve(8);
  out.append("****");
  out.append(tail);
  return out;
}

// Enforces canonical masked_preview invariants:
//   - MUST be either exact "****" (4B) or "****" + 4 printable non-whitespace ASCII chars (8B).
//   - If original_byte_len > 0 && original_byte_len <= 8, MUST be exact "****".
//   - Never accepts unmasked prefixes (sk-, ghp_, AKIA, PEM, etc.) or >8B previews.
[[nodiscard]] constexpr bool is_valid_masked_preview(
    std::string_view preview,
    std::uint32_t original_byte_len = 0) noexcept {
  if (preview.size() != 4 && preview.size() != 8) {
    return false;
  }
  if (preview[0] != '*' || preview[1] != '*' || preview[2] != '*' ||
      preview[3] != '*') {
    return false;
  }
  if (original_byte_len > 0 && original_byte_len <= 8) {
    return preview.size() == 4;
  }
  if (preview.size() == 4) {
    return true;
  }
  for (std::size_t i = 4; i < 8; ++i) {
    const unsigned char c = static_cast<unsigned char>(preview[i]);
    if (c < 0x21 || c > 0x7E) {
      return false;
    }
  }
  return true;
}

namespace detail {
template <typename T>
concept HasPlaintextMember = requires(const T& v) { v.plaintext; };
template <typename T>
concept HasRawSecretMember = requires(const T& v) { v.raw_secret; };
template <typename T>
concept HasSecretValueMember = requires(const T& v) { v.secret_value; };
}  // namespace detail

// Zero-plaintext SecretVault slot summary (compile-time locked against plaintext fields).
struct VaultSlotSummary {
  std::string slot_id;  // "__LEXW_SEC_XXXX_"
  VaultDetectorKind detector_kind{VaultDetectorKind::kGenericAssignment};
  VaultCharsetClass charset_class{VaultCharsetClass::kMixed};
  double shannon_entropy{0.0};
  std::string masked_preview;  // Strictly "****" (<=8B) or "****XXXX" (>8B)
  std::uint32_t original_byte_len{0};
  std::uint32_t occurrences{0};
};

static_assert(!detail::HasPlaintextMember<VaultSlotSummary>,
              "VaultSlotSummary MUST NEVER declare a `plaintext` field.");
static_assert(!detail::HasRawSecretMember<VaultSlotSummary>,
              "VaultSlotSummary MUST NEVER declare a `raw_secret` field.");
static_assert(!detail::HasSecretValueMember<VaultSlotSummary>,
              "VaultSlotSummary MUST NEVER declare a `secret_value` field.");

// 4-channel dual-layer SSE HoldBackRestorer statistics (zero plaintext).
struct HoldBackRestorerStats {
  std::uint64_t total_restored{0};
  std::uint64_t anthropic_text_delta_restored{0};
  std::uint64_t anthropic_input_json_delta_restored{0};
  std::uint64_t openai_delta_content_restored{0};
  std::uint64_t openai_function_arguments_restored{0};
  std::uint64_t unknown_placeholders_passthrough{0};
  std::uint64_t holdback_flushes{0};
  std::uint32_t max_hold_bytes_observed{0};
};

// Verifiable SessionArena physical wipe receipt (`core::secure_zero`).
struct SessionWipeReceipt {
  bool wiped{false};
  std::uint32_t slots_wiped{0};
  std::uint64_t plaintext_bytes_wiped{0};
  std::uint64_t arena_inline_bytes_wiped{0};
  std::uint64_t spillover_blocks_wiped{0};
  std::int64_t wiped_at_unix_ms{0};
};

// Context Slimming attribution summary (Log Compactor + strictly Opt-In AST Folding).
struct SlimmingTraceSummary {
  std::uint64_t tokens_before_estimate{0};
  std::uint64_t tokens_after_estimate{0};
  std::uint64_t tokens_saved_log_compactor{0};
  std::uint64_t tokens_saved_ast_folding{0};
  std::uint32_t log_lines_compacted{0};
  std::uint32_t ast_functions_folded{0};
  bool log_compactor_applied{false};
  bool ast_folding_applied{false};
  bool failed_open{false};
  SlimmingFallbackCode fallback_reason{SlimmingFallbackCode::kNone};
};

// HMAC-SHA256 audit chain verification DTO (shared by Op 12/13).
struct AuditVerifyResult {
  bool chain_intact{false};
  std::uint64_t verified_records{0};
  std::uint64_t first_chain_seq{0};
  std::uint64_t last_chain_seq{0};
  std::string first_entry_hmac_hex;
  std::string last_entry_hmac_hex;
  std::uint64_t broken_chain_seq{0};
  std::uint64_t broken_line_number{0};
  AuditChainVerifyStatus failure_code{AuditChainVerifyStatus::kOk};
  std::string failure_reason;
  std::string expected_prev_hmac_hex;
  std::string actual_prev_hmac_hex;
  std::string expected_entry_hmac_hex;
  std::string actual_entry_hmac_hex;
};

// Policy Blast Radius simulation DTOs (Op 14).
struct BlastRadiusSampleItem {
  std::uint64_t trace_seq{0};
  AgentId agent{AgentId::kUnknown};
  std::string previous_upstream_id;
  std::string proposed_upstream_id;
  UpstreamTrustTier previous_tier{UpstreamTrustTier::kPersonalPaid};
  UpstreamTrustTier proposed_tier{UpstreamTrustTier::kPersonalPaid};
  bool previously_allowed{true};
  bool proposed_allowed{true};
  std::string proposed_reject_code;
};

struct BlastRadiusReport {
  std::uint64_t base_policy_rev{0};
  std::uint64_t evaluated_traces{0};
  std::uint64_t newly_blocked_count{0};
  std::uint64_t newly_allowed_count{0};
  std::uint64_t rerouted_count{0};
  std::uint64_t tier_changed_count{0};
  std::uint64_t unchanged_count{0};
  std::uint32_t impacted_ratio_bps{0};  // 0..10000
  std::vector<BlastRadiusSampleItem> samples;
};

// Per-request redacted traffic summary persisted in cf_traffic_redacted and returned by Op 7/9.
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

  // MVP 1.2 SecretVault / HoldBackRestorer / SessionArena wipe / ContextSlimming summaries
  // (strictly zero plaintext; VaultSlotSummary is compile-time locked against plaintext).
  std::vector<VaultSlotSummary> vault_slots;
  std::uint32_t vault_slots_total{0};
  std::uint32_t vault_slots_truncated{0};
  HoldBackRestorerStats restorer_stats{};
  SessionWipeReceipt wipe_receipt{};
  SlimmingTraceSummary slimming_summary{};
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

// -----------------------------------------------------------------------------
// MVP 1.2 Request / Response Wire DTOs (Ops 9..19)
// Locked here so downstream MVP 1.2 feature & Studio worktrees build in parallel.
// -----------------------------------------------------------------------------

// 9. Query detailed redacted X-Ray summary for one persisted traffic trace
struct TrafficXRayDetailRequest {
  std::uint64_t seq{0};
};

struct TrafficXRayDetailResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  TrafficTraceSummary summary{};
};

// 10. Local Sandbox X-Ray dry-run (never persists or echoes raw plaintext secrets)
struct SandboxXRayRequest {
  AgentId agent{AgentId::kZCode};
  std::string sample_text;
  bool enable_log_compactor{true};
  bool enable_ast_folding{false};
  std::string focus_symbol;
};

struct SandboxXRayResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  std::string redacted_preview;  // Contains __LEXW_SEC_XXXX_ placeholders only
  std::vector<VaultSlotSummary> vault_slots;
  HoldBackRestorerStats restorer_stats{};
  SessionWipeReceipt wipe_receipt{};
  SlimmingTraceSummary slimming_summary{};
};

// 11. Query HMAC-SHA256 audit chain metadata records from cf_audit_meta
struct AuditChainItemSummary {
  std::uint64_t chain_seq{0};
  std::uint64_t timestamp_unix_ms{0};
  std::string agent;
  std::string decision;
  std::string reason_code;
  UpstreamTrustTier routed_tier{UpstreamTrustTier::kPersonalPaid};
  std::string upstream_id;
  std::uint64_t policy_rev{0};
  std::uint64_t gateway_overhead_us{0};
  std::uint32_t secrets_vaulted_count{0};
  std::uint32_t tokens_saved_estimate{0};
  std::uint16_t http_status{0};
  std::string request_sha256_hex;
  std::string prev_hmac_hex;
  std::string entry_hmac_hex;
};

struct AuditChainQueryRequest {
  std::uint64_t start_seq{1};
  std::uint32_t limit{50};
  AgentId agent_filter{AgentId::kUnknown};
};

struct AuditChainQueryResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  std::uint64_t next_seq{0};
  bool has_more{false};
  std::uint64_t last_chain_seq{0};
  std::string last_entry_hmac_hex;
  std::vector<AuditChainItemSummary> items;
};

// 12. Verify HMAC-SHA256 audit chain integrity
struct VerifyAuditChainRequest {
  std::uint64_t start_seq{1};
  std::uint32_t max_entries{0};  // 0 = full chain
};

struct VerifyAuditChainResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  AuditVerifyResult result{};
};

// 13. Export tamper-evident compliance evidence bundle (metadata-only)
struct ExportComplianceBundleRequest {
  MetricsTimeWindow window{MetricsTimeWindow::kLast7Days};
  std::uint64_t start_seq{1};
  std::uint64_t end_seq{0};  // 0 = through latest chain tip
  bool include_redacted_traffic{true};
  std::string output_path;
};

struct ExportComplianceBundleResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  std::string output_path;
  std::string bundle_sha256_hex;
  std::uint64_t entry_count{0};
  AuditVerifyResult verify_result{};
};

// 14. Simulate policy blast radius against historical redacted traces
struct SimulatePolicyBlastRadiusRequest {
  std::string candidate_yaml_text;
  MetricsTimeWindow window{MetricsTimeWindow::kLast24Hours};
  std::uint32_t sample_limit{50};
  bool hide_synthetic{true};
};

struct SimulatePolicyBlastRadiusResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  BlastRadiusReport report{};
};

// 15..17. Fleet drift observability & reconciliation invite handshake
enum class FleetDriftState : std::uint8_t {
  kAligned = 0,
  kDrifted = 1,
  kInvitePending = 2,
  kOffline = 3,
};

[[nodiscard]] constexpr std::string_view fleet_drift_state_label(
    FleetDriftState st) noexcept {
  switch (st) {
    case FleetDriftState::kAligned:
      return "aligned";
    case FleetDriftState::kDrifted:
      return "drifted";
    case FleetDriftState::kInvitePending:
      return "invite_pending";
    case FleetDriftState::kOffline:
      return "offline";
  }
  return "unknown";
}

struct FleetNodeDriftEntry {
  std::string node_id;
  std::string display_name;
  std::uint64_t expected_policy_rev{0};
  std::uint64_t observed_policy_rev{0};
  std::string expected_policy_sha256;
  std::string observed_policy_sha256;
  FleetDriftState state{FleetDriftState::kAligned};
  std::int64_t last_seen_unix_ms{0};
};

struct FleetDriftStatusRequest {
  bool include_aligned{true};
};

struct FleetDriftStatusResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  std::uint64_t total_nodes{0};
  std::uint64_t drifted_nodes{0};
  std::vector<FleetNodeDriftEntry> nodes;
};

struct SendReconcileInviteRequest {
  std::string node_id;
  std::uint64_t target_policy_rev{0};
  std::string reason;
};

struct SendReconcileInviteResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  std::string invite_id;
  std::string status;  // "pending" | "accepted" | "rejected"
};

struct RespondReconcileInviteRequest {
  std::string invite_id;
  bool accept{false};
  std::string note;
};

struct RespondReconcileInviteResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  std::string invite_id;
  std::string status;
  std::uint64_t reconciled_rev{0};
};

// 18..19. Sanitized zero-plaintext reproduction bundle export & offline replay
struct ExportSanitizedReproBundleRequest {
  std::uint64_t trace_seq{0};
  bool include_slimming_trace{true};
};

struct ExportSanitizedReproBundleResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  std::string bundle_id;
  std::string bundle_sha256_hex;
  std::uint32_t vault_slot_count{0};
  std::string sanitized_payload_json;
};

struct ReplaySanitizedReproBundleRequest {
  std::string bundle_id;
  std::string sanitized_payload_json;
  std::string candidate_yaml_text;
};

struct ReplaySanitizedReproBundleResponse {
  std::uint32_t protocol_version{kControlPlaneProtocolVersion};
  bool ok{false};
  ControlPlaneErrorCode error_code{ControlPlaneErrorCode::kOk};
  std::string error_message;
  std::uint64_t active_rev{0};
  bool allowed{false};
  std::string reject_code;
  std::string routed_upstream_id;
  UpstreamTrustTier routed_tier{UpstreamTrustTier::kPersonalPaid};
  HoldBackRestorerStats restorer_stats{};
  SlimmingTraceSummary slimming_summary{};
};

}  // namespace lexweir::policy
