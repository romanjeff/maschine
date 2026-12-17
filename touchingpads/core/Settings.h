// The knobs: their permanent IDs, their steps, and what the pressure knobs mean. The one place for both the
// screen and the sound.
#pragma once

#include <algorithm>
#include <cstdint>

namespace touchingpads {

// Parameter IDs never change once a build has been used in a project. Knobs appear in this order,
// eight to a page: page 1 is Preset to Program send, pages 2-4 the CC knobs, page 5 Output.
enum Param : uint32_t {
    kPreset, kPressureMode, kPressureCurve, kPressureStart, kSmoothing, kBank, kProgram, kProgramSend,
    kFirstCc, kLastCc = kFirstCc + 23,
    kOutput,
    kNumParams
};

enum class Mode { Poly, Channel, Cc };

constexpr int kPresetPositions = 64;  // fixed, so that the knob stays the same however many presets there are

struct Spec { const char *title; int steps; int def; };  // steps: 0 for a continuous knob; def: a step number

inline Spec specOf(uint32_t id)
{
    switch (id) {
    case kPreset: return {"Preset", kPresetPositions - 1, 0};
    case kPressureMode: return {"Pressure mode", 2, static_cast<int>(Mode::Poly)};
    case kPressureCurve: return {"Pressure curve", 6, 3};   // Linear
    case kPressureStart: return {"Pressure start", 50, 5};  // percent
    case kSmoothing: return {"Smoothing", 100, 25};         // Off, then ms
    case kBank: return {"Bank", 15, 0};
    case kProgram: return {"Program", 127, 0};
    case kProgramSend: return {"Program send", 1, 0};
    case kOutput: return {"Output", 0, 0};
    // The CC knobs. Continuous, because the number of values is the preset's (128, 256, or a few names): so every
    // value can be reached with every preset, and a change of preset never changes the kind of a knob.
    default: return {"-", 0, 0};
    }
}

/// Limits a value to 0..1; NaN becomes 0.
inline double clampUnit(double v) { return v >= 0.0 ? std::min(v, 1.0) : 0.0; }
/// A normalized value as a step number, the way VST3 maps discrete parameters.
inline int stepOf(double normalized, int steps) { return std::min(steps, static_cast<int>(clampUnit(normalized) * (steps + 1))); }
inline double normalizedOf(int step, int steps) { return steps > 0 ? static_cast<double>(step) / steps : 0.0; }

struct Settings {
    Mode mode = Mode::Poly;
    int curve = 3;         // as for applyCurve, like start
    double start = 0.05;
    int smoothingMs = 25;  // 0: off
    int cc = 74;           // for Mode::Cc; the preset's
};

/// From the pressure knobs and the preset's CC. valueOf gives a knob's normalized value for its ID.
template <class ValueOf>
Settings settingsFrom(ValueOf valueOf, int cc)
{
    const auto step = [&](Param id) { return stepOf(valueOf(id), specOf(id).steps); };
    return {static_cast<Mode>(step(kPressureMode)), step(kPressureCurve), step(kPressureStart) / 100.0, step(kSmoothing),
            cc};
}

} // namespace touchingpads
