// Decides which pad made a note. Maschine does not say, and a pad's note changes with Keyboard mode's
// octave, root and scale, so each pad's note is learned. A wrong pad bends the wrong note: if in doubt, no pad.
#pragma once

#include "core/Events.h"
#include "core/PressMatcher.h"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>
#include <variant>
#include <vector>

namespace touchingpads {

/// The rules for a new note, in this order. "Expected" is the velocity that the VelocityMap expects for a
/// press or a pressure. While the map is not trusted, velocity says nothing: rule 1 takes any, and the rest
/// goes by pitch alone. An arp's notes have the velocity of the pad's pressure, sometimes of the one before a
/// change that has only just come; an arpeggiated Harmonizer's added notes have that of the press. So a held
/// pad MATCHES a note that is within 1 of what is expected from its press or one of its last two pressures,
/// and is CLEARLY OFF if the note is more than 4 off all three.
///
/// 1. Presses of the last 6 ms that have no notes yet. Notes of one block and one velocity are one group.
///    - As many presses within 1 of the velocity as the group has notes, and at least two: one note each,
///      rising pitch to rising pad order.
///    - Otherwise all notes go to the nearest press within 4, or to the earliest if several are within 1 of
///      the nearest or the map is not trusted.
///    The pad then remembers these notes instead of earlier ones. If the first one has moved by whole octaves,
///    the notes of all pads move along; if by anything else, the other pads' notes are forgotten. The instance
///    of the notes owns the pads until none is held. The other rules are for owners only.
///    A press that got only a note with a wrong velocity speaks against the map. Known limit: a pattern in the
///    instance being played can look like that; three such presses in a row make the map untrusted for a while.
/// 2. Held pads that remember the pitch, or else the pitch 12, 24, ... lower (arp octaves). If they are all
///    clearly off: the one held pad that matches, if all others are clearly off, else no pad.
/// 2b. A pitch that no held pad remembers: the one held pad that matches, if all others are clearly off and the
///    same was true for this pitch and pad before, since the pad's press. The pad does not remember the pitch:
///    it may be a pattern's, matching by chance.
/// 3. Unknown pads: held, without a note near the press, and nothing they remember has sounded since. The
///    pitches that no pad explains are collected until the held pads change. When one repeats and there are as
///    many as unknown pads, they belong together, rising pitch to rising pad order; unless rule 2b has given one
///    of them to another pad.
/// 4. The hardest pressed pad if Maschine is stopped, none if it plays (probably a pattern).
///
/// Pads and notes come through two queues, so an event may be read after a later one, and a block note by
/// note. The matcher keeps the state from before the last kLateNs and the events since; if an event belongs
/// further back, those events are gone through again. All answers are as if everything had come in order.
/// Not thread-safe, not even the questions: the work is done at the first one after new events.
class PadMatcher {
public:
    static constexpr int kNoPad = -1, kHardest = -2;
    static constexpr int64_t kLateNs = 20'000'000;

    void onPad(const PadEvent &event) { add(event); }
    void onNote(const HostNote &note) { add(note); }
    /// The instance is gone; its number may be given to another one.
    void remove(int instance);

    /// 0-15, kNoPad or kHardest (follow hardestHeld), for a sounding note; kNoPad for any other.
    int padFor(int instance, int pitch) const;
    /// The instance has received the notes of a press since a pad was first held.
    bool owns(int instance) const { return now().owns(instance); }
    /// Latest pressure, 0-4095. How hard the pad was hit is not a pressure and not in here.
    uint16_t value(int pad) const { return now().pads[pad].value; }
    int hardestHeld() const;  // kNoPad if none

private:
    using Event = std::variant<PadEvent, HostNote>;
    struct Pad {
        bool held = false;
        uint16_t value = 0, valueBefore = 0;  // the last two pressures since the release; 0 if none
        // What it played last, kept after its release. No pitches if unknown.
        int instance = -1;
        uint8_t root = 0;  // the first of pitches
        std::bitset<128> pitches;
        bool noted = false;    // the latest press got its notes (rule 1), in this instance
        bool sounded = false;  // one of pitches has sounded since the latest press

        bool remembers(int anInstance) const { return instance == anInstance && pitches.any(); }
        void remember(int anInstance, uint8_t pitch);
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
    // A pitch that no pad remembers, and the pad whose velocity it had (rule 2b).
    struct Match {
        int instance;
        uint8_t pitch;
        int pad;
        bool repeated;
    };
    struct State {
        std::array<Pad, kPads> pads;
        std::vector<int> owners;
        std::vector<int> played;                         // instances that ever got the notes of a press
        std::vector<Sounding> sounding;                  // oldest first
        std::vector<std::pair<int, uint8_t>> unmatched;  // instance and pitch, since the held pads changed
        std::vector<Match> matches;                      // one for each instance and pitch at most
        PressMatcher presses;

        void apply(const PadEvent &event);
        void apply(const std::vector<HostNote> &block);
        void forget(int instance);
        bool owns(int instance) const;

    private:
        bool anyHeld() const;
        std::vector<int> matchPresses(const std::vector<uint8_t> &pitches, const HostNote &first);
        void play(int pad, int instance, uint8_t pitch, bool first);
        Sounding follow(const HostNote &note);
        uint16_t rememberedBy(const HostNote &note) const;
        bool elsewhere(int pad, int instance) const;
        bool clearlyOff(int pad, int velocity) const;
        int onlyMatch(const HostNote &note) const;
        int repeatedMatch(const HostNote &note);
        bool pairUnknown(const HostNote &note);
        void end(const HostNote &note);
    };

    void add(const Event &event);
    static size_t applyNext(State &state, const std::deque<Event> &events, size_t from);
    const State &now() const;

    State settled_;
    std::deque<Event> recent_;  // since settled_, in order
    mutable State now_;         // settled_ and the first applied_ of recent_, unless replay_ is set
    mutable size_t applied_ = 0;
    mutable bool replay_ = false;
};

} // namespace touchingpads
