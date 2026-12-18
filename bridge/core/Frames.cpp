#include "core/Frames.h"

namespace bridge {

static_assert(kFadeFrames <= kMaxBlock, "a fade must fit in one block");

const char* coreVersion() { return "0.1.0"; }

} // namespace bridge
