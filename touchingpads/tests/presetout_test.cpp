// What a preset sends and when, against a clock of the test's own. One tick is 2 ms, as in the Hub.
#include "core/PresetOut.h"
#include "tests/Check.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace touchingpads;

namespace {

constexpr Destination kPeak{0, 9}, kArtemis{0, 7};

PresetPtr presetOf(const std::string &lines)
{
    std::string error;
    std::optional<Preset> preset = parsePreset("name = X\n" + lines, error);
    CHECK(preset.has_value());
    if (!preset)
        printf("  %s\n", error.c_str());
    return std::make_shared<const Preset>(preset.value_or(Preset{}));
}

struct Sent {
    double ms;
    int status, d1, d2;
    bool operator==(const Sent &) const = default;
};

struct Rig {
    PresetOut out;
    PortLimit limit;
    PresetOut::Positions positions{};
    Destination place;
    bool there = true, works = true;
    int failFrom = -1;  // this many more messages get through, then none; -1: all
    int attempts = 0;
    double ms = 1000;
    std::vector<Sent> sent;

    Rig() { positions.fill({0.f, 1}); }
    int64_t ns() const { return static_cast<int64_t>(std::llround(ms * 1e6)); }
    void preset(const PresetPtr &p, bool turned = true) { out.setPreset(p, turned, ns()); }
    void turn(int id, double value) { positions[static_cast<size_t>(id)] = {static_cast<float>(value), 0}; }
    void turnTo(int id, int step) { turn(id, normalizedOf(step, specOf(static_cast<uint32_t>(id)).steps)); }
    void load(int id, double value) { positions[static_cast<size_t>(id)] = {static_cast<float>(value), 1}; }
    PresetOut::Send sender()
    {
        return [this](const MidiMsg &m) {
            ++attempts;
            if (!works || failFrom == 0)
                return false;
            failFrom -= failFrom > 0;
            sent.push_back({ms, m.status, m.d1, m.d2});
            return true;
        };
    }
    void tick()
    {
        const PresetOut::Send send = sender();
        out.setPlace(place, there && place.known(), ns());
        out.read(positions, ns());
        out.sendSetup(ns(), limit, send);
        out.sendProgram(ns(), limit, send);
        PresetOut::sendKnobs({&out}, ns(), limit, send);
        ms += 2;
    }
    void run(double forMs)
    {
        for (const double end = ms + forMs; ms < end;)
            tick();
    }
    /// What went out, without the times.
    bool took(std::initializer_list<Sent> expected)
    {
        std::vector<Sent> got;
        got.swap(sent);
        const bool same = std::equal(got.begin(), got.end(), expected.begin(), expected.end(), [](const Sent &a, const Sent &b) {
            return a.status == b.status && a.d1 == b.d1 && a.d2 == b.d2;
        });
        if (!same)
            for (const Sent &s : got)
                printf("  %.0f ms: %02X %d %d\n", s.ms, s.status, s.d1, s.d2);
        return same;
    }
};

const char *const kTwo = "setup = cc 31 6\nsetup = cc 40 1\nknob = A | cc 70 | 0-127\nknob = B | cc 29 61 | 0-255\n";

void setupOnce()
{
    Rig r;
    const PresetPtr two = presetOf(kTwo), other = presetOf("setup = cc 50 1\n");
    r.preset(two, false);
    r.run(1000);
    CHECK(r.took({}));  // no place yet
    r.place = kPeak;
    const double start = r.ms;
    r.run(1000);
    CHECK(r.sent.size() == 2 && r.sent[0].ms == start + 100 && r.sent[1].ms == start + 100);
    CHECK(r.took({{0, 0xB9, 31, 6}, {0, 0xB9, 40, 1}}));
    // Another place gets them again, and so does the first one after that; a place that only flickers does not.
    r.place = kArtemis;
    r.run(1000);
    CHECK(r.took({{0, 0xB7, 31, 6}, {0, 0xB7, 40, 1}}));
    r.place = {};
    r.run(10);
    r.place = kArtemis;
    r.run(1000);
    CHECK(r.took({}));
    r.place = kPeak;
    r.run(90);
    r.place = kArtemis;
    r.run(1000);
    CHECK(r.took({}));
    // The same preset once more, as another object: a project that is loaded again.
    r.preset(presetOf(kTwo), false);
    r.run(1000);
    CHECK(r.took({}));

    // Turned: 400 ms after the last change.
    r.preset(other);
    r.run(300);
    r.preset(two);
    r.run(300);
    r.preset(other);
    const double last = r.ms;
    r.run(398);
    CHECK(r.sent.empty());
    r.run(600);
    CHECK(r.sent.size() == 1 && r.sent[0].ms == last + 400);
    CHECK(r.took({{0, 0xB7, 50, 1}}));
    // There and back before anything was sent.
    r.preset(two);
    r.run(200);
    r.preset(other);
    r.run(1000);
    CHECK(r.took({}));
}

void setupNeedsThePort()
{
    Rig r;
    r.there = false;
    r.place = kPeak;
    r.preset(presetOf(kTwo), false);
    r.run(2000);
    CHECK(r.attempts == 0);
    r.there = true;
    const double start = r.ms;
    r.run(1000);
    CHECK(r.sent.size() == 2 && r.sent[0].ms == start + 100);

    // It fails in the middle: goes on from there.
    Rig f;
    f.place = kPeak;
    f.preset(presetOf(kTwo), false);
    f.works = false;
    f.run(900);
    CHECK(f.attempts == 1);
    f.works = true;
    f.turn(kFirstCc, 1.0);
    f.run(100);
    CHECK(f.took({}));  // the knob waits too
    f.out.retryNow();
    f.run(100);
    CHECK(f.took({{0, 0xB9, 31, 6}, {0, 0xB9, 40, 1}, {0, 0xB9, 70, 127}}));
}

void knobs()
{
    Rig r;
    r.preset(presetOf(kTwo), false);
    r.turn(kFirstCc, 0.5);
    r.run(100);
    r.place = kPeak;
    r.run(50);
    r.turn(kFirstCc + 1, 1.0);  // before the setup
    r.turn(kFirstCc + 2, 1.0);  // the preset has no such knob
    r.run(48);
    CHECK(r.took({}));
    r.run(1000);
    CHECK(r.took({{0, 0xB9, 31, 6}, {0, 0xB9, 40, 1}, {0, 0xB9, 29, 127}, {0, 0xB9, 61, 64}}));

    // At most every 5 ms, and the last value always.
    for (int i = 1; i <= 50; ++i) {
        r.turn(kFirstCc, i / 127.0);
        r.tick();
    }
    r.turn(kFirstCc, 51 / 127.0);
    const size_t during = r.sent.size();
    CHECK(during >= 15 && during <= 21);
    r.run(100);
    for (size_t i = 1; i < r.sent.size(); ++i)
        CHECK(r.sent[i].ms - r.sent[i - 1].ms >= 5);
    CHECK(!r.sent.empty() && r.sent.back().d2 == 51 && r.sent.size() <= during + 1);
    r.sent.clear();

    // A pair reaches each of its values.
    std::vector<int> seen;
    for (int i = 255; i >= 0; --i) {
        r.turn(kFirstCc + 1, i / 255.0);
        r.run(8);  // slow enough for the port's limit
        CHECK(r.sent.size() == (i == 255 ? 0u : 2u));
        if (r.sent.size() == 2)
            CHECK(r.sent[0].d1 == 29 && r.sent[1].d1 == 61 && r.sent[0].d2 * 2 + r.sent[1].d2 / 64 == i);
        r.sent.clear();
    }

    // Loaded values are nobody's turn, and replace one that waits.
    r.load(kFirstCc, 0.1);
    r.run(50);
    r.works = false;
    r.turn(kFirstCc, 0.9);
    r.run(50);
    r.load(kFirstCc, 0.9f);
    r.run(10);
    r.works = true;
    r.run(2000);
    CHECK(r.took({}));
    // What an old place missed is not meant for the new one.
    r.works = false;
    r.turn(kFirstCc, 0.2);
    r.run(50);
    r.works = true;
    r.place = kArtemis;
    const double moved = r.ms;
    r.run(2000);
    CHECK(!r.sent.empty() && r.sent[0].ms == moved + 100);  // the old port's trouble does not hold up the new one
    CHECK(r.took({{0, 0xB7, 31, 6}, {0, 0xB7, 40, 1}}));
}

void presetChangeSendsNoKnob()
{
    Rig r;
    r.place = kPeak;
    r.preset(presetOf(kTwo), false);
    r.run(200);
    r.turn(kFirstCc, 0.5);
    r.turn(kFirstCc + 1, 0.5);
    r.run(200);
    r.sent.clear();
    // The same positions mean other values now. The first turn then counts.
    r.preset(presetOf("knob = C | cc 80 | 10-20\nprogram send = yes\n"));
    r.load(kProgramSend, 1.0);
    r.run(2000);
    CHECK(r.took({}));
    r.turn(kFirstCc, 0.6);
    r.run(100);
    CHECK(r.took({{0, 0xB9, 80, 16}}));
    // Turned before the preset has settled: it waits.
    r.preset(presetOf("setup = cc 50 1\nknob = D | cc 81 | 0-127\n"));
    r.run(100);
    r.turn(kFirstCc, 1.0);
    r.run(296);
    CHECK(r.took({}));
    r.run(100);
    CHECK(r.took({{0, 0xB9, 50, 1}, {0, 0xB9, 81, 127}}));
}

void programs()
{
    Rig r;
    r.place = kPeak;
    r.preset(presetOf("bank = direct 8\nsetup = cc 31 6\nknob = A | cc 70 | 0-127\n"), false);
    r.run(1000);
    r.sent.clear();
    for (int i = 1; i <= 3; ++i)
        r.turnTo(kProgram, i), r.run(200);
    r.turnTo(kBank, 2);
    r.run(1000);
    CHECK(r.took({}));  // Program send is No

    r.turnTo(kProgramSend, 1);  // by hand: the current one, once
    double last = r.ms;
    r.run(2000);
    CHECK(r.sent.size() == 2 && r.sent[0].ms == last + 400);
    CHECK(r.took({{0, 0xB9, 0, 2}, {0, 0xC9, 3, 0}}));

    for (int i = 10; i <= 12; ++i) {
        r.turnTo(kProgram, i);
        last = r.ms;
        r.run(300);
    }
    r.run(1000);
    CHECK(r.sent.size() == 2 && r.sent[0].ms == last + 400);
    CHECK(r.took({{0, 0xB9, 0, 2}, {0, 0xC9, 12, 0}}));
    r.turnTo(kBank, 15);  // past the last bank
    r.run(1000);
    CHECK(r.took({{0, 0xB9, 0, 7}, {0, 0xC9, 12, 0}}));
    r.turnTo(kBank, 9);  // still the last bank
    r.run(1000);
    CHECK(r.took({}));

    // No in time, another preset in time, another place in time: nothing.
    r.turnTo(kProgram, 20);
    r.run(200);
    r.turnTo(kProgramSend, 0);
    r.run(1000);
    CHECK(r.took({}));
    r.turnTo(kProgramSend, 1);
    r.run(1000);
    r.sent.clear();
    r.turnTo(kProgram, 21);
    r.run(200);
    r.place = kArtemis;
    r.run(1000);
    CHECK(r.took({{0, 0xB7, 31, 6}}));
    r.turnTo(kProgram, 22);
    r.run(200);
    r.preset(presetOf("program send = yes\nbank = direct 4\n"));
    r.load(kProgramSend, 1.0);
    r.run(2000);
    CHECK(r.took({}));
    r.turnTo(kBank, 2);
    r.turn(kFirstCc, 0.3);
    r.run(1000);
    CHECK(r.took({{0, 0xB7, 0, 2}, {0, 0xC7, 22, 0}}));

    // Without a bank method there is no bank message, and the Bank knob does nothing.
    r.preset(presetOf("program send = yes\n"));
    r.run(1000);
    r.turnTo(kBank, 0);
    r.run(1000);
    CHECK(r.took({}));
    r.turnTo(kProgram, 23);
    r.run(1000);
    CHECK(r.took({{0, 0xC7, 23, 0}}));

    // The program change fails after its bank message: both again.
    Rig f;
    f.place = kPeak;
    f.preset(presetOf("bank = direct 4\n"), false);
    f.load(kProgramSend, 1.0);
    f.run(500);
    f.works = false;
    f.turnTo(kProgram, 5);
    f.run(600);
    CHECK(f.attempts == 1);
    f.works = true;
    f.run(2000);
    CHECK(f.took({{0, 0xB9, 0, 0}, {0, 0xC9, 5, 0}}));
}

/// The bank messages as the synths took them on 2026-12-17: Artemis CC 0 = bank, Peak CC 0 = 0 and CC 32 = bank + 1.
void bankMessages()
{
    Rig artemis;
    artemis.place = kArtemis;
    artemis.preset(presetOf("program send = yes\nbank = direct 8\n"), false);
    artemis.load(kProgramSend, 1.0);
    artemis.run(1000);
    artemis.turnTo(kBank, 5);
    artemis.turnTo(kProgram, 9);
    artemis.run(1000);
    CHECK(artemis.took({{0, 0xB7, 0, 5}, {0, 0xC7, 9, 0}}));
    artemis.turnTo(kBank, 15);  // H is the last one
    artemis.run(1000);
    CHECK(artemis.took({{0, 0xB7, 0, 7}, {0, 0xC7, 9, 0}}));

    Rig peak;
    peak.place = kPeak;
    peak.preset(presetOf("program send = yes\nbank = cc32 4\n"), false);
    peak.load(kProgramSend, 1.0);
    peak.run(1000);
    peak.turnTo(kBank, 1);
    peak.turnTo(kProgram, 7);
    peak.run(1000);
    CHECK(peak.took({{0, 0xB9, 0, 0}, {0, 0xB9, 32, 2}, {0, 0xC9, 7, 0}}));  // B8
    peak.turnTo(kBank, 0);
    peak.run(1000);
    CHECK(peak.took({{0, 0xB9, 0, 0}, {0, 0xB9, 32, 1}, {0, 0xC9, 7, 0}}));  // A8
    peak.turnTo(kBank, 15);  // D is the last one
    peak.run(1000);
    CHECK(peak.took({{0, 0xB9, 0, 0}, {0, 0xB9, 32, 4}, {0, 0xC9, 7, 0}}));

    // The program change fails after both bank messages: all three again.
    Rig f;
    f.place = kPeak;
    f.preset(presetOf("program send = yes\nbank = cc32 4\n"), false);
    f.load(kProgramSend, 1.0);
    f.run(1000);
    f.failFrom = 2;
    f.turnTo(kProgram, 3);
    f.run(600);
    CHECK(f.attempts == 3);
    f.failFrom = -1;
    f.run(2000);
    CHECK(f.took({{0, 0xB9, 0, 0}, {0, 0xB9, 32, 1}, {0, 0xB9, 0, 0}, {0, 0xB9, 32, 1}, {0, 0xC9, 3, 0}}));
}

/// 'programs = 64': the Artemis ignores program changes of 64 and above, so steps past the last program send the last one,
/// and turning among them sends nothing more.
void programCount()
{
    for (int step = 63; step <= 127; ++step) {
        Rig r;
        r.place = kArtemis;
        r.preset(presetOf("program send = yes\nprograms = 64\n"), false);
        r.load(kProgramSend, 1.0);
        r.run(1000);
        r.turnTo(kProgram, step);
        r.run(1000);
        CHECK(r.took({{0, 0xC7, 63, 0}}));
    }

    Rig r;
    r.place = kArtemis;
    r.preset(presetOf("program send = yes\nprograms = 64\n"), false);
    r.load(kProgramSend, 1.0);
    r.run(1000);
    r.turnTo(kProgram, 70);
    r.run(1000);
    CHECK(r.took({{0, 0xC7, 63, 0}}));
    for (const int step : {90, 80, 70, 127, 64, 63}) {  // all of them are the last program
        r.turnTo(kProgram, step);
        r.run(1000);
    }
    CHECK(r.took({}));
    r.turnTo(kProgram, 62);
    r.run(1000);
    CHECK(r.took({{0, 0xC7, 62, 0}}));

    // Without the line all 128 go out as they are.
    Rig all;
    all.place = kArtemis;
    all.preset(presetOf("program send = yes\n"), false);
    all.load(kProgramSend, 1.0);
    all.run(1000);
    all.turnTo(kProgram, 100);
    all.run(1000);
    CHECK(all.took({{0, 0xC7, 100, 0}}));
}

/// The port's limit counts every message of a program change: 1 without banks, 2 with direct, 3 with cc32.
void programLimit()
{
    for (const auto &[bank, messages] : {std::pair{"none", 1}, std::pair{"direct 8", 2}, std::pair{"cc32 4", 3}}) {
        for (const int room : {messages - 1, messages}) {
            Rig r;
            r.place = kPeak;
            r.preset(presetOf("program send = yes\nbank = " + std::string(bank) + "\n"), false);
            r.load(kProgramSend, 1.0);
            r.run(1000);
            r.turnTo(kProgram, 5);
            r.run(200);
            r.ms += 300;  // the program change is due
            r.sent.clear();
            PortLimit limit;
            CHECK(limit.take(0, PortLimit::kBurst - room, r.ns()));
            r.out.read(r.positions, r.ns());
            const bool sent = r.out.sendProgram(r.ns(), limit, r.sender());
            CHECK(sent == (room == messages));
            CHECK(r.sent.size() == static_cast<size_t>(sent ? messages : 0));
            if (sent)
                CHECK(!limit.take(0, 1, r.ns()));  // all the room was taken
        }
    }
}

/// A host hands each knob that a preset moved back to the plug-in, perhaps late: that is nobody's hand.
void lateEchoes()
{
    Rig r;
    r.place = kPeak;
    r.preset(presetOf("program send = no\n"), false);
    r.run(1000);
    r.preset(presetOf("program send = yes\n"));
    r.load(kProgramSend, 1.0);
    r.run(4);
    r.turnTo(kProgramSend, 0);  // the echo of an earlier preset
    r.run(4);
    r.turnTo(kProgramSend, 1);  // the echo of this one
    r.run(2000);
    CHECK(r.took({}));
}

/// A project says Yes and has a program, and the host repeats all values.
void loading()
{
    Rig r;
    r.place = kPeak;
    r.preset(presetOf(std::string(kTwo) + "bank = direct 8\n"), false);
    r.run(20);
    for (const int id : {static_cast<int>(kBank), static_cast<int>(kProgram), static_cast<int>(kProgramSend), static_cast<int>(kFirstCc)})
        r.load(id, 1.0);
    r.run(3000);
    CHECK(r.took({{0, 0xB9, 31, 6}, {0, 0xB9, 40, 1}}));
}

/// B's setup fails halfway: the synth is no longer as A left it, so going back to A sets it up again.
void halfASetup()
{
    Rig r;
    r.place = kPeak;
    const PresetPtr a = presetOf("setup = cc 50 1\n"), b = presetOf("setup = cc 31 6\nsetup = cc 40 1\n");
    r.preset(a, false);
    r.run(200);
    CHECK(r.took({{0, 0xB9, 50, 1}}));
    r.preset(b);
    r.failFrom = 1;
    r.run(500);
    CHECK(r.took({{0, 0xB9, 31, 6}}));
    r.failFrom = -1;
    r.preset(a);
    r.run(2000);
    CHECK(r.took({{0, 0xB9, 50, 1}}));

    // The port goes away in the middle and comes back: from the first line.
    r.preset(b);
    r.failFrom = 1;
    r.run(500);
    r.there = false;
    r.run(100);
    r.failFrom = -1;
    r.there = true;
    r.sent.clear();
    r.run(2000);
    CHECK(r.took({{0, 0xB9, 31, 6}, {0, 0xB9, 40, 1}}));
    // Also if nobody noticed more than the failure.
    r.preset(a);
    r.run(1000);
    r.preset(b);
    r.failFrom = 1;
    r.sent.clear();
    r.run(500);
    r.failFrom = -1;
    r.sent.clear();
    r.run(2000);
    CHECK(r.took({{0, 0xB9, 31, 6}, {0, 0xB9, 40, 1}}));
}

/// The port goes away and comes back, perhaps with a synth that was switched off: set up again, and nothing of what was
/// turned without it, or just before.
void portAway()
{
    Rig r;
    r.place = kPeak;
    r.preset(presetOf(std::string(kTwo) + "bank = direct 4\n"), false);
    r.load(kProgramSend, 1.0);
    r.run(1000);
    r.sent.clear();
    r.turnTo(kProgram, 8);
    r.run(10);
    r.there = false;
    r.run(100);
    r.turn(kFirstCc, 1.0);
    r.turnTo(kProgram, 9);
    r.run(1000);
    CHECK(r.took({}));
    r.there = true;
    const double back = r.ms;
    r.run(3000);
    CHECK(r.sent.size() == 2 && r.sent[0].ms == back + 100);
    CHECK(r.took({{0, 0xB9, 31, 6}, {0, 0xB9, 40, 1}}));
    r.turn(kFirstCc, 0.0);
    r.run(100);
    CHECK(r.took({{0, 0xB9, 70, 0}}));
}

/// Two instances on one port with every knob automated: notes keep their room, all knobs get their turns, and a
/// program change does not have to queue.
void sharesThePort()
{
    std::string pairs = "bank = direct 4\n", nrpns;
    for (int i = 0; i < 24; ++i) {
        pairs += "knob = K | cc " + std::to_string(40 + i) + " " + std::to_string(70 + i) + " | 0-255\n";
        nrpns += "knob = N | nrpn 1 " + std::to_string(i) + " | 0-127\n";
    }
    for (const bool two : {false, true}) {
        PresetOut a, b;
        PortLimit limit;
        PresetOut::Positions atA, atB;
        atA.fill({0.f, 1});
        atB.fill({0.f, 1});
        atA[kProgramSend] = {1.f, 1};
        std::vector<Sent> sent;
        double ms = 1000;
        const PresetOut::Send send = [&](const MidiMsg &m) {
            sent.push_back({ms, m.status, m.d1, m.d2});
            return true;
        };
        const auto ns = [&] { return static_cast<int64_t>(std::llround(ms * 1e6)); };
        a.setPreset(presetOf(pairs), false, ns());
        b.setPreset(presetOf(nrpns), false, ns());
        const auto tick = [&] {
            for (const auto &[out, at, place] : {std::tuple(&a, &atA, kPeak), std::tuple(&b, &atB, kArtemis)}) {
                out->setPlace(place, true, ns());
                out->read(*at, ns());
            }
            for (PresetOut *out : {&a, &b})
                out->sendSetup(ns(), limit, send);
            for (PresetOut *out : {&a, &b})
                out->sendProgram(ns(), limit, send);
            PresetOut::sendKnobs({&a, &b}, ns(), limit, send);
            ms += 2;
        };
        while (ms < 2000)
            tick();
        CHECK(sent.empty());
        const double start = ms, turned = start + 300;
        for (int step = 1; ms < start + 1000; ++step) {
            for (size_t i = 0; i < 24; ++i) {
                atA[kFirstCc + i] = {static_cast<float>(((step * 7 + static_cast<int>(i)) % 256) / 255.0), 0};
                if (two)
                    atB[kFirstCc + i] = {static_cast<float>(((step * 5 + static_cast<int>(i)) % 128) / 127.0), 0};
            }
            if (ms == turned)
                atA[kProgram] = {static_cast<float>(normalizedOf(5, 127)), 0};
            tick();
        }
        // Never more than 300 in a second, nor more than 12 at once.
        const size_t during = sent.size();
        CHECK(during > 280 && during <= 300);
        std::map<double, int> atOnce;
        for (const Sent &s : sent)
            CHECK(++atOnce[s.ms] <= 12);
        // Every knob had its turns, about as many as the others.
        std::map<std::pair<int, int>, int> turns;
        for (size_t i = 0; i < sent.size(); ++i)
            if (sent[i].status == 0xB9 ? sent[i].d1 >= 40 && sent[i].d1 < 64 : sent[i].d1 == 98)
                ++turns[{sent[i].status, sent[i].status == 0xB9 ? sent[i].d1 : sent[i].d2}];
        CHECK(turns.size() == (two ? 48u : 24u));
        int least = 1000, most = 0;
        for (const auto &[knob, count] : turns) {
            least = std::min(least, count);
            most = std::max(most, count);
        }
        CHECK(least >= 2 && most - least <= 2);
        // The program change: bank first, at once when its time had come.
        const auto at = std::find_if(sent.begin(), sent.end(), [](const Sent &s) { return s.status == 0xC9; });
        CHECK(at != sent.end() && at != sent.begin() && at->d1 == 5 && at->ms >= turned + 400 && at->ms <= turned + 450);
        CHECK(at != sent.end() && at != sent.begin() && (at - 1)->status == 0xB9 && (at - 1)->d1 == 0);
        // Nothing is torn apart, and all end where the knobs stand.
        while (ms < start + 2000)
            tick();
        std::array<int, 24> endA{}, endB{};
        for (size_t i = 0; i < sent.size();) {
            const Sent *const s = &sent[i];
            if (s->status == 0xC9 || s->d1 == 0) {
                ++i;
            } else if (s->status == 0xB9) {
                const bool whole = i + 1 < sent.size() && s[1].status == 0xB9 && s[1].d1 == s->d1 + 30 && s[1].ms == s->ms;
                CHECK(whole);
                if (!whole)
                    break;
                endA[static_cast<size_t>(s->d1 - 40)] = s->d2 * 2 + s[1].d2 / 64;
                i += 2;
            } else {
                const bool whole = i + 2 < sent.size() && s->d1 == 99 && s[1].d1 == 98 && s[2].d1 == 6 && s[2].ms == s->ms;
                CHECK(whole);
                if (!whole)
                    break;
                endB[static_cast<size_t>(s[1].d2)] = s[2].d2;
                i += 3;
            }
        }
        for (size_t i = 0; i < 24; ++i) {
            CHECK(endA[i] == std::lround(atA[kFirstCc + i].value * 255));
            CHECK(endB[i] == std::lround(atB[kFirstCc + i].value * 127));
        }
    }
}

/// On one tick: setup, bank, program, knobs.
void order()
{
    Rig r;
    r.place = kPeak;
    r.works = false;
    r.preset(presetOf("bank = direct 4\nsetup = cc 31 6\nknob = A | cc 70 | 0-127\n"), false);
    r.load(kProgramSend, 1.0);
    r.run(20);
    r.turn(kFirstCc, 1.0);
    r.turnTo(kProgram, 7);
    r.run(600);
    r.works = true;
    r.out.retryNow();
    r.tick();
    CHECK(r.took({{0, 0xB9, 31, 6}, {0, 0xB9, 0, 0}, {0, 0xC9, 7, 0}, {0, 0xB9, 70, 127}}));
}

} // namespace

int main()
{
    CHECK(bankAt(*presetOf(""), 3) == -1 && bankAt(*presetOf("bank = direct 8\n"), 15) == 7);
    CHECK(bankAt(*presetOf("bank = direct 4\n"), 2) == 2 && bankAt(*presetOf("bank = cc32 16\n"), 15) == 15);
    CHECK(bankAt(*presetOf("bank = cc32 1\n"), 5) == 0);
    setupOnce();
    setupNeedsThePort();
    knobs();
    presetChangeSendsNoKnob();
    programs();
    bankMessages();
    programCount();
    programLimit();
    lateEchoes();
    loading();
    order();
    halfASetup();
    portAway();
    sharesThePort();
    printf("presetout_test: %d failed\n", checkFailures);
    return checkExit();
}
