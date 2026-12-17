// Decides which pad made a note. Maschine does not say, and a pad's note changes with Keyboard mode's
// octave, root and scale, so each pad's note is learned. A wrong pad bends the wrong note: if in doubt, no pad.
#pragma once

#include "core/Events.h"
#include "core/PadRules.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <variant>
#include <vector>

namespace touchingpads {

/// What a pad plays is decided by PadRules; this class feeds them.
///
/// Pads and notes come through two queues, so an event may be read after a later one, and a block note by
/// note. The matcher keeps the state from before the last kLateNs and the events since; if an event belongs
/// further back, those events are gone through again. All answers are as if everything had come in order.
/// Not thread-safe, not even the questions: the work is done at the first one after new events.
class PadMatcher {
public:
    static constexpr int kNoPad = PadRules::kNoPad, kHardest = PadRules::kHardest;
    using Decided = PadRules::Decided;
    static constexpr int64_t kLateNs = 20'000'000;

    void onPad(const PadEvent &event) { add(event); }
    void onNote(const HostNote &note) { add(note); }
    /// The instance is gone; its number may be given to another one.
    void remove(int instance);
    /// Events were lost, perhaps a release: no pad counts as held until its next press.
    void releaseAll(int64_t ns);
    /// The pad each note got when it began, also if it is over. Each note once, when nothing up to ns can change
    /// it any more: kLateNs later. What comes after this call but belongs before is taken as it comes.
    std::vector<Decided> takeDecided(int64_t ns);

    /// 0-15, kNoPad or kHardest (follow hardestHeld), for a sounding note; kNoPad for any other.
    int padFor(int instance, int pitch) const;
    /// The instance has received the notes of a press since a pad was first held.
    bool owns(int instance) const { return now().owns(instance); }
    bool held(int pad) const { return now().pads[pad].held; }
    /// Latest pressure, 0-4095. How hard the pad was hit is not a pressure and not in here.
    uint16_t value(int pad) const { return now().pads[pad].value; }
    /// The velocity that a press of this value gives, as far as learned. For the log.
    double expectedVelocity(int pressValue) const { return settled_.presses.expectedVelocity(pressValue); }
    /// kNoPad if none.
    int hardestHeld() const { return now().hardestOf(now().held()); }

private:
    using Event = std::variant<PadEvent, HostNote>;

    void add(const Event &event);
    void settleFirst();
    static size_t applyNext(PadRules &state, const std::deque<Event> &events, size_t from,
                            std::vector<Decided> *decided = nullptr);
    const PadRules &now() const;

    PadRules settled_;
    std::deque<Event> recent_;  // since settled_, in order
    mutable PadRules now_;      // settled_ and the first applied_ of recent_, unless replay_ is set
    mutable size_t applied_ = 0;
    mutable bool replay_ = false;
    std::vector<Decided> decided_;  // by settled_, and not taken yet
};

} // namespace touchingpads
