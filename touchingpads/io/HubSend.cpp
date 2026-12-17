// The Hub's part of sending: messages to their ports, and what happens after a failure. All on the Hub thread.
#include "io/Hub.h"

#include "core/Engine.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <thread>
#include <vector>

namespace touchingpads {

namespace {

constexpr int64_t kFinishNs = 500'000'000;  // enough for 200 zeros on one port
constexpr int64_t kFinishRetryNs = 30'000'000;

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

/// Setup messages, then bank and program, then knobs: for all instances, because two can play one synth.
void Hub::sendPresets(const std::array<int, kMaxInstances> &states, std::array<Watched, kMaxInstances> &watched, int64_t now)
{
    const PresetOut::Send send = [this](const MidiMsg &message) { return link_.send(message); };
    const auto forEach = [&](const auto &act) {
        for (int i = 0; i < kMaxInstances; ++i)
            // Not while a newer place or preset waits to be taken over: nothing of the old one may go out then.
            if (states[i] == kActive && slots_[i].loads == watched[i].loadsSeen && slots_[i].presets == watched[i].presetsSeen)
                act(i, watched[i].out);
    };
    forEach([&](int i, PresetOut &out) {
        if (out.sendSetup(now, limit_, send))
            log_.line("instance %d: the synth is set up for the preset", i);
    });
    forEach([&](int i, PresetOut &out) {
        if (out.sendProgram(now, limit_, send))
            log_.line("instance %d: program change sent", i);
    });
    std::vector<PresetOut *> all;
    forEach([&](int, PresetOut &out) { all.push_back(&out); });
    PresetOut::sendKnobs(all, now, limit_, send);
}

} // namespace touchingpads
