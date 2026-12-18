// An Engine in a pretend Maschine, for engine_test and soak_test.
#pragma once

#include "core/Engine.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

using namespace touchingpads;

inline int64_t ns(double ms) { return static_cast<int64_t>(std::llround(ms * 1e6)); }

using Key = std::tuple<int, int, int>;  // port, status, and the note or CC; 0 for channel pressure
inline Key keyOf(const MidiMsg &m) { return {m.port, m.status, (m.status & 0xF0) == 0xD0 ? 0 : m.d1}; }
inline int valueOf(const MidiMsg &m) { return (m.status & 0xF0) == 0xD0 ? m.d1 : m.d2; }

struct Place {
    int port = 1;
    uint8_t channel = 7;
    int transpose = 0;
    bool operator==(const Place &) const = default;
};

/// An Engine with a clock, a Maschine that sends each note out 1 ms after the plug-in gets it, and ports that can break.
struct Rig {
    static constexpr int kVelocity = 78, kPress = 651;  // they belong together in the velocity map
    Engine engine;
    double ms = 1000;
    std::set<int> broken;
    int attempts = 0;
    std::vector<MidiMsg> sent;    // since take()
    std::map<Key, int> synth;     // the last value of everything that was ever sent
    std::vector<std::pair<double, MidiMsg>> all;
    std::map<int, Place> taught;  // by instance

    explicit Rig(int instances = 1, Settings s = {Mode::Poly, 3, 0.0, 0, 74})
    {
        for (int i = 0; i < instances; ++i) {
            engine.add(i);
            engine.set(i, s);
        }
    }
    void deliver(const std::vector<MidiMsg> &out)
    {
        for (const MidiMsg &m : out) {
            ++attempts;
            if (broken.count(m.port)) {
                engine.sendFailed(m, ns(ms));
                continue;
            }
            sent.push_back(m);
            all.push_back({ms, m});
            synth[keyOf(m)] = valueOf(m);
        }
    }
    void tick()
    {
        std::vector<MidiMsg> out;
        engine.tick(ns(ms), out);
        deliver(out);
    }
    void run(double duration)
    {
        for (const double end = ms + duration; ms < end;) {
            ms += 2;
            tick();
        }
    }
    void remove(int instance)
    {
        std::vector<MidiMsg> out;
        engine.remove(instance, out);
        deliver(out);
    }
    std::vector<MidiMsg> take() { return std::exchange(sent, {}); }

    void press(int pad, int value = kPress) { engine.onPad({ns(ms), static_cast<uint8_t>(pad), 1, static_cast<uint16_t>(value)}); }
    void lift(int pad) { engine.onPad({ns(ms), static_cast<uint8_t>(pad), 3, 0}); }
    void pressure(int pad, int value) { engine.onPad({ns(ms), static_cast<uint8_t>(pad), 4, static_cast<uint16_t>(value)}); }
    void host(bool on, int pitch, int instance = 0, bool playing = false)
    {
        engine.onHostNote({ns(ms), instance, on, static_cast<uint8_t>(pitch), static_cast<uint8_t>(on ? kVelocity : 0), playing});
    }
    void out(bool on, int pitch, Place p = {})
    {
        engine.onOutNote({ns(ms), p.port, p.channel, on, static_cast<uint8_t>(pitch + p.transpose),
                          static_cast<uint8_t>(on ? kVelocity : 0)});
    }
    /// Two notes that the Sound plays by itself, so that its place is learned. Their pitches never come again.
    void teach(Place p = {}, int instance = 0)
    {
        for (int i = 0; i < 2; ++i) {
            const int pitch = lesson_++ % 20;
            host(true, pitch, instance, true);
            out(true, pitch, p);
            run(30);
            host(false, pitch, instance);
            out(false, pitch, p);
            run(4);
        }
        taught[instance] = p;
    }
    /// A pad is pressed and held; its note sounds. If it goes to a new place, that has just been learned.
    void play(int pad, int pitch, Place p = {}, int instance = 0)
    {
        if (!taught.count(instance) || !(taught[instance] == p))
            teach(p, instance);
        press(pad);
        ms += 1;
        host(true, pitch, instance);
        ms += 1;
        out(true, pitch, p);
        run(30);  // all have one velocity: sooner, the next note could not be told from this one
    }
    void stop(int pad, int pitch, Place p = {}, int instance = 0)
    {
        lift(pad);
        host(false, pitch, instance);
        out(false, pitch, p);
        run(4);
    }

private:
    int lesson_ = 0;
};

inline bool is(const MidiMsg &m, int port, int status, int d1, int d2)
{
    return m.port == port && m.status == status && m.d1 == d1 && m.d2 == d2;
}

inline int mostInOneSecond(const std::vector<std::pair<double, MidiMsg>> &all, int port)
{
    size_t from = 0;
    int count = 0, most = 0;
    for (const auto &[ms, m] : all) {
        for (; all[from].first <= ms - 1000; ++from)
            count -= all[from].second.port == port;
        count += m.port == port;
        most = std::max(most, count);
    }
    return most;
}
