#include "tests/FakeMidiLink.h"

#include "io/MidiLink.h"

#include <chrono>
#include <thread>

namespace touchingpads {

bool MidiLink::open()
{
    if (!fake::openWorks)
        return false;
    ++fake::opened;
    return true;
}

void MidiLink::close() { ++fake::closed; }

void MidiLink::wait(int timeoutMs)
{
    do
        std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs));
    while (fake::stall);
}

void MidiLink::poll(std::vector<OutNote> &out, int64_t)
{
    const std::lock_guard lock(fake::mutex);
    out.insert(out.end(), fake::incoming.begin(), fake::incoming.end());
    fake::incoming.clear();
    if (fake::rescan.exchange(false))
        ++scans_;
}

bool MidiLink::send(const MidiMsg &message)
{
    ++fake::sendAttempts;
    if (!fake::sendWorks)
        return false;
    const std::lock_guard lock(fake::mutex);
    fake::sent.push_back(message);
    return true;
}

bool MidiLink::isThere(int port) const { return port == 0 && fake::portIsThere; }
int MidiLink::portByName(const std::string &name) { return fake::portIsThere && name == "Fake Synth" ? 0 : -1; }
std::string MidiLink::portName(int port) const { return port == 0 ? "Fake Synth" : ""; }

} // namespace touchingpads
