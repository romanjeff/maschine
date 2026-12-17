// Learns where Maschine sends each Sound's notes. A plug-in cannot read the CHANNEL page, but it sees
// the Sound's notes, and it sees every note Maschine sends out: equal notes at the same time belong together.
#pragma once

#include "core/Events.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace touchingpads {

/// One match may be a coincidence: another Sound plays the same velocity at the same moment. So a new place (port,
/// channel and transpose) takes two matches that agree, with no note of that instance between them that went
/// somewhere else or nowhere. With a transpose, the two must be of different pitches: a pattern's coincidence of one
/// pitch may come again and again. Two notes of one chord count. Known limit: so do two notes of another Sound that
/// plays the same intervals at the same time, while this one's own notes do not go out.
///
/// Events may come in either order. A match stays open to correction until its window has passed,
/// because a later note can show that it was not as clear as it looked. Not thread-safe.
class DestinationLearner {
public:
    // Both only take the note in. The work is done once, at the next question, however many came.
    // Note-offs are ignored: a note that was held while the CHANNEL page changed still ends at its old place.
    void onHostNote(const HostNote &note);
    void onOutNote(const OutNote &note);

    // Instances are small numbers from 0: they index a table.
    Destination destination(int instance) const;
    int transpose(int instance) const;    // out pitch minus host pitch; 0 until learned
    int64_t delayNs(int instance) const;  // of the last match: out note minus host note
    void restore(int instance, Destination destination);  // from a saved project
    void remove(int instance);

    /// For the counts, if no further note comes: no note from more than a window before ns is still to come.
    void settleUntil(int64_t ns) { advance(ns); }
    /// What became of the note-ons whose window has passed.
    struct Counts {
        uint64_t matched = 0, hostAlone = 0, outAlone = 0;
        bool operator==(const Counts &) const = default;
    };
    const Counts &counts() const { return counts_; }
    /// Those that found no partner, since the last call; at most kMaxOpen of each kind.
    std::vector<HostNote> takeHostAlone() { return std::exchange(hostAlone_, {}); }
    std::vector<OutNote> takeOutAlone() { return std::exchange(outAlone_, {}); }

    static constexpr int64_t kWindowNs = 20'000'000;
    static constexpr size_t kMaxOpen = 128;  // open notes on each side

private:
    /// Where an out note says that a host note went.
    struct Match {
        Destination place;
        int transpose = 0;
        int64_t delayNs = 0;
        bool agrees(const Match &other) const { return place == other.place && transpose == other.transpose; }
    };
    struct State {
        Match current;         // what is told: no place until learned or restored
        bool matched = false;  // the transpose is learned, not assumed
        std::optional<Match> last;      // the latest match, wherever it went
        std::optional<Match> proposed;  // what one more match would confirm
        uint8_t proposedPitch = 0;      // the host pitch of its first match
    };
    struct Host {
        HostNote note;
        uint64_t id;
        bool settled;                // the match is final
        std::optional<Match> match;  // in the current pass of resolve(), if not settled
    };
    struct Out {
        OutNote note;
        bool matched = false;  // in the current pass of resolve()
        uint64_t host = 0;
    };
    /// The places one instance's open notes could have gone to: none, one or several.
    struct Places {
        const OutNote *first = nullptr;
        bool several = false;
        void add(const OutNote &note);
        bool otherThan(const OutNote &note) const;
    };
    struct Candidate {
        Places all, fitting;
    };

    State &state(std::vector<State> &states, int instance);
    State current(int instance) const;
    void advance(int64_t ns);
    void settle(size_t count);
    void settleAll();
    void forgetHosts(size_t count, bool tell);
    void resolve();
    void follow(int instance = -1);
    static void apply(State &state, const Host &host);
    void resolveUnclear(Out &out);
    static void assign(Out &out, Host &host);
    static bool same(const Host &host, const Out &out);
    bool fits(const Host &host, const Out &out) const;

    std::vector<State> settled_, current_;  // by instance: before and after the notes in hosts_
    std::vector<Host> hosts_;               // oldest first, as are outs_
    std::vector<Out> outs_;
    std::vector<Candidate> candidates_;     // by instance; only within resolve()
    bool changed_ = false;                  // notes have come in since resolve()
    int64_t now_ = 0;
    uint64_t nextId_ = 1;
    Counts counts_;
    std::vector<HostNote> hostAlone_;
    std::vector<OutNote> outAlone_;
};

} // namespace touchingpads
