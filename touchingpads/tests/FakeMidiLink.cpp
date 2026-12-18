#include "tests/FakeMidiLink.h"

#include "io/MidiLink.h"

#include <chrono>
#include <stdexcept>
#include <thread>

namespace touchingpads {

bool MidiLink::open()
{
    if (!fake::openWorks)
        return false;
    ++fake::opened;
    noteOns_.clear();
    return true;
}

void MidiLink::close() { ++fake::closed; }

void MidiLink::wait(int timeoutMs)
{
    ++fake::waits;
    if (fake::spin)
        return;
    do
        std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs));
    while (fake::stall);
}

void MidiLink::poll(std::vector<OutNote> &out, int64_t)
{
    switch (fake::failure.exchange(fake::Failure::None)) {
    case fake::Failure::Standard: throw std::runtime_error("made by the test");
    case fake::Failure::Strange: throw 1;
    case fake::Failure::None: break;
    }
    const std::lock_guard lock(fake::mutex);
    out.insert(out.end(), fake::incoming.begin(), fake::incoming.end());
    for (const OutNote &n : fake::incoming)
        if (n.on)
            countNoteOn({14, 0});
    fake::incoming.clear();
    if (fake::rescan.exchange(false))
        ++scans_;
}

void MidiLink::countNoteOn(PortAddress from)
{
    if (noteOns_.empty())
        noteOns_.push_back({from, 0});
    ++noteOns_[0].count;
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
