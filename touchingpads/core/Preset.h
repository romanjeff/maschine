// A preset: what the knobs are called and send for one synth, and how its pressure, program change and banks work.
// It is a text file that musicians write themselves. One "key = value" per line, in any order:
//
//     # The name is needed, with at most 24 characters.
//     name = Peak
//     pressure = poly            # poly, channel (if the line is missing) or a CC, as in: cc 74
//     program send = no          # yes or no (if the line is missing)
//     bank = none                # none (if the line is missing), spread 8 or direct 4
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

/// Preset::bankKind: how a bank is chosen before a program change. Banks count from 0.
constexpr int kBankNone = 0;     // "none": the synth has no known way
constexpr int kBankSpread8 = 1;  // "spread 8": 8 banks, CC 0 = bank * 16 + 8
constexpr int kBankDirect4 = 2;  // "direct 4": 4 banks, CC 0 = bank
/// The bank that the Bank knob chooses at this step; past the last one it stays there. -1 if there are no banks.
inline int bankAt(int bankKind, int step)
{
    return bankKind == kBankSpread8 ? std::min(step, 7) : bankKind == kBankDirect4 ? std::min(step, 3) : -1;
}

struct Preset {
    std::string name;
    Mode pressure = Mode::Channel;
    int pressureCc = 74;  // for Mode::Cc; 74 if the preset names none
    bool programSend = false;
    int bankKind = kBankNone;
    std::vector<std::array<uint8_t, 2>> setup;  // CC number and value, for the Sound's own channel
    std::vector<Knob> knobs;
    std::string text;  // the whole file, for the project to keep
};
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
