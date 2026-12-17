// The connection to ALSA: hears what Maschine sends to its MIDI ports and sends messages to the same ports.
#pragma once

#include "core/Events.h"
#include "io/FindMaschine.h"
#include "io/PortTable.h"

#include <cstdint>
#include <string>
#include <vector>

struct _snd_seq;  // ALSA's handle; its header stays out of here so that tests can do without ALSA

namespace touchingpads {

class Log;

/// Hub thread only. Port numbers are PortTable's: they outlive close() and a replug.
class MidiLink {
public:
    /// Inside: this code runs in Maschine's own process. Outside: in a program of its own, tools/midilink_probe.cpp,
    /// which knows Maschine only by name, and wants every announcement in the log.
    enum class Where { Inside, Outside };

    explicit MidiLink(Log &log, Where where = Where::Inside) : log_(log), where_(where) {}

    /// Own ALSA client, subscribed to every readable port of Maschine. False if ALSA cannot be used.
    bool open();
    void close();

    /// Returns when MIDI has come in, or after the timeout.
    void wait(int timeoutMs);

    /// Adds the notes Maschine has sent since the last call. Also follows ports that come and go.
    void poll(std::vector<OutNote> &out, int64_t now);

    /// False if the port is gone or refuses it, or for a message this plug-in has no business sending.
    /// Logs the first failure of a port, and the first success after it.
    bool send(const MidiMsg &message);

    /// Goes up whenever ports or connections may have changed: a failed send is then worth another try.
    uint32_t scans() const { return scans_; }

    /// Whether the port exists, as of the last poll().
    bool isThere(int port) const;
    int portByName(const std::string &name);  // -1 if absent
    std::string portName(int port) const;

    /// How many note-ons each of Maschine's ports has sent since open(), those without a hardware port included.
    struct NoteOns {
        PortAddress from;
        uint64_t count;
    };
    const std::vector<NoteOns> &noteOns() const { return noteOns_; }

private:
    struct Source {  // one of Maschine's output ports
        PortAddress address;
        int target;  // the hardware port it is connected to, or -1
        bool operator==(const Source &) const = default;
    };
    void rescan();
    void countNoteOn(PortAddress from);

    Log &log_;
    const Where where_;
    _snd_seq *seq_ = nullptr;
    int in_ = -1, out_ = -1;
    PortTable ports_;
    MaschinePorts maschine_;  // as last found
    std::vector<Source> sources_;
    std::vector<NoteOns> noteOns_;
    std::vector<bool> failing_;  // by port number
    bool rescanWanted_ = false, inputFailed_ = false;
    uint32_t scans_ = 0;
};

} // namespace touchingpads
