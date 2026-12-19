// The Bridge Receiver's parameters and saved state: plain C++, no VST3 header, so the tests can use it too.
//
// Parameter IDs are permanent (a host's projects and automation refer to them): append, never reorder or remove.
// Maschine shows them in ID order, 8 to a page: Device, Source, Mono, Gain, Offset, Report latency, Status fit one.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace bridge::receiver {

enum Param : uint32_t {
    kDevice = 0,   // a list of the devices found in /dev/shm/bridge-* (sticky, see Receiver.h)
    kSource = 1,   // that device's sources, by name
    kMono = 2,     // 0 stereo, 1 mono
    kGain = 3,     // -inf .. +12 dB
    kOffset = 4,   // -delay .. +2000 frames, shown in ms
    kReport = 5,   // report latency: 0 off (default), 1 on
    kStatus = 6,   // text only: "Ok", "not installed", "bridge not running", "not connected", "rate not supported";
                   // its value stays at 0 (a value the host sets is not taken: Receiver.h)
    kNumParams = 7
};

constexpr int kMaxDevices = 16;    // places on the Device knob
constexpr int kMaxSourcesShown = 64;   // places on the Source knob (= kMaxSources of core/Layout.h)

// Steps of a list knob: places - 1 (VST3's stepCount).
constexpr int kDeviceSteps = kMaxDevices - 1, kSourceSteps = kMaxSourcesShown - 1;

constexpr int stepOf(double normalized, int steps) {
    const double v = normalized != normalized ? 0.0 : std::clamp(normalized, 0.0, 1.0);   // NaN: 0
    return std::min(steps, int(v * steps + 0.5));
}
constexpr double normalizedOf(int step, int steps) { return steps > 0 ? double(std::clamp(step, 0, steps)) / steps : 0; }

// Gain: v^2 * kMaxGain, so the knob is not crowded near silence (as Scale::Squared of NI's ParamTable).
constexpr double kMaxGain = 3.9810717055349722;   // +12 dB: 10^(12/20)
inline double gainOf(double normalized) {
    const double v = normalized != normalized ? 0.0 : std::clamp(normalized, 0.0, 1.0);
    return v * v * kMaxGain;
}
inline double gainNormalizedOf(double linear) { return std::sqrt(std::clamp(linear, 0.0, kMaxGain) / kMaxGain); }
inline const double kDefaultGain = gainNormalizedOf(1.0);   // 0 dB

// Offset: linear in frames over a fixed range. The lower end that applies is -delay of the device (clamped where
// it is used); the range below that is there because the delay is only known at run time.
constexpr int kOffsetMinFrames = -4000, kOffsetMaxFrames = 2000;   // -4000: a device delay may be that long
inline int offsetFramesOf(double normalized) {
    const double v = normalized != normalized ? 0.0 : std::clamp(normalized, 0.0, 1.0);
    return int(std::lround(kOffsetMinFrames + v * (kOffsetMaxFrames - kOffsetMinFrames)));
}
inline double offsetNormalizedOf(int frames) {
    return double(std::clamp(frames, kOffsetMinFrames, kOffsetMaxFrames) - kOffsetMinFrames) /
           (kOffsetMaxFrames - kOffsetMinFrames);
}
inline const double kDefaultOffset = offsetNormalizedOf(0);

// Every parameter is kCanAutomate and none is read-only: Maschine shows only automatable parameters and hides
// read-only ones (Task 13 on the device; TouchingPads), and a knob it does not show cannot be used at all.
struct Spec {
    const char* title;
    int steps;            // 0: continuous
    double def;           // normalized
};

inline Spec specOf(uint32_t id) {
    switch (id) {
        case kDevice: return {"Device", kDeviceSteps, 0.0};
        case kSource: return {"Source", kSourceSteps, 0.0};
        case kMono: return {"Mono", 1, 0.0};
        case kGain: return {"Gain", 0, kDefaultGain};
        case kOffset: return {"Offset", 0, kDefaultOffset};
        case kReport: return {"Report latency", 1, 0.0};
        case kStatus: return {"Status", 0, 0.0};
    }
    return {"", 0, 0.0};
}

inline std::string gainText(double normalized) {
    const double g = gainOf(normalized);
    char text[32];
    if (g < 1e-5) snprintf(text, sizeof text, "-inf dB");
    else {
        double db = std::round(20.0 * std::log10(g) * 10.0) / 10.0;   // 0 dB is 1 - 1e-16 after the square
        if (db == 0.0) db = 0.0;   // never "-0.0"
        snprintf(text, sizeof text, "%.1f dB", db);
    }
    return text;
}

inline std::string msText(int frames, double rate) {
    char text[32];
    const double ms = rate > 0 ? frames * 1000.0 / rate : 0.0;
    snprintf(text, sizeof text, "%.1f ms", std::fabs(ms) < 0.05 ? 0.0 : ms);
    return text;
}

// The saved state, little-endian, permanent:
//   "BRCV", u32 version (1), u32 n + n bytes device serial (n <= 64), u32 n + n bytes source name (n <= 47),
//   u8 mono, f64 gain (normalized), f64 offset (normalized), u8 report. Anything after that is ignored (a later
//   version may add fields there).
// The device and the source are kept by name, never by position: positions change between sessions.
constexpr uint32_t kStateVersion = 1;
constexpr size_t kMaxSerialBytes = 64, kMaxSourceNameBytes = 47;
constexpr size_t kMaxStateBytes = 4 + 4 + 4 + kMaxSerialBytes + 4 + kMaxSourceNameBytes + 1 + 8 + 8 + 1;

struct SavedState {
    std::string serial, source;
    bool mono = false;
    double gain = kDefaultGain, offset = kDefaultOffset;
    bool report = false;
    bool operator==(const SavedState&) const = default;
};

inline std::vector<uint8_t> encodeState(const SavedState& s) {
    std::vector<uint8_t> out{'B', 'R', 'C', 'V'};
    const auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> (8 * i))); };
    const auto text = [&](const std::string& t, size_t max) {
        const size_t n = std::min(t.size(), max);
        u32(uint32_t(n));
        out.insert(out.end(), t.begin(), t.begin() + std::ptrdiff_t(n));
    };
    const auto f64 = [&](double v) {
        uint64_t bits;
        std::memcpy(&bits, &v, 8);
        for (int i = 0; i < 8; ++i) out.push_back(uint8_t(bits >> (8 * i)));
    };
    u32(kStateVersion);
    text(s.serial, kMaxSerialBytes);
    text(s.source, kMaxSourceNameBytes);
    out.push_back(s.mono ? 1 : 0);
    f64(s.gain);
    f64(s.offset);
    out.push_back(s.report ? 1 : 0);
    return out;
}

// False (and `s` unchanged) for another magic, another version, a state that ends early, a name too long or with a
// NUL in it, a flag other than 0/1, or a value that is not a number in 0..1.
inline bool decodeState(std::span<const uint8_t> in, SavedState& s) {
    size_t at = 0;
    const auto have = [&](size_t n) { return in.size() - at >= n; };
    const auto u32 = [&](uint32_t& v) {
        if (!have(4)) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) v |= uint32_t(in[at++]) << (8 * i);
        return true;
    };
    const auto text = [&](std::string& t, size_t max) {
        uint32_t n = 0;
        if (!u32(n) || n > max || !have(n)) return false;
        t.assign(reinterpret_cast<const char*>(in.data() + at), n);
        at += n;
        return t.find('\0') == std::string::npos;
    };
    const auto flag = [&](bool& b) {
        if (!have(1) || in[at] > 1) return false;
        b = in[at++] == 1;
        return true;
    };
    const auto f64 = [&](double& v) {
        if (!have(8)) return false;
        uint64_t bits = 0;
        for (int i = 0; i < 8; ++i) bits |= uint64_t(in[at++]) << (8 * i);
        std::memcpy(&v, &bits, 8);
        return v >= 0.0 && v <= 1.0;   // false for NaN too
    };
    SavedState r;
    uint32_t version = 0;
    if (!have(4) || std::memcmp(in.data(), "BRCV", 4) != 0) return false;
    at = 4;
    if (!u32(version) || version != kStateVersion) return false;
    if (!text(r.serial, kMaxSerialBytes) || !text(r.source, kMaxSourceNameBytes)) return false;
    if (!flag(r.mono) || !f64(r.gain) || !f64(r.offset) || !flag(r.report)) return false;
    s = std::move(r);
    return true;
}

} // namespace bridge::receiver
