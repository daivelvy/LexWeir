#include "pipeline/pipeline_types.hpp"

namespace lexweir::pipeline {

static_assert(magic_token_prefix().size() == 11,
              "Magic placeholder prefix must be 11 bytes (__LEXW_SEC_XXXX_ = 16 bytes)");

}  // namespace lexweir::pipeline
