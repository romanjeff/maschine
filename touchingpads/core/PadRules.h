// The rules that decide which pad a note belongs to. Part of PadMatcher, which brings the events in order.
#pragma once

#include "core/Events.h"
#include "core/PressMatcher.h"

#include <array>
#include <bitset>
#include <cstdint>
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
///    A press that got only a note with a wrong velocity speaks against the map, unless another instance owns the
///    pads or another held pad remembers the pitch. Known limit: a pattern in the instance being played can look
///    like that, and so can one beside presses without notes, such as choosing patterns. Three such presses in a
///    row make the map untrusted and start a new one. Three presses in a row within 1 of the old map bring that
///    back; otherwise the new one is trusted once 16 in a row have agreed with it.
/// 2. Held pads that remember the pitch, or else the pitch 12, 24, ... lower (arp octaves), unless they are all
///    clearly off. If so, the note belongs to the pad that it shows by velocity, else to none.
///    Velocity shows a pad if that pad matches, all other held pads are clearly off, and an arp runs on it: a
///    pitch that it remembers has sounded again since its press, not clearly off, and at most 2 s ago. Without an
///    arp, a pattern's constant velocity would do. Known limit: a pattern that also plays the pad's own pitch, or
///    that pitch octaves up, looks like an arp.
///    A map that has learned the same velocity for every press shows nothing.
/// 2b. A pitch that no held pad remembers: the pad that its velocity shows, if the pitch has matched that pad
///    before, also the last time it matched any. The pad does not remember the pitch: it may still be a
///    pattern's, matching by chance.
/// 3. Unknown pads: held, without a note near the press, and nothing they remember has sounded since (not clearly
///    off). The pitches that no pad explains are collected until the held pads change. When one repeats and there
///    are as many as unknown pads, they belong together, rising pitch to rising pad order. Not if one of them was
///    clearly off its pad when it last sounded, or has matched another pad twice.
/// 4. The hardest pressed pad if Maschine is stopped, none if it plays (probably a pattern).
struct PadRules {
    static constexpr int kNoPad = -1, kHardest = -2;
    static constexpr int64_t kArpNs = 2'000'000'000;  // an arp's pad sounds again within this time
    static constexpr int64_t kNever = INT64_MIN / 2;

    struct Pad {
        bool held = false;
        uint16_t value = 0, valueBefore = 0;  // the last two pressures since the release; 0 if none
        // What it played last, kept after its release. No pitches if unknown.
        int instance = -1;
        uint8_t root = 0;  // the first of pitches
        std::bitset<128> pitches;
        bool noted = false;    // the latest press got its notes (rule 1), in this instance
        bool sounded = false;  // one of pitches has sounded since the latest press
        int64_t arpNs = kNever;  // when one last did, after the press's own notes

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
    // A pitch that no pad remembers, and the pads that were clearly off when it last sounded (rule 3).
    struct Unmatched {
        int instance;
        uint8_t pitch;
        uint16_t off;  // one bit each
    };
    // A pitch that no pad remembers, and the pad whose velocity it had (rule 2b).
    struct Match {
        int instance;
        uint8_t pitch;
        int pad;
        bool repeated;
    };
    struct Decided {
        HostNote note;
        int pad;
    };

    std::array<Pad, kPads> pads;
    std::vector<int> owners;
    std::vector<Sounding> sounding;    // oldest first
    std::vector<Unmatched> unmatched;  // since the held pads changed
    std::vector<Match> matches;        // one for each instance and pitch at most
    PressMatcher presses;

    void apply(const PadEvent &event);
    /// The notes of one block, in their order. Reports what each new one got, if wanted.
    void apply(const std::vector<HostNote> &block, std::vector<Decided> *decided = nullptr);
    void forget(int instance);
    bool owns(int instance) const;
    /// The hardest pressed of some pads, one bit each; a held one before any other. kNoPad if there are none.
    int hardestOf(uint16_t some) const;
    uint16_t held() const;

private:
    std::vector<int> matchPresses(const std::vector<uint8_t> &pitches, const HostNote &first);
    void play(int pad, int instance, uint8_t pitch, bool first);
    Sounding follow(const HostNote &note);
    uint16_t rememberedBy(const HostNote &note) const;
    bool elsewhere(int pad, int instance) const;
    bool arpRuns(int pad, int64_t ns) const { return ns - pads[pad].arpNs <= kArpNs; }
    bool clearlyOff(int pad, int velocity) const;
    int onlyMatch(const HostNote &note) const;
    int repeatedMatch(const HostNote &note);
    bool pairUnknown(const HostNote &note);
    void end(const HostNote &note);
};

} // namespace touchingpads
