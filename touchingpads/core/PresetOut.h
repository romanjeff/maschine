// What one instance sends for its preset: setup messages, bank and program, and the 24 knobs. It decides what goes
// out and when; the pressure is PressureOut's. Knows no clock and no ports: the time and a function that sends come in.
//
// Nothing here goes out by itself except the setup messages. Those go first: whatever else is for a synth waits for
// them, and is dropped if the place or the preset changes meanwhile, or if the port goes away. A port that comes back
// counts as a new place: the synth may have been switched off.
#pragma once

#include "core/Events.h"
#include "core/PortLimit.h"
#include "core/Preset.h"
#include "core/Settings.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace touchingpads {

struct KnobPosition {
    float value;      // normalized
    uint32_t loaded;  // 1: from a project or a preset, so not turned by anybody
};

/// Hub thread only.
class PresetOut {
public:
    using Positions = std::array<KnobPosition, kNumParams>;
    using Send = std::function<bool(const MidiMsg &)>;  // false if it did not go out

    static constexpr int64_t kPresetNs = 400'000'000;   // a turned Preset knob has come to rest
    static constexpr int64_t kPlaceNs = 100'000'000;    // a place is certain: a learned one can be withdrawn for 20 ms
    static constexpr int64_t kProgramNs = 400'000'000;  // a turned Bank or Program knob has come to rest
    static constexpr int64_t kKnobNs = 5'000'000;       // between two values of one knob
    static constexpr int64_t kRetryNs = 1'000'000'000;  // after a failure

    /// turned: by the user, not by loading a project.
    void setPreset(PresetPtr preset, bool turned, int64_t now);
    /// At every tick: where the Sound's notes go, and whether that port exists.
    void setPlace(Destination place, bool there, int64_t now);
    /// At every tick, after the two above: where all knobs are.
    void read(const Positions &positions, int64_t now);

    // At every tick, in this order, each for all instances before the next one: whoever comes first gets the room that
    // the port has.
    /// If the last setup message has gone out now: how many there are. Else 0, and for a preset without any.
    size_t sendSetup(int64_t now, PortLimit &limit, const Send &send);
    /// True if the program change has gone out completely now.
    bool sendProgram(int64_t now, PortLimit &limit, const Send &send);
    /// The knobs take turns: the one that has not sent for longest goes first, whichever instance it belongs to.
    static void sendKnobs(const std::vector<PresetOut *> &all, int64_t now, PortLimit &limit, const Send &send);

    /// Ports have changed: no need to wait any longer after a failure.
    void retryNow() { retryNs_ = 0; }

    int pressureCc() const { return preset_ ? preset_->pressureCc : Settings{}.cc; }

private:
    struct KnobState {
        float position = 0;
        int value = -1;       // at that position; -1 if the preset has no such knob
        bool unsent = false;
        int64_t nextNs = 0;   // not before
    };

    int valueOf(size_t knob) const;
    int bankValue() const;
    int programValue() const;
    void forgetTurns();
    void checkSetup();
    void sendKnob(size_t knob, int64_t now, PortLimit &limit, const Send &send);
    bool trySend(const MidiMsg &message, int64_t now, const Send &send);

    PresetPtr preset_;
    int64_t presetNs_ = 0;    // when it was set
    int64_t settledNs_ = 0;   // its setup messages may go from then on
    Destination place_;
    bool there_ = false;
    int64_t placeNs_ = 0;     // when the place or its port came

    size_t setupNext_ = 0;    // the first one that has not been sent, while they wait for room on the port
    bool setupDone_ = false;  // for this preset and place
    PresetPtr donePreset_;    // the last preset and place whose setup messages have all been sent
    Destination donePlace_;

    std::array<KnobState, kMaxKnobs> knobs_{};
    int bank_ = 0, program_ = 0;  // steps of the knobs; programValue() is the program that goes out
    bool programSend_ = false;
    bool programUnsent_ = false;
    int64_t programNs_ = 0;   // not before

    int64_t retryNs_ = 0;     // not before
};

} // namespace touchingpads
