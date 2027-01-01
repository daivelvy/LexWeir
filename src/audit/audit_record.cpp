#include "audit/audit_record.hpp"

#include <type_traits>

namespace lexweir::audit {

static_assert(sizeof(AuditDecisionRecord::request_sha256_hex) == 65,
              "SHA-256 hex digest buffer requires 64 hex chars + NUL");
static_assert(sizeof(AuditDecisionRecord::entry_hmac_hex) == 65,
              "HMAC-SHA256 hex digest buffer requires 64 hex chars + NUL");
static_assert(std::is_trivially_copyable_v<AuditDecisionRecord>,
              "AuditDecisionRecord must remain trivially copyable for lock-free rings");

static_assert(audit_trust_tier_rank(AuditTrustTier::kLocalPrivate) == 0u,
              "AuditTrustTier::kLocalPrivate must be 0");
static_assert(audit_trust_tier_rank(AuditTrustTier::kEnterpriseZdr) == 1u,
              "AuditTrustTier::kEnterpriseZdr must be 1");
static_assert(audit_trust_tier_rank(AuditTrustTier::kPersonalPaid) == 2u,
              "AuditTrustTier::kPersonalPaid must be 2");
static_assert(audit_trust_tier_rank(AuditTrustTier::kWebSessionSidecar) == 3u,
              "AuditTrustTier::kWebSessionSidecar must be 3");

static_assert(audit_trust_tier_label(AuditTrustTier::kLocalPrivate) == "local_private");
static_assert(audit_trust_tier_label(AuditTrustTier::kEnterpriseZdr) == "enterprise_zdr");
static_assert(audit_trust_tier_label(AuditTrustTier::kPersonalPaid) == "personal_paid");
static_assert(audit_trust_tier_label(AuditTrustTier::kWebSessionSidecar) ==
              "web_session_sidecar");

}  // namespace lexweir::audit
