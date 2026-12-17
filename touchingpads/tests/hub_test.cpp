// The Hub with a pretend MIDI connection: learning, knobs, and instances coming and going.
#include "io/Hub.h"
#include "tests/Check.h"
#include "tests/FakeKernel.h"
#include "tests/FakeMidiLink.h"
#include "tests/LogFolder.h"
#include "tests/Threads.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace touchingpads;

namespace {

constexpr int kCc = 8;  // the first CC knob

void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

/// Where the pretend libusb's pointer to ioctl leads now.
void *ioctlOfLibusb() { return __atomic_load_n(fake::slotOfIoctl(), __ATOMIC_ACQUIRE); }

bool eventually(const std::function<bool()> &condition)
{
    for (int i = 0; i < 1000; ++i) {
        if (condition())
            return true;
        sleepMs(2);
    }
    return false;
}

std::vector<MidiMsg> takeSent()
{
    const std::lock_guard lock(fake::mutex);
    std::vector<MidiMsg> sent;
    sent.swap(fake::sent);
    return sent;
}
size_t sentCount()
{
    const std::lock_guard lock(fake::mutex);
    return fake::sent.size();
}

HostNote note(int instance, int velocity) { return {nowNs(), instance, true, 60, static_cast<uint8_t>(velocity), false}; }

PresetPtr presetOf(const std::string &lines)
{
    std::string error;
    std::optional<Preset> preset = parsePreset("name = X\n" + lines, error);
    CHECK(preset.has_value());
    return std::make_shared<const Preset>(preset.value_or(Preset{}));
}

const PresetPtr kOneKnob = presetOf("knob = A | cc 79 | 0-127\n");

void loadPlace(int instance, const SavedPlace &place) { Hub::get().load(instance, place, kOneKnob); }

/// Exactly these messages, as status and data.
bool same(const std::vector<MidiMsg> &sent, std::initializer_list<std::array<int, 3>> expected)
{
    const bool equal = std::equal(sent.begin(), sent.end(), expected.begin(), expected.end(), [](const MidiMsg &m, const auto &e) {
        return m.port == 0 && m.status == e[0] && m.d1 == e[1] && m.d2 == e[2];
    });
    if (!equal)
        for (const MidiMsg &m : sent)
            printf("  %02X %d %d\n", m.status, m.d1, m.d2);
    return equal;
}

void leavesMaschineAt(int64_t ns, int channel, int velocity)
{
    const std::lock_guard lock(fake::mutex);
    fake::incoming.push_back({ns, 0, static_cast<uint8_t>(channel), true, 60, static_cast<uint8_t>(velocity)});
}

void leavesMaschine(int channel, int velocity) { leavesMaschineAt(nowNs(), channel, velocity); }

/// Two notes that go out there: that is what it takes to learn a place.
void playsTo(int instance, int channel)
{
    for (const int velocity : {80, 90}) {
        CHECK(Hub::get().pushNote(note(instance, velocity)));
        leavesMaschine(channel, velocity);
        sleepMs(10);
    }
}

void learnsAndSends()
{
    Hub &hub = Hub::get();
    const int a = hub.add(), b = hub.add();
    CHECK(a >= 0 && b >= 0 && a != b);
    CHECK(hub.outputText(a) == "play two notes");

    hub.turnPreset(a, kOneKnob);
    hub.loadKnob(a, kCc, 0.25);
    hub.setKnob(a, kCc, 0.5);  // no destination yet: nothing can be sent, now or later
    sleepMs(20);
    CHECK(hub.pushNote(note(a, 70)));
    leavesMaschine(7, 70);
    sleepMs(50);
    CHECK(hub.outputText(a) == "play two notes");  // one may be a coincidence
    playsTo(a, 7);
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 8"; }));
    CHECK(hub.outputText(b) == "play two notes");
    sleepMs(20);
    CHECK(takeSent().empty());

    hub.setKnob(a, kCc, 1.0);
    CHECK(eventually([&] { return sentCount() > 0; }));
    hub.setKnob(a, kCc, 1.0);
    hub.setKnob(a, kCc, 0.9999);  // the same 7-bit value
    hub.setKnob(a, kCc + 1, 1.0); // not a knob that sends
    sleepMs(20);
    std::vector<MidiMsg> sent = takeSent();
    CHECK(sent.size() == 1 && sent[0].port == 0 && sent[0].status == 0xB7 && sent[0].d1 == 79 && sent[0].d2 == 127);

    // Loading a project sends nothing, not even when the host repeats the loaded value, slightly rounded.
    const double loaded = 63.0 / 127;
    hub.loadKnob(a, kCc, loaded);
    hub.setKnob(a, kCc, static_cast<float>(loaded));
    sleepMs(20);
    CHECK(takeSent().empty());
    hub.setKnob(a, kCc, 1.0);  // the last value sent, but a change from the loaded one
    CHECK(eventually([&] { return sentCount() == 1; }));
    takeSent();

    playsTo(a, 9);
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 10"; }));

    // Whoever gets the place of a removed instance starts empty.
    hub.remove(a);
    int c = -1;
    CHECK(eventually([&] {
        c = hub.add();
        if (c == a)
            return true;
        hub.remove(c);
        return false;
    }));
    CHECK(hub.outputText(c) == "play two notes");
    hub.setKnob(c, kCc, 0.7);
    sleepMs(20);
    CHECK(takeSent().empty());
    hub.remove(c);
    hub.remove(b);
    CHECK(fake::opened == 2 && fake::closed == 2);  // the second one in this program
}

/// A synth is unplugged while its knob is turned.
void portGoesAndReturns()
{
    Hub &hub = Hub::get();
    const int a = hub.add();
    const auto turn = [&](int value) { hub.setKnob(a, kCc, value / 127.0); };
    loadPlace(a, {});
    playsTo(a, 7);
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 8"; }));
    takeSent();

    fake::sendWorks = false;
    fake::sendAttempts = 0;
    for (int value = 1; value <= 50; ++value) {
        turn(value);
        sleepMs(3);
    }
    CHECK(fake::sendAttempts == 1);  // not once per wake
    fake::sendWorks = true;
    fake::rescan = true;
    CHECK(eventually([&] { return sentCount() > 0; }));
    sleepMs(20);
    std::vector<MidiMsg> sent = takeSent();
    CHECK(sent.size() == 1 && sent[0].d2 == 50);  // the latest value, once

    // Without any sign from ALSA it tries again after a second.
    fake::sendWorks = false;
    turn(60);
    sleepMs(50);
    fake::sendWorks = true;
    sleepMs(300);
    CHECK(sentCount() == 0);
    CHECK(eventually([&] { return sentCount() == 1; }));
    sent = takeSent();
    CHECK(sent.size() == 1 && sent[0].d2 == 60);

    // A project loaded meanwhile replaces the unsent value, and is not sent.
    fake::sendWorks = false;
    turn(70);
    sleepMs(20);
    hub.loadKnob(a, kCc, 70 / 127.0);
    sleepMs(20);
    fake::sendWorks = true;
    fake::rescan = true;
    sleepMs(50);
    CHECK(sentCount() == 0);

    // A value the old synth missed does not go to the next one.
    fake::sendWorks = false;
    turn(80);
    sleepMs(20);
    playsTo(a, 9);
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 10"; }));
    fake::sendWorks = true;
    fake::rescan = true;
    sleepMs(50);
    CHECK(sentCount() == 0);
    turn(81);
    CHECK(eventually([&] { return sentCount() == 1; }));
    CHECK(takeSent()[0].status == 0xB9);
    hub.remove(a);
}

void comesAndGoes()
{
    Hub &hub = Hub::get();
    const int before = fake::opened;
    for (int i = 0; i < 200; ++i) {
        const int a = hub.add();
        CHECK(a >= 0);
        hub.pushNote(note(a, 1 + i % 127));
        if (i % 2) {
            const int b = hub.add();
            hub.remove(a);
            hub.remove(b);
        } else
            hub.remove(a);
    }
    CHECK(fake::opened - before == 200);
    CHECK(fake::opened == fake::closed);
    hub.remove(-1);
    CHECK(!hub.pushNote(note(-1, 80)));
    hub.setKnob(-1, kCc, 1.0);
    hub.loadKnob(-1, kCc, 1.0);
    hub.turnPreset(-1, kOneKnob);
    hub.load(-1, {}, kOneKnob);
    hub.log("nobody reads this");
    CHECK(fake::opened == fake::closed);
}

void removedWhilePlaying()
{
    Hub &hub = Hub::get();
    const int stays = hub.add();
    loadPlace(stays, {"Fake Synth", 3});
    std::atomic<bool> playing{true};
    std::atomic<int> accepted{0};
    std::thread audio([&] {  // plays the instance that stays, at any moment of the others' lives
        for (int i = 0; playing; ++i) {
            accepted += hub.pushNote(note(stays, 1 + i % 127));
            hub.setKnob(stays, kCc, (i % 128) / 127.0);
            if (i % 50 == 0)
                std::this_thread::yield();
        }
    });
    for (int i = 0; i < 300; ++i) {
        int other = hub.add();
        if (other < 0)  // this goes faster than the Hub thread frees the numbers, above all with a sanitizer
            eventually([&] { return (other = hub.add()) >= 0; });
        CHECK(other >= 0 && other != stays);
        hub.turnPreset(stays, i % 2 ? kOneKnob : presetOf("setup = cc 31 6\n"));  // the old ones are freed meanwhile
        hub.load(other, {"Fake Synth", 4}, presetOf("knob = B | cc 80 | 0-127\n"));
        std::thread itsAudio([&] {
            for (int n = 0; n < 100; ++n)
                hub.pushNote(note(other, 1 + n));
        });
        itsAudio.join();
        hub.remove(other);  // its notes are still queued
    }
    playing = false;
    audio.join();
    CHECK(accepted > 0);
    hub.remove(stays);
    CHECK(fake::opened == fake::closed);
    takeSent();
}

void limits()
{
    Hub &hub = Hub::get();
    std::vector<int> all;
    for (int i = 0; i < Hub::kMaxInstances; ++i)
        all.push_back(hub.add());
    CHECK(all.back() >= 0);
    CHECK(hub.add() == -1);
    for (const int i : all)
        hub.remove(i);

    const int a = hub.add();
    fake::stall = true;
    sleepMs(20);
    int accepted = 0;
    while (accepted < 100'000 && hub.pushNote(note(a, 80)))
        ++accepted;
    CHECK(accepted > 100 && accepted < 100'000);  // full: refused at once, without waiting
    fake::stall = false;
    CHECK(eventually([&] { return hub.pushNote(note(a, 80)); }));
    hub.remove(a);
}

void withoutMidi()
{
    Hub &hub = Hub::get();
    fake::openWorks = false;
    const int a = hub.add();
    CHECK(eventually([&] { return hub.outputText(a) == "no MIDI"; }));
    CHECK(hub.pushNote(note(a, 80)));
    hub.setKnob(a, kCc, 1.0);
    sleepMs(20);
    CHECK(takeSent().empty());
    hub.remove(a);
    fake::openWorks = true;
}

SavedPlace placeOf(int channel) { return {"Fake Synth", static_cast<uint8_t>(channel)}; }

/// The place of a project: where the Sound's notes go, from the first moment, and without a message.
void loadsPlace()
{
    Hub &hub = Hub::get();
    const SavedPlace synth{"Fake Synth", 4};
    const double loaded = 63.0 / 127;
    CHECK(hub.savedPlace(-1).empty());
    loadPlace(-1, synth);

    // The port is there: the place is alive at once, and what the project says is not sent.
    int a = hub.add();
    CHECK(hub.savedPlace(a).empty());
    hub.loadKnob(a, kCc, loaded);
    loadPlace(a, synth);
    CHECK(hub.savedPlace(a) == synth);  // before the Hub thread has looked, and after
    hub.setKnob(a, kCc, static_cast<float>(loaded));  // the host repeats the value
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 5"; }));
    CHECK(hub.savedPlace(a) == synth);
    sleepMs(30);
    CHECK(takeSent().empty());
    hub.setKnob(a, kCc, 1.0);
    CHECK(eventually([&] { return sentCount() == 1; }));
    const std::vector<MidiMsg> sent = takeSent();
    CHECK(sent[0].port == 0 && sent[0].status == 0xB4 && sent[0].d1 == 79 && sent[0].d2 == 127);

    // A project without a place makes it unknown; a note then teaches it.
    loadPlace(a, {});
    CHECK(eventually([&] { return hub.outputText(a) == "play two notes"; }));
    CHECK(hub.savedPlace(a).empty());
    playsTo(a, 1);
    CHECK(eventually([&] { return hub.savedPlace(a) == placeOf(1); }));
    hub.remove(a);

    // The port is not there yet: the place is kept and shown, nothing is sent, and it comes alive with its port.
    fake::portIsThere = false;
    a = hub.add();
    hub.loadKnob(a, kCc, loaded);
    loadPlace(a, {"Fake Synth", 2});
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 3 (not connected)"; }));
    CHECK(hub.savedPlace(a) == placeOf(2));
    hub.setKnob(a, kCc, 1.0);
    sleepMs(30);
    CHECK(takeSent().empty());
    fake::portIsThere = true;
    fake::rescan = true;
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 3"; }));
    sleepMs(30);
    CHECK(takeSent().empty());
    hub.setKnob(a, kCc, 0.5);
    CHECK(eventually([&] { return sentCount() == 1; }));
    CHECK(takeSent()[0].status == 0xB2);
    hub.remove(a);

    // Right after a load the Hub has not looked for the port: no "(not connected)" yet.
    fake::portIsThere = false;
    fake::stall = true;
    sleepMs(10);
    a = hub.add();
    loadPlace(a, {"Fake Synth", 2});
    CHECK(hub.outputText(a) == "Fake Synth ch 3");
    fake::stall = false;
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 3 (not connected)"; }));
    hub.remove(a);

    // A match that is withdrawn within its window does not take the project's place with it, however late the Hub
    // thread is: it reads the contradicting note only after the window has passed by the clock. Gap -1: none comes.
    for (const int gapMs : {7, 19, -1}) {
        fake::portIsThere = false;
        a = hub.add();
        loadPlace(a, {"Fake Synth", 2});
        CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 3 (not connected)"; }));
        hub.pushNote(note(a, 70));
        leavesMaschine(1, 70);
        sleepMs(60);
        const int64_t start = nowNs();  // of the second match
        hub.pushNote({start, a, true, 60, 80, false});
        leavesMaschineAt(start + 1'000'000, 1, 80);
        CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 2 (not connected)"; }));  // learned
        fake::stall = true;
        sleepMs(10);
        if (gapMs >= 0)
            leavesMaschineAt(start + (1 + gapMs) * 1'000'000LL, 2, 80);  // two places for one note: unclear
        sleepMs(40);
        fake::stall = false;
        const char *shown = gapMs >= 0 ? "Fake Synth ch 3 (not connected)" : "Fake Synth ch 2 (not connected)";
        const SavedPlace saved = placeOf(gapMs >= 0 ? 2 : 1);
        CHECK(eventually([&] { return hub.outputText(a) == shown; }));
        sleepMs(30);
        CHECK(hub.outputText(a) == shown);
        CHECK(hub.savedPlace(a) == saved);
        fake::portIsThere = true;
        fake::rescan = true;
        sleepMs(50);
        CHECK(hub.outputText(a) == (gapMs >= 0 ? "Fake Synth ch 3" : "Fake Synth ch 2"));  // a learned place wins for good
        CHECK(hub.savedPlace(a) == saved);
        hub.remove(a);
    }

    // A note that is learned before the port appears wins over the place of the project.
    fake::portIsThere = false;
    a = hub.add();
    loadPlace(a, {"Fake Synth", 2});
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 3 (not connected)"; }));
    playsTo(a, 9);
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 10 (not connected)"; }));  // its port is not there
    CHECK(hub.savedPlace(a) == placeOf(9));
    fake::portIsThere = true;
    fake::rescan = true;
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 10"; }));
    sleepMs(50);
    CHECK(hub.outputText(a) == "Fake Synth ch 10");
    CHECK(hub.savedPlace(a) == placeOf(9));
    fake::portIsThere = false;  // unplugged: still the place to save
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 10 (not connected)"; }));
    CHECK(hub.savedPlace(a) == placeOf(9));
    fake::portIsThere = true;
    hub.remove(a);

    // Whoever gets the number of a removed instance starts without a place.
    a = hub.add();
    CHECK(hub.savedPlace(a).empty() && hub.outputText(a) == "play two notes");
    hub.remove(a);
    takeSent();
}

/// The log's first lines say what runs here and how; the threads can be told apart from outside.
void introducesItself(const LogFolder &logs)
{
    Hub &hub = Hub::get();
    const int a = hub.add();
    CHECK(waitForThread("tp-hub") && waitForThread("tp-log"));
    CHECK(blocksAllSignals("tp-hub"));
    CHECK(logs.waitFor("MIDI thread: SCHED_", 1));
    CHECK(logs.count(", CPUs 0") == 1 && logs.count("; real-time priority: ") == 1);
    const std::string text = logs.text(), first = text.substr(0, text.find('\n'));
    CHECK(first.find("TouchingPads " TP_VERSION " (" TP_GIT ") started from ") != std::string::npos);
    CHECK(first.ends_with("/hub_test"));
    hub.remove(a);
    CHECK(!hasThread("tp-hub"));
}

/// Waiting for MIDI does not wait any more: the thread must not take a whole CPU at real-time priority.
void doesNotSpin(const LogFolder &logs)
{
    constexpr const char *kTold = "the MIDI input does not wait any more";
    Hub &hub = Hub::get();
    const int a = hub.add();
    sleepMs(100);
    CHECK(logs.count(kTold) == 0);
    fake::spin = true;
    fake::waits = 0;
    sleepMs(300);
    CHECK(fake::waits > 50 && fake::waits < 300);
    playsTo(a, 3);  // and it goes on working
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 4"; }));
    fake::spin = false;
    sleepMs(20);
    fake::spin = true;
    sleepMs(50);
    fake::spin = false;
    CHECK(logs.waitFor(kTold, 1));
    hub.remove(a);
    CHECK(logs.count(kTold) == 1);
}

/// The setup line says how many messages there were, and does not come for none.
void tellsSetup(const LogFolder &logs)
{
    Hub &hub = Hub::get();
    const int before = logs.count("the synth is set up");
    const int a = hub.add();
    hub.load(a, {"Fake Synth", 4}, presetOf("setup = cc 31 6\nsetup = cc 32 7\nsetup = cc 33 8\n"));
    CHECK(logs.waitFor("the synth is set up for the preset, messages: 3\n", 1));
    hub.turnPreset(a, presetOf("knob = A | cc 70 | 0-127\n"));
    sleepMs(700);
    CHECK(logs.count("the synth is set up") == before + 1);
    takeSent();
    hub.remove(a);
}

constexpr double kYes = 1.0;
double programAt(int program) { return normalizedOf(program, 127); }

/// The Preset knob is turned through several presets: one set of setup messages, and nothing else by itself.
void scrollsPresets()
{
    Hub &hub = Hub::get();
    const int a = hub.add();
    const PresetPtr first = presetOf("setup = cc 31 1\nprogram send = yes\nknob = A | cc 70 | 0-127\n");
    const PresetPtr last = presetOf("setup = cc 31 9\nsetup = cc 32 8\nprogram send = yes\nbank = spread 8\nknob = B | cc 71 | 5-50\n");
    hub.load(a, {"Fake Synth", 4}, presetOf(""));
    for (const int id : {static_cast<int>(kProgram), kCc, kCc + 1})
        hub.loadKnob(a, id, 0.6);
    sleepMs(200);
    for (int i = 0; i < 5; ++i) {
        hub.turnPreset(a, i % 2 ? last : first);
        hub.loadKnob(a, kProgramSend, kYes);
        hub.setKnob(a, kProgramSend, kYes);  // the host hands it back
        sleepMs(60);
    }
    hub.turnPreset(a, last);
    const int64_t start = nowNs();
    CHECK(eventually([] { return sentCount() > 0; }));
    CHECK(nowNs() - start >= PresetOut::kPresetNs);
    sleepMs(600);
    CHECK(same(takeSent(), {{0xB4, 31, 9}, {0xB4, 32, 8}}));
    hub.remove(a);
}

/// A project: only its setup messages, and only once its port is there. Nothing else, also when the host repeats it all.
void loadsProject()
{
    Hub &hub = Hub::get();
    fake::portIsThere = false;
    const int a = hub.add();
    hub.load(a, {"Fake Synth", 4}, presetOf("setup = cc 31 6\nbank = spread 8\nknob = A | cc 70 | 0-127\n"));
    const auto all = [&](const auto &set) {
        for (const int id : {static_cast<int>(kBank), static_cast<int>(kProgram), static_cast<int>(kProgramSend), kCc, kCc + 1})
            set(id);
    };
    all([&](int id) { hub.loadKnob(a, id, 1.0); });
    all([&](int id) { hub.setKnob(a, id, 1.0); });
    sleepMs(600);
    CHECK(sentCount() == 0);
    fake::portIsThere = true;
    fake::rescan = true;
    CHECK(eventually([] { return sentCount() > 0; }));
    all([&](int id) { hub.setKnob(a, id, 1.0); });
    sleepMs(700);
    CHECK(same(takeSent(), {{0xB4, 31, 6}}));
    // Unplugged and back: set up again, but nothing of what was turned meanwhile.
    fake::portIsThere = false;
    sleepMs(30);
    hub.setKnob(a, kCc, 0.2);
    hub.setKnob(a, kProgram, 0.2);
    sleepMs(600);
    fake::portIsThere = true;
    fake::rescan = true;
    sleepMs(700);
    CHECK(same(takeSent(), {{0xB4, 31, 6}}));
    hub.remove(a);
}

/// A knob that is turned at once after a new place was learned: after the setup messages, and not lost.
void turnedTooEarly()
{
    Hub &hub = Hub::get();
    const int a = hub.add();
    hub.load(a, {}, presetOf("setup = cc 31 6\nknob = A | cc 70 | 0-127\n"));
    playsTo(a, 7);
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 8"; }));
    const int64_t start = nowNs();
    hub.setKnob(a, kCc, 0.5);
    sleepMs(20);
    hub.setKnob(a, kCc, 1.0);
    sleepMs(30);
    CHECK(sentCount() == 0 || nowNs() - start > 80'000'000);  // a busy PC
    CHECK(eventually([] { return sentCount() >= 2; }));
    sleepMs(50);
    CHECK(same(takeSent(), {{0xB7, 31, 6}, {0xB7, 70, 127}}));
    // Another place: set up again.
    playsTo(a, 9);
    CHECK(eventually([] { return sentCount() > 0; }));
    sleepMs(200);
    CHECK(same(takeSent(), {{0xB9, 31, 6}}));
    hub.remove(a);
}

/// Two Sounds, each with its synth: what one does never reaches the other's channel.
void twoSynths()
{
    Hub &hub = Hub::get();
    const int a = hub.add(), b = hub.add();
    hub.load(a, {"Fake Synth", 9}, presetOf("knob = A | cc 29 61 | 0-255\n"));
    hub.load(b, {"Fake Synth", 7}, presetOf("setup = cc 31 6\nbank = spread 8\nknob = B | cc 75 | 0-127\n"));
    sleepMs(200);
    CHECK(same(takeSent(), {{0xB7, 31, 6}}));
    hub.setKnob(a, kCc, 1.0);
    CHECK(eventually([] { return sentCount() == 2; }));
    hub.setKnob(b, kCc, 1.0);
    CHECK(eventually([] { return sentCount() == 3; }));
    CHECK(same(takeSent(), {{0xB9, 29, 127}, {0xB9, 61, 64}, {0xB7, 75, 127}}));

    // No: nothing. Yes by hand: the current one once. Three quick turns: one, bank first.
    sleepMs(400);
    hub.setKnob(b, kProgram, programAt(3));
    sleepMs(500);
    CHECK(sentCount() == 0);
    hub.setKnob(b, kProgramSend, kYes);
    sleepMs(700);
    CHECK(same(takeSent(), {{0xB7, 0, 8}, {0xC7, 3, 0}}));
    hub.setKnob(b, kBank, normalizedOf(1, 15));
    for (const int program : {4, 5, 6}) {
        hub.setKnob(b, kProgram, programAt(program));
        sleepMs(100);
    }
    hub.setKnob(a, kProgram, programAt(50));  // a's Program send is still No
    sleepMs(700);
    CHECK(same(takeSent(), {{0xB7, 0, 24}, {0xC7, 6, 0}}));
    hub.remove(a);
    hub.remove(b);
}

/// The file on the card keeps libusb as it is; all the rest works.
void padsOff(const LogFolder &logs)
{
    const std::string file = logs.path + "/pads-off.txt";
    setenv("TOUCHINGPADS_DIR", logs.path.c_str(), 1);
    std::ofstream(file).flush();
    Hub &hub = Hub::get();
    const int ons = logs.count("pad pressure: on\n");
    int a = hub.add();
    CHECK(logs.waitFor("no pad pressure: switched off by pads-off.txt\n", 1));
    CHECK(ioctlOfLibusb() == fake::normalIoctl());
    CHECK(fake::reap({0x02, 5, 0x14, 0x3D}));
    hub.load(a, {}, kOneKnob);
    playsTo(a, 2);
    CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 3"; }));
    sleepMs(150);
    hub.setKnob(a, kCc, 1.0);
    CHECK(eventually([] { return sentCount() == 1; }));
    CHECK(same(takeSent(), {{0xB2, 79, 127}}));
    hub.remove(a);
    CHECK(logs.count("pad pressure: on\n") == ons && logs.count("pad events:") == 0);

    std::filesystem::remove(file);
    a = hub.add();  // read again at each start
    CHECK(logs.waitFor("pad pressure: on\n", ons + 1));
    CHECK(ioctlOfLibusb() != fake::normalIoctl());
    hub.remove(a);
    unsetenv("TOUCHINGPADS_DIR");
}

/// An exception on the Hub's thread: libusb is put back, and the instances go on without MIDI.
void survivesExceptions(const LogFolder &logs)
{
    Hub &hub = Hub::get();
    int told = 0;
    for (const auto &[failure, why] : {std::pair(fake::Failure::Standard, "the MIDI thread has failed: made by the test\n"),
                                       std::pair(fake::Failure::Strange, "the MIDI thread has failed: unknown exception\n")}) {
        const int a = hub.add(), b = hub.add();
        loadPlace(a, {"Fake Synth", 6});
        CHECK(eventually([&] { return hub.outputText(a) == "Fake Synth ch 7"; }));
        CHECK(eventually([] { return ioctlOfLibusb() != fake::normalIoctl(); }));
        const int closed = fake::closed;
        fake::failure = failure;
        CHECK(logs.waitFor(why, 1));
        CHECK(logs.waitFor("libusb is as it was\n", ++told));
        CHECK(fake::closed == closed + 1 && ioctlOfLibusb() == fake::normalIoctl());
        CHECK(hub.outputText(a) == "no MIDI" && hub.outputText(b) == "no MIDI");
        CHECK(hub.savedPlace(a) == (SavedPlace{"Fake Synth", 6}));  // for the project
        hub.setKnob(a, kCc, 1.0);
        for (int i = 0; i < 5000; ++i)  // Maschine plays on
            hub.pushNote(note(a, 80));
        hub.remove(b);
        sleepMs(60);
        CHECK(hub.pushNote(note(a, 80)));  // nothing has filled up
        std::vector<int> more;  // the number of a removed instance is free again
        for (int n = hub.add(); n >= 0; n = hub.add())
            more.push_back(n);
        CHECK(more.size() == Hub::kMaxInstances - 1);
        for (const int n : more)
            hub.remove(n);
        hub.remove(a);
        CHECK(takeSent().empty());
    }
    const int c = hub.add();  // a new start has everything again
    loadPlace(c, {"Fake Synth", 6});
    CHECK(eventually([&] { return hub.outputText(c) == "Fake Synth ch 7"; }));
    hub.remove(c);
}

/// At the latest when the plug-in goes, the log has the numbers that show where something got lost.
void tellsNumbers(const LogFolder &logs)
{
    Hub &hub = Hub::get();
    const int none = logs.count("stats: ");
    int a = hub.add();
    sleepMs(50);
    hub.remove(a);
    CHECK(logs.count("stats: ") == none);  // nothing has happened

    a = hub.add();
    hub.load(a, {}, presetOf("setup = cc 31 6\nknob = A | cc 70 | 0-127\n"));
    sleepMs(50);
    const std::string its = std::to_string(a);
    for (const int velocity : {78, 79}) {
        CHECK(fake::reap({0x02, 5, 0x12, 0x8B}));  // hit with 651: velocity 78
        hub.pushNote(note(a, velocity));
        leavesMaschine(7, velocity);
        sleepMs(50);
        CHECK(fake::reap({0x02, 5, 0x30, 0}));
    }
    hub.pushNote(note(a, 33));  // does not go out
    sleepMs(300);
    fake::sendWorks = false;
    hub.setKnob(a, kCc, 1.0);
    sleepMs(20);
    fake::sendWorks = true;
    hub.remove(a);
    takeSent();
    CHECK(logs.count("stats: pad reports 4, presses 2; notes matched 2, unmatched 1 in and 0 out\n") == 1);
    CHECK(logs.count("stats: note-ons in, by instance: " + its + ":3; out, by Maschine's port: 14:0 2\n") == 1);
    CHECK(logs.count("stats: sent/failed: pressure 0/0, setup 1/0, program 0/0, knobs 0/1; since the last stats: longest turn ") == 1);
    CHECK(logs.count("note 60 of instance " + its + ", v78, belongs to pad 5; nearest press: pad 5, ") == 1);
    CHECK(logs.count(" ms before, value 651, for which v78 is expected\n") == 3);  // the third note has no press of its own
    CHECK(logs.count("unmatched: instance " + its + " got pitch 60 v33; nearest note out: ") == 1);
}

/// The pads come through a pretend libusb from here on.
void padTrouble(const LogFolder &logs)
{
    Hub &hub = Hub::get();
    const int ons = logs.count("pad pressure: on\n");
    const int a = hub.add();
    CHECK(logs.waitFor("pad pressure: on\n", ons + 1));
    CHECK(fake::reap({0x02, 5, 0x14, 0x3D}));
    hub.pushNote({nowNs(), a, true, 60, 95, false});
    sleepMs(20);
    fake::stall = true;
    sleepMs(20);
    for (int i = 0; i < 1500; ++i)
        CHECK(fake::reap({0x02, 5, 0x41, 0x23}));
    CHECK(fake::reap({0x02, 5, 0x30, 0}));  // the pad's release is lost
    fake::stall = false;
    CHECK(logs.waitFor("pad queue full, reports dropped: 477\n", 1));  // now, not only at the end
    const std::string its = " " + std::to_string(a) + ":";
    CHECK(logs.waitFor(its + "60 v95>5", 1));
    hub.pushNote({nowNs(), a, true, 61, 80, false});
    CHECK(logs.waitFor(its + "61 v80>none", 1));  // pad 5 counts as released, so it is not "hardest"
    sleepMs(250);
    CHECK(logs.count("pad queue full") == 1);
    hub.remove(a);

    // A page that stays writable is worth one line, whether it happens at the start or at the end.
    constexpr const char *kWritable = "could not make libusb's table read-only again";
    CHECK(logs.count(kWritable) == 0);
    fake::refuseReadOnly = true;
    int b = hub.add();
    CHECK(logs.waitFor(kWritable, 1));
    fake::refuseReadOnly = false;
    hub.remove(b);
    CHECK(logs.count(kWritable) == 1);
    b = hub.add();
    CHECK(logs.waitFor("pad pressure: on\n", ons + 3));
    fake::refuseReadOnly = true;
    hub.remove(b);
    CHECK(logs.count(kWritable) == 2);
    fake::refuseReadOnly = false;
}

void matchesNotesToPads(const LogFolder &logs)
{
    Hub &hub = Hub::get();
    const int a = hub.add(), b = hub.add();
    sleepMs(50);  // until the Hub reads the pads
    const auto got = [](int instance, const char *what) { return " " + std::to_string(instance) + ":" + what; };
    const auto play = [&](int instance, int pitch, int velocity, bool playing = false) {
        CHECK(hub.pushNote({nowNs(), instance, true, static_cast<uint8_t>(pitch), static_cast<uint8_t>(velocity), playing}));
    };
    CHECK(fake::reap({0x02, 10, 0x14, 0x3D, 8, 0x11, 0xD4}));  // hit with 1085 and 468
    play(b, 64, 68);
    play(b, 66, 95);
    CHECK(logs.waitFor(got(b, "64 v68>8"), 1) && logs.waitFor(got(b, "66 v95>10"), 1));
    sleepMs(10);  // the window of the presses is over
    play(b, 50, 80, true);
    play(b, 51, 80);
    play(a, 66, 95);
    CHECK(logs.waitFor(got(b, "50 v80>none"), 1) && logs.waitFor(got(b, "51 v80>hardest"), 1));
    CHECK(logs.waitFor(got(a, "66 v95>none"), 1));

    // Over before the Hub has looked at it.
    play(b, 53, 80);
    CHECK(hub.pushNote({nowNs(), b, false, 53, 0, false}));
    CHECK(logs.waitFor(got(b, "53 v80>hardest"), 1));

    // Many notes: few lines, and none of them secretly missing.
    const int lines = logs.count("notes to pads:");
    for (int i = 0; i < 100; ++i) {
        play(b, 64, 68);
        sleepMs(5);
    }
    sleepMs(700);
    const int more = logs.count("notes to pads:") - lines;
    CHECK(more >= 1 && more <= 6);
    CHECK(logs.count(" more") >= 1);

    // Whoever gets b's number starts without its notes and pads.
    hub.remove(b);
    int c = -1;
    CHECK(eventually([&] {
        c = hub.add();
        if (c == b)
            return true;
        hub.remove(c);
        return false;
    }));
    play(c, 52, 80);
    CHECK(logs.waitFor(got(c, "52 v80>none"), 1));
    play(c, 54, 80);
    play(a, 55, 80);
    sleepMs(8);  // read, but not decided yet
    hub.remove(c);
    CHECK(logs.waitFor(got(c, "54 v80>none"), 1) && logs.waitFor(got(a, "55 v80>none"), 1));
    play(a, 56, 80);
    sleepMs(8);
    hub.remove(a);
    CHECK(logs.count(got(a, "56 v80>none")) == 1);
}

/// From a pad to the MIDI port, with the settings of the knobs.
void sendsPressure(const LogFolder &logs)
{
    Hub &hub = Hub::get();
    const auto set = [&](int instance, Param id, int step) { hub.loadKnob(instance, id, normalizedOf(step, specOf(id).steps)); };
    const auto pad = [](int number, int type, int value) {
        CHECK(fake::reap({0x02, static_cast<uint8_t>(number), static_cast<uint8_t>(type << 4 | value >> 8),
                          static_cast<uint8_t>(value)}));
    };
    const auto noteOff = [&](int instance, int pitch) {
        const std::lock_guard lock(fake::mutex);
        fake::incoming.push_back({nowNs(), 0, 5, false, static_cast<uint8_t>(pitch), 0});
        hub.pushNote({nowNs(), instance, false, static_cast<uint8_t>(pitch), 0, false});
    };
    const auto press = [&](int instance, int number, int pitch) {
        pad(number, 1, 651);
        hub.pushNote({nowNs(), instance, true, static_cast<uint8_t>(pitch), 78, false});
        {
            const std::lock_guard lock(fake::mutex);
            fake::incoming.push_back({nowNs(), 0, 5, true, static_cast<uint8_t>(pitch), 78});
        }
        sleepMs(30);
    };
    const auto is = [](const MidiMsg &m, int status, int d1, int d2) {
        return m.port == 0 && m.status == status && m.d1 == d1 && m.d2 == d2;
    };
    const int a = hub.add();
    set(a, kPressureStart, 0);
    set(a, kSmoothing, 0);
    sleepMs(50);  // until the Hub reads the pads
    takeSent();
    press(a, 5, 60);
    press(a, 6, 64);
    CHECK(sentCount() == 0);
    pad(5, 4, 2048);
    CHECK(eventually([] { return sentCount() > 0; }));
    sleepMs(20);
    std::vector<MidiMsg> sent = takeSent();
    CHECK(sent.size() == 1 && is(sent[0], 0xA5, 60, 64));

    // A loaded project changes the settings: Hard 3 as channel pressure. Only what that asks for is sent.
    set(a, kPressureCurve, 6);
    set(a, kPressureMode, static_cast<int>(Mode::Channel));
    CHECK(eventually([] { return sentCount() >= 2; }));
    sleepMs(20);
    sent = takeSent();
    CHECK(sent.size() >= 2 && is(sent.back(), 0xD5, 22, 0) && is(sent[sent.size() - 2], 0xA5, 60, 0));
    set(a, kPressureCurve, 3);
    sleepMs(20);
    takeSent();

    // Not once per wake while the port is gone; then the newest value.
    fake::sendWorks = false;
    fake::sendAttempts = 0;
    for (int value = 1000; value < 3000; value += 100) {
        pad(5, 4, value);
        sleepMs(3);
    }
    CHECK(fake::sendAttempts >= 1 && fake::sendAttempts <= 3);  // after 50 ms, then 100
    fake::sendWorks = true;
    fake::rescan = true;
    CHECK(eventually([] { return sentCount() > 0; }));
    sleepMs(20);
    sent = takeSent();
    CHECK(sent.size() == 1 && is(sent[0], 0xD5, 90, 0));

    // A note that no pad explains follows the hardest pad, until the transport starts. No note says that it does.
    set(a, kPressureMode, static_cast<int>(Mode::Poly));
    press(a, 7, 67);
    hub.pushNote({nowNs(), a, true, 30, 111, false});
    {
        const std::lock_guard lock(fake::mutex);
        fake::incoming.push_back({nowNs(), 0, 5, true, 30, 111});
    }
    CHECK(eventually([] { return sentCount() >= 3; }));
    sent = takeSent();
    CHECK(sent.size() == 3 && is(sent[2], 0xA5, 30, 90));
    hub.setPlaying(a, true);
    CHECK(eventually([] { return sentCount() > 0; }));
    sent = takeSent();
    CHECK(sent.size() == 1 && is(sent[0], 0xA5, 30, 0));

    // Pressure that Maschine hands over is not sent on, as decided for now.
    CHECK(hub.pushPressure({nowNs(), a, 64, 100}) == Hub::kForwardHostPressure);
    noteOff(a, 60);
    CHECK(eventually([] { return sentCount() > 0; }));
    sleepMs(20);
    sent = takeSent();
    CHECK(sent.size() == 1 && is(sent[0], 0xA5, 60, 0));

    // All at once, after the Hub was held up: the zero of an ended note, setup, bank, program, knob, pressure.
    press(a, 8, 72);
    pad(8, 4, 3000);
    sleepMs(50);
    hub.turnPreset(a, presetOf("pressure = cc 20\nbank = direct 4\nsetup = cc 31 6\nknob = A | cc 70 | 0-127\n"));
    sleepMs(20);
    hub.loadKnob(a, kProgramSend, kYes);
    hub.setKnob(a, kProgram, programAt(7));
    sleepMs(20);
    takeSent();
    fake::stall = true;
    sleepMs(500);
    noteOff(a, 72);
    pad(6, 4, 2048);
    hub.setKnob(a, kCc, 1.0);
    fake::stall = false;
    CHECK(eventually([] { return sentCount() >= 6; }));
    sleepMs(20);
    CHECK(same(takeSent(), {{0xA5, 72, 0}, {0xB5, 31, 6}, {0xB5, 0, 0}, {0xC5, 7, 0}, {0xB5, 70, 127}, {0xA5, 64, 64}}));
    // Pressure as a CC is the preset's.
    set(a, kPressureMode, static_cast<int>(Mode::Cc));
    CHECK(eventually([] { return sentCount() >= 2; }));
    sleepMs(20);
    sent = takeSent();
    CHECK(std::any_of(sent.begin(), sent.end(), [&](const MidiMsg &m) { return is(m, 0xB5, 20, 64); }));
    CHECK(std::none_of(sent.begin(), sent.end(), [&](const MidiMsg &m) { return m.status == 0xB5 && m.d1 != 20; }));
    set(a, kPressureMode, static_cast<int>(Mode::Poly));
    pad(8, 3, 0);

    // The last instance goes while pads are held: remove returns when every note is back at 0, though that is
    // more than may be sent at once.
    for (const int number : {5, 6, 7})
        pad(number, 3, 0);
    sleepMs(20);
    const auto holdTwelve = [&](int instance) {
        takeSent();
        for (int i = 0; i < 12; ++i) {
            press(instance, i, 70 + i);
            pad(i, 4, 4095);
        }
        CHECK(eventually([] { return sentCount() >= 12; }));
        sleepMs(100);
        takeSent();
    };
    const auto release = [&] {
        for (int i = 0; i < 12; ++i)
            pad(i, 3, 0);
    };
    const auto allZero = [](const std::vector<MidiMsg> &messages) {
        return messages.size() == 12 && std::all_of(messages.begin(), messages.end(), [](const MidiMsg &m) {
                   return m.status == 0xA5 && m.d1 >= 70 && m.d1 < 82 && m.d2 == 0;
               });
    };
    const auto msToRemove = [&](int instance) {
        const int64_t start = nowNs();
        hub.remove(instance);
        return static_cast<double>(nowNs() - start) / 1e6;
    };
    constexpr const char *kLeft = "pressure is left";
    holdTwelve(a);
    hub.remove(a);
    CHECK(allZero(takeSent()));
    release();

    // Sending fails just then, for a short time.
    int b = hub.add();
    sleepMs(50);
    holdTwelve(b);
    fake::sendWorks = false;
    std::thread repair([] {
        sleepMs(200);
        fake::sendWorks = true;
    });
    const double waited = msToRemove(b);
    CHECK(waited >= 200 && waited < 400);
    repair.join();
    CHECK(allZero(takeSent()));
    CHECK(logs.count(kLeft) == 0);
    release();

    // It goes on failing: given up after half a second, and the log says so.
    b = hub.add();
    sleepMs(50);
    holdTwelve(b);
    fake::sendWorks = false;
    fake::sendAttempts = 0;
    CHECK(msToRemove(b) < 700);
    CHECK(fake::sendAttempts >= 8 && fake::sendAttempts <= 30);
    CHECK(logs.count(kLeft) == 1);
    fake::sendWorks = true;
    release();

    // The port is gone: nothing to wait for, but still worth a line.
    b = hub.add();
    sleepMs(50);
    holdTwelve(b);
    fake::sendWorks = false;
    fake::portIsThere = false;
    CHECK(msToRemove(b) < 100);
    CHECK(logs.count(kLeft) == 2);
    fake::sendWorks = true;
    fake::portIsThere = true;
    release();
}

} // namespace

int main()
{
    const LogFolder logs;
    logs.use();
    introducesItself(logs);
    learnsAndSends();
    portGoesAndReturns();
    comesAndGoes();
    removedWhilePlaying();
    limits();
    withoutMidi();
    scrollsPresets();
    loadsProject();
    turnedTooEarly();
    twoSynths();
    tellsSetup(logs);
    doesNotSpin(logs);
    CHECK(fake::loadLibusb(FAKEUSB));
    padsOff(logs);
    survivesExceptions(logs);
    tellsNumbers(logs);
    padTrouble(logs);
    matchesNotesToPads(logs);
    loadsPlace();
    sendsPressure(logs);
    printf("hub_test: %d failed\n", checkFailures);
    return checkExit();
}
