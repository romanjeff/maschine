// Decides which pad made a note. Maschine does not say, and a pad's note changes with Keyboard mode's
// octave, root and scale, so each pad's note is learned. A wrong pad bends the wrong note: if in doubt, no pad.
#pragma once

#include "core/Events.h"
#include "core/VelocityMap.h"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>
#include <variant>
#include <vector>

namespace touchingpads {

/// Pads and notes come through two queues, so an event may be read after a later one. The matcher keeps
/// the state from before the last kLateNs and the events since; a late event is put in its place and
/// those events are gone through again. All answers are therefore as if everything had come in order.
/// Not thread-safe.
class PadMatcher {
public:
    static constexpr int kPads = 16;
    static constexpr int kNoPad = -1, kHardest = -2;
    static constexpr int64_t kPressWindowNs = 6'000'000;  // a pad's note comes this soon after its press
    static constexpr int64_t kLateNs = 20'000'000;

    void onPad(const PadEvent &event) { add(event); }
    void onNote(const HostNote &note) { add(note); }
    /// The instance is gone; its number may be given to another one.
    void remove(int instance);

    /// 0-15, kNoPad or kHardest (follow hardestHeld), for a sounding note; kNoPad for any other.
    int padFor(int instance, int pitch) const;
    /// The instance has received the notes of a press since a pad was first held.
    bool owns(int instance) const { return now_.owns(instance); }
    /// Latest pressure, 0-4095. How hard the pad was hit is not a pressure and not in here.
    uint16_t value(int pad) const { return now_.pads[pad].value; }
    int hardestHeld() const;  // kNoPad if none

private:
    using Event = std::variant<PadEvent, HostNote>;
    struct Pad {
        bool held = false;
        uint16_t value = 0;
        int64_t pressNs = 0;
        int pressValue = 0;
        // Whether the latest press has its notes, and which: one block, one velocity.
        bool noted = true;  // so false only while a press waits for its notes
        int64_t noteNs = 0;
        uint8_t velocity = 0;
        // What it played last, kept after its release. Empty if unknown.
        int instance = -1;
        uint8_t root = 0;  // the first of pitches
        std::bitset<128> pitches;

        bool remembers(int anInstance) const { return instance == anInstance && pitches.any(); }
    };
    // The same pitch can sound twice in one instance: two pads, overlapping Harmonizer chords, or a pad and
    // the pattern. To the synth it is one note, so it follows the hardest pressed of all its pads, and a pad
    // before none. A note-off ends the one whose pads are no longer held, else the oldest.
    struct Sounding {
        int instance;
        uint8_t pitch;
        uint16_t pads;  // one bit each
        bool hardest;
    };
    struct State {
        std::array<Pad, kPads> pads;
        std::vector<int> owners;
        std::vector<Sounding> sounding;                        // oldest first
        std::vector<std::pair<int, uint8_t>> unmatched;        // instance and pitch, since the held pads changed
        VelocityMap velocities;

        void apply(const PadEvent &event);
        void apply(const HostNote &note);
        void forget(int instance);
        bool owns(int instance) const;
        bool anyHeld() const;
        uint16_t padsFor(const HostNote &note);
        int pressFor(const HostNote &note);
        void play(int pad, const HostNote &note);
        uint16_t rememberedBy(const HostNote &note) const;
        bool pairUnknown(const HostNote &note);
        void end(const HostNote &note);
    };

    void add(const Event &event);

    State settled_, now_;
    std::deque<Event> recent_;  // between settled_ and now_, in order
};

} // namespace touchingpads
