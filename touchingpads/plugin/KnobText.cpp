#include "plugin/KnobText.h"

#include "core/Settings.h"

#include <array>

namespace touchingpads {

namespace {

constexpr std::array<const char *, 3> kModeNames{{"Poly", "Channel", "CC"}};
constexpr std::array<const char *, 7> kCurveNames{{"Soft 3", "Soft 2", "Soft 1", "Linear", "Hard 1", "Hard 2", "Hard 3"}};

} // namespace

std::string knobTextOf(uint32_t id, double normalized, const Preset &preset)
{
    const int n = stepOf(normalized, specOf(id).steps);
    switch (id) {
    case kPressureMode: return kModeNames[static_cast<size_t>(n)];
    case kPressureCurve: return kCurveNames[static_cast<size_t>(n)];
    case kPressureStart: return std::to_string(n) + " %";
    case kSmoothing: return n == 0 ? "Off" : std::to_string(n) + " ms";
    case kBank: {
        const int bank = bankAt(preset.bankKind, n);
        return bank < 0 ? "-" : std::to_string(bank + 1);
    }
    case kProgram: return std::to_string(n + 1);
    case kProgramSend: return n ? "Yes" : "No";
    default: {
        const size_t knob = id - kFirstCc;
        return id >= kFirstCc && knob < preset.knobs.size() ? knobText(preset.knobs[knob], normalized) : "-";
    }
    }
}

} // namespace touchingpads
