// Which of the ALSA ports are Maschine's outputs. No ALSA in here.
#pragma once

#include "io/PortTable.h"

#include <string>
#include <unistd.h>
#include <vector>

namespace touchingpads {

/// A port of some program that others may listen to.
struct ProgramPort {
    PortAddress address;
    std::string client;
    bool ours;  // it belongs to the process that we are in
};

struct MaschinePorts {
    std::vector<PortAddress> ports;
    std::string client;      // its name; empty if there are no ports
    bool byProcess = false;  // else by name
    bool operator==(const MaschinePorts &) const = default;
};

/// What the sequencer calls the process id of a client is that of the thread that opened it, not only of the first one.
inline bool isOurThread(int id)
{
    return id > 0 && access(("/proc/self/task/" + std::to_string(id)).c_str(), F_OK) == 0;
}

/// The ports of our own process, whatever the client is called. If it has none, those of the client with this name.
inline MaschinePorts findMaschine(const std::vector<ProgramPort> &all, const std::string &name)
{
    MaschinePorts found;
    for (const bool byProcess : {true, false}) {
        found.byProcess = byProcess;
        for (const ProgramPort &p : all)
            if (byProcess ? p.ours : p.client == name) {
                found.ports.push_back(p.address);
                found.client = p.client;
            }
        if (!found.ports.empty())
            break;
    }
    return found;
}

} // namespace touchingpads
