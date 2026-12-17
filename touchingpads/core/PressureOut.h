// Sends pressure values: smoothed, only when they change, and never so many that notes are held up.
#pragma once

#include "core/Events.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

namespace touchingpads {

/// What a sounding note asks for. Several can ask for the same value of a synth; the highest wins.
struct Wanted {
    int port;
    uint8_t status;     // 0xA0, 0xB0 or 0xD0, with the channel
    uint8_t number;     // note or CC; 0 for channel pressure
    int value;          // 0-127
    int smoothingMs;
    uint64_t note;      // rises with every new note
};

/// One for all instances: they share the ports, and the synths remember values longer than instances live.
/// A value that nobody asks for any more goes to 0 at once, and is remembered here until the 0 is sent.
class PressureOut {
public:
    // At most 400 messages in any second on a port: these together. A burst of 4 gives a chord of four its zeros
    // at once; on DIN it takes 4 ms, which is the longest that pressure can hold up a note. Zeros of ended notes
    // count too, but go before everything else: one of them waits two ticks at most, n of them n * 2.5 ms.
    static constexpr int kBurst = 4, kPerSecond = 396;

    /// Adds at most one message for each value. Returns how many of them are zeros of ended notes: those come first.
    size_t update(int64_t now, const std::vector<Wanted> &wanted, std::vector<MidiMsg> &out);

    /// The message from the last update did not go out. Nothing more goes to its port for a while, or until retryNow().
    void sendFailed(const MidiMsg &message, int64_t now);
    void retryNow();

    /// The ports that have been sent a value other than 0 and no 0 since, each once.
    std::vector<int> raisedPorts() const;

private:
    struct Sent {
        int value = 0;
        bool zeroFirst = false;  // the note of this value is over: 0 must go out, whatever comes next
        int64_t ns = INT64_MIN;  // when it was sent
    };
    struct Value {
        int port = 0;
        uint8_t status = 0, number = 0;
        Sent sent, before;  // before: to go back to if the last message failed
        // The glide, from a moment and a place to the goal.
        int64_t start = 0;
        double from = 0, at = 0;
        int goal = 0;
        int newest = 0;          // what should be out now: at, rounded
        uint64_t lastNote = 0;   // the newest note that asked at the last update
        // Who asks in this update.
        bool asked = false;
        int askedValue = 0, smoothingMs = 0;
        uint64_t oldestNote = 0, newestNote = 0;
    };
    struct Port {
        int64_t credit = kBurst * kCost;
        int64_t ns = 0;
        int64_t retryNs = INT64_MIN;     // after a failure
        int64_t waitNs = kFirstRetryNs;  // after the next one; doubles until something gets through
        bool tried = false, failed = false;  // in the last update
    };
    static constexpr int64_t kFirstRetryNs = 50'000'000;
    static constexpr int64_t kCost = 1'000'000'000 / kPerSecond + 1;  // ns of waiting that one message takes

    static uint64_t keyOf(int port, uint8_t status, uint8_t number);
    void ask(const Wanted &wanted);
    void move(Value &value, int64_t now) const;

    std::map<uint64_t, Value> values_;  // those that are not 0, or may become so
    std::map<int, Port> ports_;
    int64_t now_ = 0;  // of the last update
};

} // namespace touchingpads
