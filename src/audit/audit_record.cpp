#include "audit/audit_record.hpp"

namespace lexweir::audit {

static_assert(sizeof(AuditDecisionRecord::entry_hmac_hex) == 65,
              "SHA-256 hex digest buffer requires 64 hex chars + NUL");

}  // namespace lexweir::audit
