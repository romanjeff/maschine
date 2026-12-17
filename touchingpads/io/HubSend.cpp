// The Hub's part of sending: messages to their ports, and what happens after a failure. All on the Hub thread.
#include "io/Hub.h"

#include "core/Engine.h"

#include <algorithm>
#include <chrono>
#include <thread>
#include <vector>

namespace touchingpads {

namespace {

constexpr int64_t kRetryNs = 1'000'000'000;
constexpr int64_t kFinishNs = 500'000'000;  // enough for 200 zeros on one port
constexpr int64_t kFinishRetryNs = 30'000'000;

// TEMPORARY, to try out the learned destination; Task 7 replaces it by the preset's knobs.
constexpr int kTestKnob = kFirstCc;
constexpr int kTestCc = 79;   // filter resonance on Peak

} // namespace

/// Sends and clears the messages. After a failure the rest for that port is not even tried.
void Hub::deliver(std::vector<MidiMsg> &messages, Engine &engine)
{
    std::vector<int> failed;
    for (const MidiMsg &m : messages)
        if (std::find(failed.begin(), failed.end(), m.port) != failed.end() || !link_.send(m)) {
            failed.push_back(m.port);
            engine.sendFailed(m, nowNs());
        }
    messages.clear();
}

/// All instances are gone: sends the zeros that still wait, so that no synth keeps its pressure.
void Hub::finish(Engine &engine)
{
    std::vector<MidiMsg> messages;
    std::vector<OutNote> ignored;
    std::vector<int> left;
    int64_t retryNs = 0;
    for (const int64_t end = nowNs() + kFinishNs;;) {
        const int64_t now = nowNs();
        if (now >= retryNs) {
            engine.retryNow();
            retryNs = now + kFinishRetryNs;
        }
        engine.tick(now, messages);
        deliver(messages, engine);
        left = engine.raisedPorts();
        const bool hope = std::any_of(left.begin(), left.end(), [this](int port) { return link_.isThere(port); });
        if (!hope || now >= end)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(kWakeMs));
        link_.poll(ignored, now);  // a port may go or return
        ignored.clear();
    }
    for (const int port : left)
        log_.line("pressure is left on '%s': it could not be set back to 0", link_.portName(port).c_str());
}

void Hub::sendKnob(Slot &slot, Watched &w)
{
    const Knob knob = slot.knobs[kTestKnob];
    const int value = stepOf(knob.value, specOf(kTestKnob).steps);
    if (value != w.lastCcValue)
        w.unsent = w.destination.known();
    if (knob.loaded)
        w.unsent = false;
    w.lastCcValue = value;
    if (!w.unsent)
        return;
    const int64_t now = nowNs();
    if (w.sendFailed && now < w.retryNs && link_.scans() == w.failedScan)
        return;
    w.sendFailed = !link_.send({w.destination.port, static_cast<uint8_t>(0xB0 | w.destination.channel), kTestCc,
                                static_cast<uint8_t>(value)});
    w.unsent = w.sendFailed;
    w.retryNs = now + kRetryNs;
    w.failedScan = link_.scans();
}

} // namespace touchingpads
