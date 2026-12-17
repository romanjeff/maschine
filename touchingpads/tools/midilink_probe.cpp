// Shows on the device what the plug-in's MIDI connection sees, without the plug-in: Maschine's ports, where they go,
// then for some seconds the notes that Maschine sends, and ports that come and go. Sends nothing, unless told to.
#include "core/Events.h"
#include "io/Log.h"
#include "io/MidiLink.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace touchingpads;

namespace {

/// A whole number from low to high; anything else ends the program.
int number(const char *text, int low, int high, const char *what)
{
    char *end = nullptr;
    const long n = strtol(text, &end, 10);
    if (end == text || *end || n < low || n > high) {
        fprintf(stderr, "%s must be a number from %d to %d, not '%s'\n", what, low, high, text);
        exit(2);
    }
    return static_cast<int>(n);
}

int usage()
{
    fprintf(stderr, "midilink_probe [SECONDS] [--send PORT CHANNEL CC VALUE]\n"
                    "  SECONDS  how long to listen; 0 without it\n"
                    "  --send   one CC. PORT is the number in \"port 0 '...' is there\", CHANNEL is 1 to 16\n");
    return 2;
}

} // namespace

int main(int argc, char **argv)
{
    int next = 1, seconds = 0;
    if (next < argc && argv[next][0] != '-')
        seconds = number(argv[next++], 0, 3600, "SECONDS");
    const bool send = next < argc && strcmp(argv[next], "--send") == 0;
    if (argc != next + (send ? 5 : 0))
        return usage();
    MidiMsg message{};
    if (send) {
        message.port = number(argv[next + 1], 0, 255, "PORT");
        message.status = static_cast<uint8_t>(0xB0 | (number(argv[next + 2], 1, 16, "CHANNEL") - 1));
        message.d1 = static_cast<uint8_t>(number(argv[next + 3], 0, 127, "CC"));
        message.d2 = static_cast<uint8_t>(number(argv[next + 4], 0, 127, "VALUE"));
    }

    Log log;
    MidiLink link(log, MidiLink::Where::Outside);
    if (!link.open())
        return 1;
    bool sent = true;
    if (send && (sent = link.send(message)))
        log.line("sent CC %d = %d to port %d '%s' ch %d", message.d1, message.d2, message.port,
                 link.portName(message.port).c_str(), (message.status & 15) + 1);
    std::vector<OutNote> notes;
    for (const int64_t end = nowNs() + seconds * 1'000'000'000LL; nowNs() < end;) {
        link.wait(20);
        link.poll(notes, nowNs());
        for (const OutNote &n : notes)
            log.line("note %s on port %d ch %d: pitch %d v%d", n.on ? "on" : "off", n.port, n.channel + 1, n.pitch, n.velocity);
        notes.clear();
    }
    link.close();
    return sent ? 0 : 1;
}
