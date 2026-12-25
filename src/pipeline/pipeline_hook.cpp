#include "pipeline/pipeline_hook.hpp"

namespace lexweir::pipeline {

// Verifies standalone self-containment and zero-overhead PassThroughHook contract.
const PassThroughHook& global_passthrough_hook() noexcept {
  static const PassThroughHook kInstance{};
  return kInstance;
}

}  // namespace lexweir::pipeline
