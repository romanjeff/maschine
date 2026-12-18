// Where the SD card is on the Maschine+, and what of it is ours.
#pragma once

#include <cstdlib>
#include <string>

namespace touchingpads {

constexpr char kCard[] = "/run/media/mmcblk0p1";

/// Holds Presets, Logs and pads-off.txt. The tests have one of their own.
inline std::string ourFolder()
{
    const char *const dir = getenv("TOUCHINGPADS_DIR");
    return dir ? dir : std::string(kCard) + "/TouchingPads";
}

} // namespace touchingpads
