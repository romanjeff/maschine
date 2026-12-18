// Everything between the pads and the MIDI messages: which pad plays which note, where the notes go, and what
// pressure they get. Knows no clock, no ports and no plug-in.
#pragma once

#include "core/DestinationLearner.h"
#include "core/Events.h"
#include "core/PadMatcher.h"
#include "core/PressureEngine.h"
#include "core/PressureOut.h"
#include "core/Settings.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

namespace touchingpads {

/// Hub thread only. Pads, host notes and out notes may come up to 20 ms late against each other, but each kind in
/// order. What is for an instance that was not added is ignored.
class Engine {
public:
    void add(int instance);
    void set(int instance, const Settings &settings);
    /// Whether the transport runs. Host notes say so too, but it can start without a note.
    void setPlaying(int instance, bool playing);
    /// A place from a saved project: unknown if the port is not there. Two notes that agree move it later.
    void restore(int instance, Destination destination);

    void onPad(const PadEvent &event) { matcher_.onPad(event); }
    void onHostNote(const HostNote &note);
    void onOutNote(const OutNote &note);
    void onHostPressure(int instance, int pitch, int value);  // 0-127; belongs to the notes of this pitch
    /// Pad events were lost: see PadMatcher.
    void releaseAll(int64_t ns) { matcher_.releaseAll(ns); }

    // Both add messages to out. Whoever sends them must report what failed before calling either again.
    /// Every 2 ms. Returns how many of the messages are zeros of ended notes: those come first.
    size_t tick(int64_t now, std::vector<MidiMsg> &out);
    /// Also sends what can go out at once of the zeros for the instance's notes; tick sends the rest.
    void remove(int instance, std::vector<MidiMsg> &out);

    /// The value counts as unsent. The next try for this port comes after a while, or after retryNow().
    void sendFailed(const MidiMsg &message, int64_t now) { out_.sendFailed(message, now); }
    void retryNow() { out_.retryNow(); }
    /// Ports where a synth still has pressure, as far as known.
    std::vector<int> raisedPorts() const { return out_.raisedPorts(); }

    const DestinationLearner &destinations() const { return learner_; }
    std::vector<PadMatcher::Decided> takeDecided(int64_t ns) { return matcher_.takeDecided(ns); }
    // For the log: see DestinationLearner and PadMatcher.
    void settleNotes(int64_t ns) { learner_.settleUntil(ns); }
    std::vector<HostNote> takeHostAlone() { return learner_.takeHostAlone(); }
    std::vector<OutNote> takeOutAlone() { return learner_.takeOutAlone(); }
    double expectedVelocity(int pressValue) const { return matcher_.expectedVelocity(pressValue); }

private:
    static constexpr size_t kMaxStarted = 256;

    PadMatcher matcher_;
    DestinationLearner learner_;
    std::map<int, PressureEngine> instances_;
    std::vector<Started> started_;  // oldest first
    PressureOut out_;
    uint64_t lastNote_ = 0;
    int64_t now_ = 0;
};

} // namespace touchingpads
