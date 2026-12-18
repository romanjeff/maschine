// The notes that come right after a press, told apart by their velocity. Part of PadRules, whose rule 1 this is.
#pragma once

#include "core/Events.h"
#include "core/VelocityMap.h"

#include <array>
#include <cstdint>
#include <vector>

namespace touchingpads {

constexpr int kPads = 16;

/// From the bottom row up, as Keyboard mode lays out rising notes.
inline int orderOf(int pad) { return (3 - pad / 4) * 4 + pad % 4; }
inline bool lower(int padA, int padB) { return orderOf(padA) < orderOf(padB); }

/// Events must come in order. Knows nothing about what pads played before.
class PressMatcher {
public:
    static constexpr int64_t kWindowNs = 6'000'000;

    void press(const PadEvent &event);
    /// Before anything later is asked or told: presses whose window has passed wait no longer. One that got
    /// only a misfit speaks against the velocity map.
    void advance(int64_t ns);

    /// The pads that made these notes of one block and one velocity, one for each pitch; empty if none did.
    /// Their presses then wait no longer.
    std::vector<int> match(const std::vector<uint8_t> &pitches, int velocity);

    /// The pad of the only press that waits for a note, or -1.
    int onlyWaiting() const;
    /// A note came that may have been this waiting press's, but for its velocity. Only the first one counts.
    void misfit(int pad, int velocity);

    /// True for a press or a pressure that can have given this velocity, as far as known.
    bool fits(int value, int velocity) const;
    /// Stricter: within 1, which all measured notes are, and only if the map is trusted.
    bool matches(int value, int velocity) const;
    /// The velocity says nothing about the press, as with Fixed Velocity.
    bool allAlike() const { return velocities_.flat(); }
    double expectedVelocity(int pressValue) const { return velocities_.expected(pressValue); }
    int pressValue(int pad) const { return presses_[pad].value; }

private:
    struct Press {
        bool waiting = false;
        int64_t ns = 0;
        int value = 0;
        int misfit = 0;  // a velocity; 0 if none
    };
    std::array<Press, kPads> presses_;
    VelocityMap velocities_;
};

} // namespace touchingpads
