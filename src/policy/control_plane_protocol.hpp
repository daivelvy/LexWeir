#pragma once

#include "policy/agent_router.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lexweir::policy {

// Wire contract version for local/enterprise ControlPlane IPC (`lexweird` <-> Qt Studio / CLI).
// Pure C++20 data structures & error codes: zero I/O, zero mutexes, zero RocksDB/Qt dependencies.
inline constexpr std::uint32_t kControlPlaneProtocolVersion = 1;

enum class ControlPlaneOp : std::uint8_t {
  kStatusQuery = 1,
  kValidateDraft = 2,
  kPublishPolicy = 3,
  kSetKillSwitch = 4,
  kProbeUpstream = 5,
  kListFieldPermissions = 6,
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

}  // namespace lexweir::policy
