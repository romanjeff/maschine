// What the screen shows for a knob's value.
#pragma once

#include "core/Preset.h"

#include <cstdint>
#include <string>

namespace touchingpads {

/// For every knob except Preset and Output, whose texts depend on more than the preset in use. "-" for a knob that
/// this preset does not use.
std::string knobTextOf(uint32_t id, double normalized, const Preset &preset);

} // namespace touchingpads
