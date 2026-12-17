// From pads and notes to pressure messages: case by case, then thousands of random events.
#include "core/Engine.h"
#include "tests/Check.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

using namespace touchingpads;

namespace {

int64_t ns(double ms) { return static_cast<int64_t>(std::llround(ms * 1e6)); }

using Key = std::tuple<int, int, int>;  // port, status, and the note or CC; 0 for channel pressure
Key keyOf(const MidiMsg &m) { return {m.port, m.status, (m.status & 0xF0) == 0xD0 ? 0 : m.d1}; }
int valueOf(const MidiMsg &m) { return (m.status & 0xF0) == 0xD0 ? m.d1 : m.d2; }

struct Place {
    int port = 1;
    uint8_t channel = 7;
    int transpose = 0;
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
                engine.sendFailed(m, ns(ms + 1000));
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
    /// A pad is pressed and held; its note sounds.
    void play(int pad, int pitch, Place p = {}, int instance = 0)
    {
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
};

bool is(const MidiMsg &m, int port, int status, int d1, int d2)
{
    return m.port == port && m.status == status && m.d1 == d1 && m.d2 == d2;
}

constexpr int kFull = 4095;

void poly()
{
    Rig r;
    const Place p{1, 7, 12};
    r.play(8, 60, p);
    r.play(9, 64, p);
    r.play(10, 67, p);
    CHECK(r.take().empty());  // a press is no pressure
    r.pressure(9, kFull);
    r.run(20);
    std::vector<MidiMsg> sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA7, 76, 127));
    r.pressure(9, 4094);  // the same 7-bit value
    r.run(20);
    CHECK(r.take().empty());
    r.stop(9, 64, p);
    r.run(20);
    sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA7, 76, 0));

    r.play(9, 64, p);  // the next press starts from 0
    CHECK(r.take().empty());
    r.pressure(9, 2048);
    r.run(2);
    sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA7, 76, 64));
}

void channelAndCc()
{
    for (const bool cc : {false, true}) {
        Rig r(1, {cc ? Mode::Cc : Mode::Channel, 3, 0.0, 0, 11});
        r.play(8, 60);
        r.play(9, 64);
        r.pressure(8, 1000);
        r.pressure(9, 3000);
        r.run(20);
        std::vector<MidiMsg> sent = r.take();
        CHECK(sent.size() == 1 && (cc ? is(sent[0], 1, 0xB7, 11, 93) : is(sent[0], 1, 0xD7, 93, 0)));
        r.stop(9, 64);
        sent = r.take();
        CHECK(sent.size() == 1 && valueOf(sent[0]) == 31);  // the other pad's
        r.stop(8, 60);
        sent = r.take();
        CHECK(sent.size() == 1 && valueOf(sent[0]) == 0);
        r.press(3);  // a pad that plays nothing here
        r.pressure(3, kFull);
        r.run(20);
        CHECK(r.take().empty());
    }
}

void onlyAfterItsOutNote()
{
    Rig r;
    r.press(8);
    r.ms += 1;
    r.host(true, 60);
    r.pressure(8, kFull);
    r.run(10);
    CHECK(r.take().empty());  // the destination is unknown
    r.out(true, 60);
    r.run(2);
    CHECK(r.take().size() == 1);

    // The destination is known now, but this note does not come out: the Sound's output is off.
    r.press(9);
    r.ms += 1;
    r.host(true, 64);
    r.pressure(9, kFull);
    r.run(500);
    r.lift(9);
    r.host(false, 64);
    r.run(20);
    CHECK(r.take().empty());

    // Read in the other order.
    r.press(10);
    r.ms += 1;
    r.out(true, 67);
    r.run(2);
    r.pressure(10, kFull);
    r.host(true, 67);
    r.run(2);
    const std::vector<MidiMsg> sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA7, 67, 127));
}

/// Both note-offs of a note say the same thing; the first one counts, and the second ends nothing else.
void endsOnce()
{
    for (const bool outFirst : {false, true}) {
        Rig r;
        r.play(8, 60);
        r.pressure(8, kFull);
        r.run(4);
        r.take();
        outFirst ? r.out(false, 60) : r.host(false, 60);
        r.run(2);
        std::vector<MidiMsg> sent = r.take();
        CHECK(sent.size() == 1 && valueOf(sent[0]) == 0);
        outFirst ? r.out(true, 60) : r.host(true, 60);  // the arp plays it again, and the pad is still held
        outFirst ? r.host(false, 60) : r.out(false, 60);
        outFirst ? r.host(true, 60) : r.out(true, 60);
        r.run(20);
        sent = r.take();
        CHECK(sent.size() == 1 && valueOf(sent[0]) == 127);
    }
    // Over before any of it was read: the retrigger still starts from 0.
    Rig r;
    r.play(8, 60);
    r.pressure(8, kFull);
    r.run(4);
    r.take();
    r.host(false, 60);
    r.host(true, 60);
    r.out(false, 60);
    r.out(true, 60);
    r.run(10);
    const std::vector<MidiMsg> sent = r.take();
    CHECK(sent.size() == 2 && valueOf(sent[0]) == 0 && valueOf(sent[1]) == 127);

    // A note that came and went before the host's was read gets nothing.
    Rig s;
    s.play(8, 60);
    s.press(9);
    s.ms += 1;
    s.out(true, 64);
    s.out(false, 64);
    s.host(true, 64);
    s.pressure(9, kFull);
    s.run(50);
    CHECK(s.take().empty());
}

void onePitchFromTwoPads()
{
    Rig r;
    r.play(8, 60);
    r.play(9, 60);
    r.pressure(8, 1000);
    r.pressure(9, 3000);
    r.run(4);
    CHECK(r.synth[Key(1, 0xA7, 60)] == 93);
    r.take();
    r.stop(9, 60);
    const std::vector<MidiMsg> sent = r.take();
    CHECK(!sent.empty() && std::none_of(sent.begin(), sent.end(), [](const MidiMsg &m) { return valueOf(m) == 0; }));
    CHECK(r.synth[Key(1, 0xA7, 60)] == 31);
    r.stop(8, 60);
    CHECK(r.synth[Key(1, 0xA7, 60)] == 0);
}

void destinationMoves()
{
    for (const Mode mode : {Mode::Poly, Mode::Channel}) {
        Rig r(1, {mode, 3, 0.0, 0, 74});
        r.play(8, 60);
        r.pressure(8, kFull);
        r.run(4);
        r.take();
        r.press(9);
        r.pressure(9, 2048);
        r.ms += 1;
        r.host(true, 64);
        r.out(true, 64, {1, 9, 0});
        r.run(20);
        // Note 60 has never sounded on channel 10, so only note 64 gets pressure there.
        const std::vector<MidiMsg> sent = r.take();
        CHECK(sent.size() == 2);
        if (sent.size() == 2 && mode == Mode::Poly)
            CHECK(is(sent[0], 1, 0xA7, 60, 0) && is(sent[1], 1, 0xA9, 64, 64));
        else if (sent.size() == 2)
            CHECK(is(sent[0], 1, 0xD7, 0, 0) && is(sent[1], 1, 0xD9, 64, 0));
    }
}

void modeChanges()
{
    Rig r;
    for (int i = 0; i < 3; ++i) {
        r.play(8 + i, 60 + i);
        r.pressure(8 + i, 2000 + 500 * i);
    }
    r.run(50);
    r.take();
    r.engine.set(0, {Mode::Channel, 3, 0.0, 0, 74});
    r.run(20);
    const std::vector<MidiMsg> sent = r.take();
    CHECK(sent.size() == 4);
    for (size_t i = 0; i < sent.size(); ++i)
        CHECK(i < 3 ? (sent[i].status == 0xA7 && sent[i].d2 == 0) : is(sent[i], 1, 0xD7, 93, 0));
    // And back: the zero still comes first.
    r.engine.set(0, {Mode::Poly, 3, 0.0, 0, 74});
    r.run(20);
    const std::vector<MidiMsg> back = r.take();
    CHECK(back.size() == 4 && is(back[0], 1, 0xD7, 0, 0));
}

void smoothing()
{
    Rig r(1, {Mode::Poly, 3, 0.0, 25, 74});
    r.play(8, 60);
    r.pressure(8, kFull);
    int before = 0;
    const double start = r.ms;
    while (before < 127 && r.ms < start + 100) {
        r.run(2);
        const std::vector<MidiMsg> sent = r.take();
        CHECK(sent.size() == 1 && valueOf(sent[0]) > before);
        before = sent.empty() ? 127 : valueOf(sent[0]);
    }
    CHECK(r.ms - start <= 26);

    // Pad updates every 10 ms: from where it is, not from the last goal.
    r.pressure(8, 0);
    r.run(10);
    const int there = r.synth[Key(1, 0xA7, 60)];
    CHECK(there > 60 && there < 90);
    r.take();
    r.pressure(8, kFull);
    r.run(2);
    const std::vector<MidiMsg> sent = r.take();
    CHECK(sent.size() == 1 && valueOf(sent[0]) > there && valueOf(sent[0]) < there + 10);

    r.stop(8, 60);  // an ended note does not glide
    CHECK(r.take().size() == 1 && r.synth[Key(1, 0xA7, 60)] == 0);

    // Small steps that come faster than the glide ends still arrive.
    r.play(8, 60);
    for (int i = 0; i < 200; ++i) {
        r.pressure(8, 100 + i % 2 * 40);
        r.run(2);
    }
    CHECK(r.synth[Key(1, 0xA7, 60)] > 1);
}

/// The knobs as Settings: the same steps as on the screen.
void knobs()
{
    std::array<double, kNumParams> values{};
    const auto settings = [&] { return settingsFrom([&](Param id) { return values[id]; }); };
    for (uint32_t i = 0; i < kNumParams; ++i)
        values[i] = normalizedOf(specOf(i).def, specOf(i).steps);
    Settings s = settings();
    CHECK(s.mode == Mode::Poly && s.curve == 3 && s.start == 0.05 && s.smoothingMs == 25 && s.cc == 74);
    for (int step = 0; step <= 100; ++step) {  // a project's value reaches the Hub as a float
        values[kSmoothing] = static_cast<float>(normalizedOf(step, 100));
        CHECK(settings().smoothingMs == step);
    }
    values[kPressureMode] = values[kPressureCurve] = values[kPressureStart] = 1.0;
    s = settings();
    CHECK(s.mode == Mode::Cc && s.curve == 6 && s.start == 0.5);
    values[kPressureMode] = 0.0 / 0.0;
    CHECK(settings().mode == Mode::Poly);
}

int mostInOneSecond(const std::vector<std::pair<double, MidiMsg>> &all, int port)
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

void limited()
{
    Rig r;
    for (int pad = 0; pad < 16; ++pad)
        r.play(pad, 40 + pad);
    r.run(1000);
    r.take();
    for (int i = 0; i < 500; ++i) {
        for (int pad = 0; pad < 16; ++pad)
            r.pressure(pad, 1000 + (i * 97 + pad * 331) % 3000);
        r.run(2);
    }
    const size_t count = r.sent.size();
    CHECK(count > 350 && count <= 400);
    std::map<int, int> perNote;
    for (const MidiMsg &m : r.take())
        ++perNote[m.d1];
    for (int pad = 0; pad < 16; ++pad)  // the oldest first: everybody's turn comes
        CHECK(perNote[40 + pad] >= 20 && perNote[40 + pad] <= 30);
    r.run(100);
    for (int pad = 0; pad < 16; ++pad)
        CHECK(std::abs(r.synth[Key(1, 0xA7, 40 + pad)] - (1000 + (499 * 97 + pad * 331) % 3000) * 127 / 4095.0) <= 0.5);
    // All let go while messages wait.
    for (int pad = 0; pad < 16; ++pad)
        r.pressure(pad, 500);
    r.run(2);
    for (int pad = 0; pad < 16; ++pad) {
        r.lift(pad);
        r.host(false, 40 + pad);
    }
    r.run(100);
    for (const auto &[key, value] : r.synth)
        CHECK(value == 0);
    CHECK(mostInOneSecond(r.all, 1) <= 400);
}

void removed()
{
    Rig r(2);
    for (int i = 0; i < 3; ++i) {
        r.play(8 + i, 60 + i);
        r.pressure(8 + i, kFull);
    }
    r.run(20);
    r.take();
    r.remove(0);
    const std::vector<MidiMsg> sent = r.take();
    CHECK(sent.size() == 3);
    for (const MidiMsg &m : sent)
        CHECK(m.status == 0xA7 && m.d2 == 0);
    r.run(50);
    CHECK(r.take().empty());

    // More than may go out at once: the rest follows, though the instance is gone.
    Rig many;
    for (int pad = 0; pad < 16; ++pad) {
        many.play(pad, 40 + pad);
        many.pressure(pad, kFull);
    }
    many.run(100);
    many.take();
    many.remove(0);
    CHECK(many.engine.pending());
    many.run(60);
    CHECK(!many.engine.pending() && many.take().size() == 16);
    for (const auto &[key, value] : many.synth)
        CHECK(value == 0);
}

void failedSends()
{
    Rig r;
    r.play(10, 64);
    r.take();
    r.broken.insert(1);
    r.attempts = 0;
    for (int i = 0; i < 100; ++i) {
        r.pressure(10, 1000 + 10 * i);
        r.run(2);
    }
    CHECK(r.attempts == 1);
    r.broken.clear();
    r.run(200);
    CHECK(r.take().empty());
    r.engine.retryNow();
    r.run(2);
    std::vector<MidiMsg> sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA7, 64, 62));  // the newest value

    // The 0 of a note that ended is retried too, after a second, even if its instance is gone.
    r.broken.insert(1);
    r.stop(10, 64);
    r.remove(0);
    r.broken.clear();
    r.run(900);
    CHECK(r.take().empty());
    r.run(200);
    sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA7, 64, 0));
}

void hardestPad()
{
    Rig r;
    r.play(8, 60);
    r.pressure(8, 2048);
    r.run(20);
    r.take();
    r.host(true, 30);  // no pad explains it
    r.out(true, 30);
    r.run(4);
    std::vector<MidiMsg> sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA7, 30, 64));
    r.engine.setPlaying(0, true);
    r.run(4);
    sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA7, 30, 0));
    r.host(true, 31, 0, true);
    r.out(true, 31);
    r.pressure(8, kFull);
    r.run(20);
    sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA7, 60, 127));  // only the pad's own note
}

void hostPressure()
{
    Rig r;
    r.engine.onHostPressure(0, 60, 100);  // nothing sounds
    r.play(8, 60);
    CHECK(r.take().empty());
    r.engine.onHostPressure(0, 60, 50);
    r.run(2);
    CHECK(r.synth[Key(1, 0xA7, 60)] == 50);
    r.pressure(8, 2048);  // the higher one wins
    r.run(2);
    CHECK(r.synth[Key(1, 0xA7, 60)] == 64);
    r.pressure(8, 100);
    r.run(2);
    CHECK(r.synth[Key(1, 0xA7, 60)] == 50);
    r.stop(8, 60);
    CHECK(r.synth[Key(1, 0xA7, 60)] == 0);
    r.take();
    r.play(8, 60);
    CHECK(r.take().empty());
}

/// Pressure that still comes from a pad which counts as released, as after lost reports.
void releasedPad()
{
    Rig r;
    r.play(8, 60);
    r.pressure(8, kFull);
    r.run(4);
    r.engine.releaseAll(ns(r.ms));
    r.run(2);
    CHECK(r.synth[Key(1, 0xA7, 60)] == 0);
    r.take();
    r.pressure(8, kFull);
    r.run(20);
    CHECK(r.take().empty());
}

/// Out and host note-offs of two notes of one pitch, read in turns: each pair ends one note.
void twoEnds()
{
    for (const bool outFirst : {false, true}) {
        Rig r;
        r.play(8, 60);
        r.play(9, 60);
        r.pressure(9, kFull);
        r.run(4);
        outFirst ? r.out(false, 60) : r.host(false, 60);
        r.run(2);
        CHECK(r.synth[Key(1, 0xA7, 60)] == 127);
        outFirst ? r.host(false, 60) : r.out(false, 60);
        r.run(2);
        CHECK(r.synth[Key(1, 0xA7, 60)] == 127);
        outFirst ? r.out(false, 60) : r.host(false, 60);
        r.run(2);
        CHECK(r.synth[Key(1, 0xA7, 60)] == 0);
    }
}

/// Two Sounds on one port share its limit, and nothing else.
void twoInstances()
{
    Rig r(2);
    const Place a{1, 7, 0}, b{1, 9, 12};
    r.play(8, 60, a, 0);
    r.pressure(8, kFull);
    r.run(4);
    r.stop(8, 60, a, 0);
    r.take();
    r.play(9, 60, b, 1);
    r.pressure(9, kFull);
    r.run(4);
    std::vector<MidiMsg> sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA9, 72, 127));
    r.remove(0);
    r.run(20);
    CHECK(r.take().empty());
    r.remove(1);
    CHECK(r.synth[Key(1, 0xA9, 72)] == 0);

    // Both busy at once: patterns with their own pressure.
    Rig s(2);
    for (int i = 0; i < 12; ++i) {
        const int instance = i % 2;
        s.play(i, 40 + i, instance ? b : a, instance);
    }
    s.run(1000);
    s.all.clear();
    for (int i = 0; i < 1000; ++i) {
        for (int n = 0; n < 12; ++n)
            s.engine.onHostPressure(n % 2, 40 + n, 1 + (i * 7 + n * 5) % 127);
        s.run(2);
    }
    const int most = mostInOneSecond(s.all, 1);
    CHECK(most > 350 && most <= 400);
    std::map<int, int> perChannel;
    for (const auto &[ms, m] : s.all)
        ++perChannel[m.status];
    CHECK(std::abs(perChannel[0xA7] - perChannel[0xA9]) < 50);
}

/// Two Sounds on the same port and channel: the synth has one value for a note, the higher one.
void sharedPlace()
{
    Rig r(2);
    const Place p{1, 7, 0};
    r.play(8, 60, p, 0);
    r.lift(8);
    r.play(9, 60, p, 1);
    r.engine.onHostPressure(0, 60, 40);
    r.engine.onHostPressure(1, 60, 90);
    r.run(4);
    CHECK(r.synth[Key(1, 0xA7, 60)] == 90);
    r.stop(9, 60, p, 1);
    CHECK(r.synth[Key(1, 0xA7, 60)] == 40);
    r.stop(8, 60, p, 0);
    CHECK(r.synth[Key(1, 0xA7, 60)] == 0);
}

// ------------------------------------------------------------------------------------ random

/// Everything at once, with both streams of notes delayed against each other. Judged by the messages alone.
void soak(unsigned seed)
{
    std::mt19937 random(seed);
    const auto upTo = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    constexpr int kInstances = 4;
    struct Sound {
        Place place;
        bool output = true, there = true, playing = false;
    };
    struct Note {
        int instance, pitch, pad;  // pad -1: a pattern's
        Place place;
        bool out;
    };
    Rig r(kInstances);
    std::vector<Sound> sounds(kInstances);
    std::vector<Note> notes;
    std::array<bool, 16> held{};
    std::multimap<double, std::function<void()>> coming;  // events on their way to the Engine
    double hostUntil = 0, outUntil = 0;                   // when the last one of each stream arrives: no overtaking
    std::map<Key, int> sounding;                          // started minus ended, as the Engine was told
    int raised = 0, misplaced = 0;
    size_t checked = 0;
    for (int i = 0; i < kInstances; ++i)
        sounds[static_cast<size_t>(i)].place = {1 + i % 2, static_cast<uint8_t>(i), 12 * (i % 3)};

    const auto hostNote = [&](const Note &n, bool on, int velocity) {
        const HostNote note{ns(r.ms), n.instance, on, static_cast<uint8_t>(n.pitch), static_cast<uint8_t>(velocity),
                            sounds[static_cast<size_t>(n.instance)].playing};
        hostUntil = std::max(hostUntil, r.ms + upTo(8));
        coming.emplace(hostUntil, [&, note] { r.engine.onHostNote(note); });
    };
    const auto outNote = [&](const Note &n, bool on, int velocity) {
        if (!n.out)
            return;
        const OutNote note{ns(r.ms), n.place.port, n.place.channel, on, static_cast<uint8_t>(n.pitch + n.place.transpose),
                           static_cast<uint8_t>(velocity)};
        outUntil = std::max(outUntil, r.ms + upTo(8));
        coming.emplace(outUntil, [&, note] {
            r.engine.onOutNote(note);
            sounding[{note.port, 0xA0 | note.channel, note.pitch}] += note.on ? 1 : -1;
            sounding[{note.port, 0xD0 | note.channel, 0}] += note.on ? 1 : -1;
        });
    };
    const auto start = [&](int pad) {
        const int i = upTo(kInstances);
        const Sound &s = sounds[static_cast<size_t>(i)];
        if (!s.there)
            return;
        const int velocity = pad >= 0 ? Rig::kVelocity : 1 + upTo(127);
        notes.push_back({i, 40 + (pad >= 0 ? pad + upTo(2) : upTo(20)), pad, s.place, s.output});
        hostNote(notes.back(), true, velocity);
        outNote(notes.back(), true, velocity);
    };
    const auto stop = [&](size_t index) {
        hostNote(notes[index], false, 0);
        outNote(notes[index], false, 0);
        notes.erase(notes.begin() + static_cast<std::ptrdiff_t>(index));
    };
    const auto lift = [&](int pad) {
        held[static_cast<size_t>(pad)] = false;
        r.lift(pad);
        for (size_t n = notes.size(); n-- > 0;)
            if (notes[n].pad == pad)
                stop(n);
    };
    const auto step = [&] {
        r.ms += 2;
        while (!coming.empty() && coming.begin()->first <= r.ms) {
            coming.begin()->second();
            coming.erase(coming.begin());
        }
        r.tick();
        for (; checked < r.all.size(); ++checked) {
            const MidiMsg &m = r.all[checked].second;
            if (valueOf(m) == 0)
                continue;
            ++raised;
            const int kind = m.status & 0xF0, channel = m.status & 15;
            misplaced += sounding[kind == 0xA0 ? keyOf(m) : Key(m.port, 0xD0 | channel, 0)] <= 0;
        }
    };

    for (int i = 0; i < 20'000; ++i) {
        const int pad = upTo(16);
        const auto p = static_cast<size_t>(pad);
        const int any = upTo(kInstances);
        Sound &s = sounds[static_cast<size_t>(any)];
        switch (const int what = upTo(400); what) {
        case 0: s.place = {1 + upTo(2), static_cast<uint8_t>(upTo(16)), 12 * upTo(3)}; break;
        case 1: s.output = !s.output; break;
        case 2:
        case 3:
            if (s.there)
                r.engine.set(any, {static_cast<Mode>(upTo(3)), upTo(7), upTo(51) / 100.0, upTo(2) * upTo(101), 74});
            break;
        case 4:
            for (size_t n = notes.size(); n-- > 0;)
                if (notes[n].instance == any) {  // Maschine ends its notes, but the plug-in does not hear that
                    outNote(notes[n], false, 0);
                    notes.erase(notes.begin() + static_cast<std::ptrdiff_t>(n));
                }
            if (s.there)
                r.remove(any);
            else
                r.engine.add(any);
            s.there = !s.there;
            break;
        case 5: r.broken.count(1) ? r.broken.erase(1) : r.broken.insert(1).second; break;
        case 6: r.engine.retryNow(); break;
        case 7:
            s.playing = !s.playing;
            if (s.there)
                r.engine.setPlaying(any, s.playing);
            break;
        case 8: r.engine.releaseAll(ns(r.ms)); break;
        default:
            if (what < 60 && !held[p]) {
                held[p] = true;
                r.press(pad);
                start(pad);
            } else if (what < 60)
                lift(pad);
            else if (what < 80)
                start(-1);
            else if (what < 110 && !notes.empty())
                stop(static_cast<size_t>(upTo(static_cast<int>(notes.size()))));
            else if (what < 120 && s.there)
                r.engine.onHostPressure(any, 40 + upTo(20), upTo(128));
            else if (held[p])
                r.pressure(pad, upTo(4096));
        }
        step();
    }
    for (int pad = 0; pad < 16; ++pad)
        if (held[static_cast<size_t>(pad)])
            lift(pad);
    while (!notes.empty())
        stop(0);
    r.broken.clear();
    r.engine.retryNow();
    for (int i = 0; i < 1500; ++i)
        step();
    CHECK(coming.empty());
    CHECK(raised > 500);
    CHECK(misplaced == 0);
    CHECK(!r.engine.pending());
    int hanging = 0;
    for (const auto &[key, value] : r.synth)
        hanging += value != 0;
    CHECK(hanging == 0);
    CHECK(mostInOneSecond(r.all, 1) <= 400 && mostInOneSecond(r.all, 2) <= 400);
    if (raised <= 500 || misplaced || hanging)
        printf("seed %u: %d raised, %d misplaced, %d hanging\n", seed, raised, misplaced, hanging);
}

void cost()
{
    Rig r(1, {Mode::Poly, 2, 0.05, 25, 74});
    for (int pad = 0; pad < 16; ++pad) {  // two notes for each pad
        r.press(pad);
        r.ms += 1;
        r.host(true, 30 + pad);
        r.host(true, 60 + pad);
        r.out(true, 30 + pad);
        r.out(true, 60 + pad);
        r.run(10);
    }
    constexpr int kTicks = 20'000;
    double worst = 0, sum = 0;
    for (int i = 0; i < kTicks; ++i) {
        const auto start = std::chrono::steady_clock::now();
        if (i % 12 == 0)
            for (int pad = 0; pad < 16; ++pad)
                r.pressure(pad, 1000 + (i * 97 + pad * 331) % 3000);
        std::vector<MidiMsg> out;
        r.ms += 2;
        r.engine.tick(ns(r.ms), out);
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
        worst = std::max(worst, us);
        sum += us;
    }
    printf("one tick with 16 pads and 32 notes: %.1f us on average, %.0f us at worst\n", sum / kTicks, worst);
}

} // namespace

int main()
{
    knobs();
    poly();
    channelAndCc();
    onlyAfterItsOutNote();
    endsOnce();
    onePitchFromTwoPads();
    destinationMoves();
    modeChanges();
    smoothing();
    limited();
    removed();
    failedSends();
    hardestPad();
    hostPressure();
    releasedPad();
    twoEnds();
    twoInstances();
    sharedPlace();
    for (unsigned seed = 1; seed <= 20; ++seed)
        soak(seed);
    cost();
    printf("engine_test: %d failed\n", checkFailures);
    return checkExit();
}
