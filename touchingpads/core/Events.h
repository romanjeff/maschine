// What the parts of TouchingPads pass to each other. No VST3, ALSA or Linux headers in core/.
#pragma once

#include <chrono>
#include <cstdint>

namespace touchingpads {

/// The clock of every ns field here.
inline int64_t nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/// One report from a pad. type: 0 soft press, 1 hit, 2 and 3 release, 4 pressure.
struct PadEvent {
    int64_t ns;
    uint8_t pad, type;
    uint16_t value;
};

/// A note that Maschine hands to this plug-in instance.
struct HostNote {
    int64_t ns;
    int instance;
    bool on;
    uint8_t pitch, velocity;
    bool playing;
};

/// Pressure for a note that Maschine itself hands to this plug-in instance, as from a pattern. value is 0-127.
struct HostPressure {
    int64_t ns;
    int instance;
    uint8_t pitch, value;
};

/// A note seen leaving Maschine for a MIDI port. channel is 0-15.
struct OutNote {
    int64_t ns;
    int port;
    uint8_t channel;
    bool on;
    uint8_t pitch, velocity;
};

/// Where the Sound's CHANNEL output goes. Unknown until a note has been matched.
struct Destination {
    int port = -1;
    uint8_t channel = 0;
    bool known() const { return port >= 0; }
    bool operator==(const Destination &) const = default;
};

/// A short MIDI message for a port.
struct MidiMsg {
    int port;
    uint8_t status, d1, d2;
};

} // namespace touchingpads
