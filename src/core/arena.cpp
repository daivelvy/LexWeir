#include "core/arena.hpp"

namespace lexweir::core {

static_assert(SessionArena::kInlineBytes == 16 * 1024,
              "SessionArena inline capacity must match RFC section 2.2 (16KB)");
static_assert(ChunkArena::kInlineBytes == 32 * 1024,
              "ChunkArena inline capacity must match RFC section 2.2 (32KB)");

}  // namespace lexweir::core
