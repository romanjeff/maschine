// A preset: what the knobs are called and send for one synth, and how its pressure, program change and banks work.
// It is a text file that musicians write themselves. One "key = value" per line, in any order:
//
//     # The name is needed, with at most 24 characters.
//     name = Peak
//     pressure = poly            # poly, channel (if the line is missing) or a CC, as in: cc 74
//     program send = no          # yes or no (if the line is missing)
//     bank = cc32 4              # none (if the line is missing), direct N or cc32 N, for N banks (1-16)
//     programs = 128             # programs per bank, 1-128; 128 if the line is missing
//     setup = cc 31 6            # sent when the preset loads; up to 32 such lines
//     knob = Cutoff | cc 29 61 | 0-255
//     knob = Wave | cc 70 | 0-127
//     knob = Name | nrpn 1 20 | 0-127 | ch 14 | off, on
//
// A knob has a name of at most 14 characters, what it sends, and its range; then, if wanted, a channel of its own
// (1-16) and names for its values. Up to 24 knobs, in the order of the pages. # starts a comment at the beginning of
// a line or after a space, but not behind a name: there it is refused, as it may have been meant for the name. CC 6 is
// only for presets without an nrpn knob and without CC 98-101 as setup. Names are plain ASCII. Keys and words like
// "cc" may be written in capitals.
#pragma once

#include "core/Events.h"
#include "core/Settings.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace touchingpads {

constexpr size_t kMaxKnobs = kLastCc - kFirstCc + 1;
constexpr size_t kMaxKnobName = 14;  // also for the names of values
constexpr size_t kMaxPresetName = 24;

/// A knob sends one CC (cc), a pair of CCs (cc and cc2) or an NRPN (nrpnMsb and nrpnLsb); what it does not use is -1.
struct Knob {
    std::string name;
    int cc = -1, cc2 = -1, nrpnMsb = -1, nrpnLsb = -1;
    int min = 0, max = 127;  // up to 255 for a pair
    int channel = -1;        // 0-15, or -1: the Sound's own, as learned
    std::vector<std::string> values;  // empty, or the names of 2 or more equal steps from min to max
};

/// Preset::bankKind: how a bank is chosen before a program change. Banks count from 0, Preset::bankCount of them.
constexpr int kBankNone = 0;    // "none": the synth has no known way
constexpr int kBankDirect = 1;  // "direct N": CC 0 = bank (Dreadbox Artemis)
constexpr int kBankCc32 = 2;    // "cc32 N": CC 0 = 0, then CC 32 = bank + 1 (Novation Peak)
constexpr int kMaxBanks = 16;   // the Bank knob has 16 steps
constexpr int kMaxPrograms = 128;  // the Program knob has 128 steps, whatever the preset

struct Preset {
    std::string name;
    Mode pressure = Mode::Channel;
    int pressureCc = 74;  // for Mode::Cc; 74 if the preset names none
    bool programSend = false;
    int bankKind = kBankNone;
    int bankCount = 0;  // 1 to kMaxBanks, 0 for kBankNone
    int programCount = kMaxPrograms;  // per bank: 1 to kMaxPrograms
    std::vector<std::array<uint8_t, 2>> setup;  // CC number and value, for the Sound's own channel
    std::vector<Knob> knobs;
    std::string text;  // the whole file, for the project to keep
};
/// The bank that the Bank knob chooses at this step; past the last one it stays there. -1 if there are no banks.
inline int bankAt(const Preset &preset, int step)
{
    return preset.bankKind == kBankNone || preset.bankCount < 1 ? -1 : std::clamp(step, 0, preset.bankCount - 1);
}
/// The program that the Program knob chooses at this step, counted from 0; past the preset's last one it stays there.
inline int programAt(const Preset &preset, int step) { return std::clamp(step, 0, std::max(preset.programCount, 1) - 1); }
/// Shared between the UI thread and the Hub thread, and never changed.
using PresetPtr = std::shared_ptr<const Preset>;

/// Nothing if the text is not a valid preset; `error` then says why, starting with the line number where there is one.
std::optional<Preset> parsePreset(std::string_view text, std::string &error);

/// The value that a knob sends at this position.
int knobValue(const Knob &knob, double normalized);
/// What the screen shows for it: the name of the value, or the number.
std::string knobText(const Knob &knob, double normalized);
/// Adds the messages for it to `out`; none as long as the destination is unknown.
void knobMessages(const Knob &knob, double normalized, Destination destination, std::vector<MidiMsg> &out);

} // namespace touchingpads
