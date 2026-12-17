// The sounding notes of one instance, and the pressure each of them should have.
#pragma once

#include "core/Events.h"
#include "core/PressureOut.h"
#include "core/Settings.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace touchingpads {

class PadMatcher;

/// A note that left Maschine and that no instance's note has been found for yet.
struct Started {
    OutNote note;
    bool ended = false;
    int64_t endNs = 0;
};

/// A note is known from two sides: the host gives it to the plug-in, and Maschine sends it out. Either side can be
/// read first. It gets pressure only once both have begun and while neither has ended.
class PressureEngine {
public:
    static constexpr size_t kMaxNotes = 128;        // only reached if note-offs get lost
    static constexpr int64_t kPairNs = 100'000'000;  // an ended note waits this long for its other side

    explicit PressureEngine(int instance) : instance_(instance) {}

    void set(const Settings &settings) { settings_ = settings; }
    void setPlaying(bool playing) { playing_ = playing; }
    void onHostNote(const HostNote &note);
    void onHostPressure(int pitch, int value);
    /// Ends the oldest note that sounds there: one that the host has already ended, or else has not.
    /// False if there is none.
    bool onOutNoteOff(const OutNote &note, bool hostEnded);

    /// Looks among the started notes for those of this instance, and takes them out.
    void findStarted(const Destination &destination, int transpose, std::vector<Started> &started, uint64_t &lastNote);
    /// Adds what the sounding notes ask for.
    void ask(const PadMatcher &matcher, const Destination &destination, std::vector<Wanted> &wanted) const;
    void forgetEnded(int64_t now);

private:
    struct Note {
        HostNote host;
        bool hostEnded = false, outEnded = false;
        int64_t endNs = 0;
        // Where it went out. No port if not seen yet.
        Destination place;
        uint8_t outPitch = 0;
        uint64_t number = 0;

        bool ended() const { return hostEnded || outEnded; }
        bool at(const Destination &d) const { return place.known() && place.port == d.port && place.channel == d.channel; }
    };
    Wanted pressureOf(const Note &note, const PadMatcher &matcher) const;

    const int instance_;
    Settings settings_;
    bool playing_ = false;
    std::vector<Note> notes_;  // oldest first
    std::array<uint8_t, 128> hostPressure_{};  // by pitch; counts only while the pitch sounds
};

} // namespace touchingpads
