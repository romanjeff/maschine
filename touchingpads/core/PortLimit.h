// Keeps room for notes on the MIDI ports.
#pragma once

#include <algorithm>
#include <cstdint>
#include <map>

namespace touchingpads {

/// Lets `burst` messages through at once and `perSecond` in the long run: never more than both together in a second.
class Bucket {
public:
    Bucket(int burst, int perSecond) : cost_(1'000'000'000 / perSecond + 1), most_(burst * cost_), credit_(most_) {}

    /// Takes the room for all these messages, or says that there is not enough.
    bool take(int messages, int64_t now)
    {
        credit_ = std::min(most_, credit_ + std::max<int64_t>(0, now - ns_));
        ns_ = now;
        if (credit_ < messages * cost_)
            return false;
        credit_ -= messages * cost_;
        return true;
    }

private:
    int64_t cost_;  // ns of waiting that one message takes
    int64_t most_, credit_;
    int64_t ns_ = 0;
};

/// The setup, program and knob messages of all instances, port by port: at most 300 in any second, next to the 400 for
/// pressure. A DIN port carries about 1,000, so there is always room for notes.
class PortLimit {
public:
    static constexpr int kBurst = 12, kPerSecond = 288;

    /// Room for messages that belong together, at most kBurst. Once somebody has been refused, the port is closed until
    /// the next tick: who asks later in a tick is less urgent, and must not use up what the first one is waiting for.
    bool take(int port, int messages, int64_t now)
    {
        Port &p = ports_[port];
        if (p.closedNs == now)
            return false;
        if (p.bucket.take(messages, now))
            return true;
        p.closedNs = now;
        return false;
    }

private:
    struct Port {
        Bucket bucket{kBurst, kPerSecond};
        int64_t closedNs = INT64_MIN;  // the tick in which somebody was refused
    };
    std::map<int, Port> ports_;
};

} // namespace touchingpads
