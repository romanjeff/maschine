// Learns where Maschine sends each Sound's notes. A plug-in cannot read the CHANNEL page, but it sees
// the Sound's notes, and it sees every note Maschine sends out: equal notes at the same time belong together.
#pragma once

#include "core/Events.h"

#include <cstdint>
#include <map>
#include <vector>

namespace touchingpads {

/// Events may come in either order. A match stays open to correction until its window has passed,
/// because a later note can show that it was not as clear as it looked. Not thread-safe.
class DestinationLearner {
public:
    void onHostNote(const HostNote &note);
    void onOutNote(const OutNote &note);

    Destination destination(int instance) const;
    int transpose(int instance) const;    // out pitch minus host pitch; 0 until learned
    int64_t delayNs(int instance) const;  // of the last match: out note minus host note
    void restore(int instance, Destination destination);  // from a saved project
    void remove(int instance);

    static constexpr int64_t kWindowNs = 20'000'000;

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

    void advance(int64_t ns);
    void settleOldest();
    void settleAll();
    void resolve();
    void resolveUnclear(Out &out);
    void assign(Out &out, Host &host);
    static bool same(const Host &host, const Out &out);
    bool fits(const Host &host, const Out &out) const;

    std::map<int, State> settled_, current_;  // before and after the matches still open
    std::vector<Host> hosts_;                 // oldest first, as are outs_
    std::vector<Out> outs_;
    int64_t now_ = 0;
    uint64_t nextId_ = 1;
};

} // namespace touchingpads
