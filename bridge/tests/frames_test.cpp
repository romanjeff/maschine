#include "core/Frames.h"
#include "tests/Check.h"

int main() {
    CHECK(bridge::kFadeFrames == 64);
    CHECK(bridge::kMaxBlock == 4096);
    CHECK(sizeof(bridge::FrameIndex) == 8);
    CHECK(bridge::coreVersion()[0] != '\0');
    printf("frames_test: %d failed\n", checkFailures);
    return checkExit();
}
