#include "audit/audit_record.hpp"

#include <type_traits>

namespace lexweir::audit {

static_assert(sizeof(AuditDecisionRecord::entry_hmac_hex) == 65,
              "SHA-256 hex digest buffer requires 64 hex chars + NUL");
static_assert(std::is_trivially_copyable_v<AuditDecisionRecord>,
              "AuditDecisionRecord must remain fixed-size and trivially copyable");

}  // namespace lexweir::audit
