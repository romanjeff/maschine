// Notices when a loop that should wait does not. With real-time priority it would leave nothing to ordinary threads.
#pragma once

#include <cstdint>

namespace touchingpads {

class SpinGuard {
public:
    static constexpr int64_t kQuickNs = 100'000;  // a wait that deserves the name takes longer
    static constexpr int kMaxQuick = 50;          // in a row; a burst of MIDI makes a few

    /// After each turn: how long its wait took. Not the whole turn: on a slow or busy CPU the work alone may take
    /// longer than kQuickNs, and the loop would spin unnoticed. True if the loop must now sleep by itself, and after
    /// every further turn until one has waited.
    bool mustSleep(int64_t waitNs)
    {
        quick_ = waitNs < kQuickNs ? quick_ + (quick_ < kMaxQuick) : 0;
        return quick_ == kMaxQuick;
    }

private:
    int quick_ = 0;
};

} // namespace touchingpads
