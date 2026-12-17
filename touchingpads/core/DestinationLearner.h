// Learns where Maschine sends each Sound's notes. A plug-in cannot read the CHANNEL page, but it sees
// the Sound's notes, and it sees every note Maschine sends out: equal notes at the same time belong together.
#pragma once

#include "core/Events.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace touchingpads {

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
    /// Whether no note that is still open can take the instance's destination away. True if it has none.
    bool settled(int instance, int64_t now) const;
    void restore(int instance, Destination destination);  // from a saved project
    void remove(int instance);

    static constexpr int64_t kWindowNs = 20'000'000;
    static constexpr size_t kMaxOpen = 128;  // open notes on each side

private:
    struct State {
        Destination destination;
        int transpose = 0;
        int64_t delayNs = 0;
        bool matched = false;  // the transpose is learned, not assumed
    };
    struct Host {
        HostNote note;
        uint64_t id;
        bool used;   // by an out note that is settled
        bool taken;  // in the current pass of resolve()
    };
    struct Out {
        OutNote note;
        int instance = -1;  // whose note it is, as far as known now
        bool exact = false;
        uint64_t host = 0;
        State after;        // that instance's state with this match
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
    void resolve();
    void resolveUnclear(Out &out);
    void assign(Out &out, Host &host);
    static bool same(const Host &host, const Out &out);
    bool fits(const Host &host, const Out &out) const;

    std::vector<State> settled_, current_;  // by instance: before and after the matches still open
    std::vector<Host> hosts_;               // oldest first, as are outs_
    std::vector<Out> outs_;
    std::vector<Candidate> candidates_;     // by instance; only within resolve()
    bool changed_ = false;                  // notes have come in since resolve()
    int64_t now_ = 0;
    uint64_t nextId_ = 1;
};

} // namespace touchingpads
