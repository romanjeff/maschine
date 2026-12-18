// Frame counting shared by everything in the bridge. No third-party code, no I/O.
#pragma once

#include <cstdint>

namespace bridge {

using FrameIndex = int64_t;     // Maschine frames since the clock's epoch; never wraps in practice
constexpr int kMaxBlock = 4096; // largest process() block accepted
constexpr int kFadeFrames = 64;

const char* coreVersion();

} // namespace bridge
