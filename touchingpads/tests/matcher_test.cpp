// Which pad made which note: the rules one by one, then every recording in tests/data.
#include "core/PadMatcher.h"
#include "tests/Check.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

using namespace touchingpads;

namespace {

constexpr int kNoPad = PadMatcher::kNoPad, kHardest = PadMatcher::kHardest;

int64_t ns(double ms) { return static_cast<int64_t>(std::llround(ms * 1e6)); }

/// A matcher with short words for events. Times in ms.
struct Player : PadMatcher {
    void pad(double ms, int pad, int type, int value)
    {
        onPad({ns(ms), static_cast<uint8_t>(pad), static_cast<uint8_t>(type), static_cast<uint16_t>(value)});
    }
    void press(double ms, int p, int value) { pad(ms, p, value > 200, value); }
    void release(double ms, int p) { pad(ms, p, 3, 0); }
    void pressure(double ms, int p, int value) { pad(ms, p, 4, value); }
    void on(double ms, int pitch, int velocity, int instance = 0, bool playing = false)
    {
        onNote({ns(ms), instance, true, static_cast<uint8_t>(pitch), static_cast<uint8_t>(velocity), playing});
    }
    void off(double ms, int pitch, int instance = 0)
    {
        onNote({ns(ms), instance, false, static_cast<uint8_t>(pitch), 0, false});
    }
    /// A press with its note 1 ms later; the pad stays held, the note goes on.
    void play(double ms, int p, int pitch, int instance = 0)
    {
        press(ms, p, 651);
        on(ms + 1, pitch, 78, instance);
    }
    /// One note of an arp: the pad it gets while it sounds.
    int tick(double ms, int pitch, bool playing = false)
    {
        on(ms, pitch, 50, 0, playing);
        const int pad = padFor(0, pitch);
        off(ms + 10, pitch);
        return pad;
    }
};

// -------------------------------------------------------------------------------- velocity map

void velocityMap()
{
    VelocityMap m;
    CHECK(m.trusted());
    CHECK(m.expected(3) == 5 && m.expected(651) == 78 && m.expected(4095) == 127);
    CHECK(std::abs(m.expected(1085) - 95) < 0.5);
    CHECK(m.expected(0) == 5 && m.expected(5000) == 127);

    m.learn(651, 82);  // 4 off: agrees
    m.learn(651, 90);
    m.learn(768, 100);
    m.learn(651, 78);  // not in a row
    m.learn(651, 90);
    m.learn(768, 100);
    CHECK(m.trusted() && m.expected(651) == 78);  // stray misses leave no trace
    m.learn(864, 105);
    CHECK(!m.trusted());
    CHECK(m.expected(651) == 90 && m.expected(768) == 100 && m.expected(864) == 105);
    for (int i = 0; i < 7; ++i)
        m.learn(768, 100);
    CHECK(!m.trusted());
    m.learn(768, 100);
    CHECK(m.trusted());

    // Another setting: it finds the new function from ordinary playing, whichever way it bends.
    for (const double power : {0.2, 0.5, 1.0, 2.0}) {
        const auto velocity = [&](int press) { return std::max(1, static_cast<int>(std::lround(127 * std::pow(press / 4095.0, power)))); };
        VelocityMap learned;
        unsigned random = 1;
        const auto nextPress = [&] {
            random = random * 1103515245 + 12345;
            return static_cast<int>(3 * std::pow(1300, (random >> 16 & 0x7FFF) / 32768.0));
        };
        int presses = 0;
        bool lost = false;
        while (!(lost && learned.trusted()) && presses < 1000) {
            const int press = nextPress();
            learned.learn(press, velocity(press));
            ++presses;
            lost |= !learned.trusted();
        }
        int close = 0;
        for (int i = 0; i < 1000; ++i) {
            const int press = nextPress();
            close += std::abs(learned.expected(press) - velocity(press)) <= 4;
        }
        printf("  velocity ~ press^%.1f: trusted again after %d presses, %d of 1000 expected within 4\n", power, presses, close);
        CHECK(presses < 100 && close > 800);
    }

    // Fixed velocity.
    VelocityMap fixed;
    for (int round = 0; round < 2; ++round)
        for (const int press : {5, 50, 500, 20, 200, 4000, 8, 80, 800})
            fixed.learn(press, 100);
    CHECK(fixed.trusted() && fixed.expected(5) == 100 && fixed.expected(4000) == 100);
}

// -------------------------------------------------------------------------------- rule 1: presses

void chords()
{
    {
        Player m;
        m.press(0, 10, 1085);
        m.on(0.8, 66, 95);
        m.press(12.0, 9, 1279);
        m.press(13.4, 8, 468);
        m.on(14.8, 65, 101);
        m.on(14.8, 64, 68);
        CHECK(m.padFor(0, 66) == 10 && m.padFor(0, 65) == 9 && m.padFor(0, 64) == 8);
        CHECK(m.padFor(0, 67) == kNoPad && m.padFor(1, 66) == kNoPad);  // not sounding
        m.off(20, 66);
        CHECK(m.padFor(0, 66) == kNoPad && m.padFor(0, 65) == 9);
    }
    {  // Harmonizer
        Player m;
        m.press(0, 4, 179);
        m.press(1.4, 5, 155);
        for (const int pitch : {92, 96, 99})
            m.on(1.5, pitch, 43);
        for (const int pitch : {93, 97, 100})
            m.on(4.4, pitch, 40);
        for (const int pitch : {92, 96, 99})
            CHECK(m.padFor(0, pitch) == 4);
        for (const int pitch : {93, 97, 100})
            CHECK(m.padFor(0, pitch) == 5);
    }
    {  // As good as equal (95 and 96 expected, velocity 96): the earlier one
        Player m;
        m.press(0, 3, 1085);
        m.press(1, 2, 1110);
        m.on(2, 75, 96);
        m.on(3, 74, 96);
        CHECK(m.padFor(0, 75) == 3 && m.padFor(0, 74) == 2);
    }
    {  // Too late for the press
        Player m;
        m.press(0, 3, 651);
        m.on(6.0, 75, 78);
        CHECK(m.padFor(0, 75) == 3);
        m.press(100, 2, 651);
        m.on(106.1, 74, 78, 0, true);
        CHECK(m.padFor(0, 74) == kNoPad);
    }
    {  // Maschine's velocity setting changes: after three single presses, order decides
        Player m;
        for (int i = 0; i < 3; ++i) {
            m.press(i * 100, 12, 651);
            m.on(i * 100 + 1, 60, 30);
            CHECK(m.padFor(0, 60) == 12);
            m.release(i * 100 + 50, 12);
            m.off(i * 100 + 51, 60);
        }
        m.press(400, 8, 651);
        m.press(401, 9, 164);
        m.on(402, 64, 35);  // the old function says pad 9
        m.on(403, 65, 10);
        CHECK(m.padFor(0, 64) == 8 && m.padFor(0, 65) == 9);
    }
}

void readLate()
{
    {  // pad 8's press is read after both notes; 64 had to go to pad 9 until then
        Player m;
        m.press(12.0, 9, 1279);
        m.on(14.8, 64, 68);
        m.on(14.8, 65, 101);
        m.press(13.4, 8, 468);
        CHECK(m.padFor(0, 65) == 9 && m.padFor(0, 64) == 8);
    }
    {  // alone, and with other events read in between
        Player m;
        m.on(2, 60, 78);
        CHECK(m.padFor(0, 60) == kNoPad && !m.owns(0));
        m.pressure(9, 3, 100);
        m.press(0, 12, 651);
        CHECK(m.padFor(0, 60) == 12 && m.owns(0) && m.value(3) == 100);
    }
    {  // stamped after the note: not its press, however early it is read
        Player m;
        m.press(2, 12, 651);
        m.on(1, 60, 78, 0, true);
        CHECK(m.padFor(0, 60) == kNoPad);
    }
    {  // stamped alike: the press was first
        Player m;
        m.on(1, 60, 78);
        m.press(1, 12, 651);
        CHECK(m.padFor(0, 60) == 12);
    }
    {  // what was learned from the wrong match is taken back: pad 9 still knows 65
        Player m;
        m.play(0, 9, 65);
        m.release(50, 9);
        m.off(51, 65);
        m.press(100, 9, 1279);
        m.on(102, 64, 68);
        m.press(101, 8, 468);
        m.on(103, 65, 101);
        m.off(110, 65);
        CHECK(m.tick(200, 65) == 9 && m.tick(300, 64) == 8);
    }
}

// -------------------------------------------------------------------------------- rules 2 to 4

void arp()
{
    {  // one pad, two octaves
        Player m;
        m.play(0, 12, 84);
        m.off(100, 84);
        CHECK(m.tick(125, 96) == 12 && m.tick(250, 84) == 12 && m.tick(375, 108) == 12);
        CHECK(m.tick(500, 72, true) == kNoPad);  // an arp only goes up
        CHECK(m.tick(625, 95, true) == kNoPad);
    }
    {  // pads join; 65 and 66 are known from the second cycle
        Player m;
        m.play(0, 8, 64);
        m.off(100, 64);
        m.press(130, 9, 300);
        m.press(150, 10, 300);
        CHECK(m.tick(250, 64) == 8);
        CHECK(m.tick(375, 65) == kHardest);
        CHECK(m.tick(500, 66) == kHardest);
        CHECK(m.tick(625, 64) == 8);
        CHECK(m.tick(750, 65) == 9);
        CHECK(m.tick(875, 66) == 10 && m.tick(1000, 64) == 8 && m.tick(1125, 65) == 9);
        CHECK(m.tick(1250, 78) == 10);
        // Both are kept after their release.
        m.release(1300, 10);
        m.press(1400, 10, 300);
        CHECK(m.tick(1500, 66) == 10);
    }
    {  // rising pitch goes with pad order, from the bottom row up, not with pad numbers
        Player m;
        m.play(0, 12, 60);
        m.off(100, 60);
        m.press(130, 1, 300);
        m.press(150, 14, 300);
        m.tick(250, 73);
        m.tick(375, 62);
        CHECK(m.tick(500, 62) == 14 && m.tick(625, 73) == 1);
    }
    {  // another pad joins or goes before the cycle is over: start again
        Player m;
        m.play(0, 8, 64);
        m.off(100, 64);
        m.press(130, 9, 300);
        CHECK(m.tick(250, 65, true) == kNoPad);
        m.press(300, 10, 300);
        CHECK(m.tick(375, 65, true) == kNoPad);
        CHECK(m.tick(500, 65, true) == kNoPad);  // repeats, but one pitch for two pads
        CHECK(m.tick(625, 66, true) == kNoPad);
        CHECK(m.tick(750, 65, true) == 9 && m.tick(875, 66, true) == 10);
    }
    {  // more pitches than unknown pads: no guess
        Player m;
        m.play(0, 8, 64);
        m.press(130, 9, 300);
        for (int cycle = 0; cycle < 3; ++cycle)
            for (int i = 0; i < 2; ++i)
                CHECK(m.tick(250 + 250 * cycle + 125 * i, 65 + i, true) == kNoPad);
    }
}

void keyboardModeChanges()
{
    {  // OCTAVE+: every pad moves
        Player m;
        m.play(0, 12, 60);
        m.play(20, 9, 65);
        m.release(50, 12);
        m.release(50, 9);
        m.off(51, 60);
        m.off(51, 65);
        m.play(100, 12, 72);
        CHECK(m.padFor(0, 72) == 12);
        m.press(130, 9, 300);
        CHECK(m.tick(200, 77) == 9);
        CHECK(m.tick(300, 65, true) == kNoPad);  // 77 is remembered, not 65
    }
    {  // another root or scale: the others are unknown again
        Player m;
        m.play(0, 12, 60);
        m.play(20, 9, 65);
        m.release(50, 12);
        m.release(50, 9);
        m.off(51, 60);
        m.off(51, 65);
        m.play(100, 12, 62);
        m.press(130, 9, 300);
        CHECK(m.tick(200, 65, true) == kNoPad);
        CHECK(m.tick(300, 67, true) == kNoPad);
        CHECK(m.tick(400, 62, true) == 12);
    }
    {  // an octave beyond the MIDI range leaves nothing to remember
        Player m;
        m.play(0, 12, 60);
        m.play(20, 3, 119);
        m.release(50, 3);
        m.off(51, 119);
        m.release(60, 12);
        m.off(61, 60);
        m.play(100, 12, 72);
        m.press(130, 3, 300);
        CHECK(m.tick(200, 119, true) == kNoPad && m.tick(300, 3, true) == kNoPad);
    }
    {  // a Harmonizer chord moves as a whole
        Player m;
        m.play(0, 9, 65);
        m.release(50, 9);
        m.off(51, 65);
        m.press(100, 12, 651);
        for (const int pitch : {60, 64, 67})
            m.on(101, pitch, 78);
        m.release(150, 12);
        for (const int pitch : {60, 64, 67})
            m.off(151, pitch);
        m.press(200, 12, 651);
        for (const int pitch : {72, 76, 79})
            m.on(201, pitch, 78);
        m.press(230, 9, 300);
        CHECK(m.tick(300, 77) == 9 && m.tick(400, 76) == 12 && m.tick(500, 64, true) == kNoPad);
    }
}

void otherNotes()
{
    {  // from a pattern, or anything else
        Player m;
        m.play(0, 12, 60);
        CHECK(m.tick(100, 50, true) == kNoPad);
        CHECK(m.tick(200, 50, false) == kHardest);
        CHECK(m.tick(300, 60, true) == 12);  // the same pitch as the pad: one note to the synth
        CHECK(m.padFor(0, 60) == 12);
    }
    {  // a pad pressed for something else, such as choosing a pattern
        Player m;
        m.press(0, 12, 651);
        m.pressure(25, 12, 900);
        for (int i = 0; i < 4; ++i)
            CHECK(!m.owns(i));
        CHECK(m.hardestHeld() == 12);
        CHECK(m.tick(100, 50) == kNoPad);
    }
    {  // a finger resting on a pad
        Player m;
        m.pressure(0, 12, 900);
        m.on(1, 60, 78);
        CHECK(m.hardestHeld() == kNoPad && !m.owns(0) && m.padFor(0, 60) == kNoPad && m.value(12) == 900);
    }
}

void instances()
{
    Player m;
    m.play(0, 3, 75, 1);
    CHECK(m.owns(1) && !m.owns(0) && m.padFor(1, 75) == 3 && m.padFor(0, 75) == kNoPad);
    m.on(100, 75, 50, 0);  // the other Sound's own note
    CHECK(m.padFor(0, 75) == kNoPad);
    m.on(110, 40, 50, 1);
    CHECK(m.padFor(1, 40) == kHardest);
    m.play(200, 12, 60, 1);
    m.release(300, 3);
    CHECK(m.owns(1));
    m.release(310, 12);
    CHECK(!m.owns(1) && m.padFor(1, 60) == 12 && m.value(12) == 0);  // it sounds until its note-off
    CHECK(m.padFor(1, 40) == kNoPad);

    // Now the pads play instance 0, with other notes. What they were in instance 1 does not count there,
    // and what still sounds in instance 1 does not follow them any more.
    m.play(400, 12, 48, 0);
    CHECK(m.owns(0) && !m.owns(1) && m.padFor(0, 48) == 12);
    CHECK(m.padFor(1, 60) == kNoPad && m.padFor(1, 40) == kNoPad);
    m.press(500, 3, 300);
    CHECK(m.tick(600, 75, true) == kNoPad);

    // A removed instance leaves nothing to the next one with its number.
    m.remove(0);
    CHECK(!m.owns(0) && m.padFor(0, 48) == kNoPad && m.tick(700, 48) == kNoPad);
    m.release(800, 12);
    m.press(900, 12, 300);
    m.play(920, 8, 64);
    CHECK(m.tick(1000, 48, true) == kNoPad);
    m.remove(0);
    m.pressure(1010, 8, 5);  // ... nor does it come back with a late event
    m.pressure(1005, 8, 4);
    CHECK(!m.owns(0) && m.padFor(0, 64) == kNoPad && m.value(8) == 5);
}

void values()
{
    Player m;
    CHECK(m.hardestHeld() == kNoPad && m.value(0) == 0);
    m.play(0, 12, 60);
    CHECK(m.hardestHeld() == 12 && m.value(12) == 0);  // 651 was the hit
    m.pressure(25, 12, 400);
    m.play(30, 9, 65);
    m.pressure(50, 9, 700);
    CHECK(m.value(12) == 400 && m.value(9) == 700 && m.hardestHeld() == 9);
    m.pressure(75, 12, 701);
    CHECK(m.hardestHeld() == 12);
    m.release(80, 12);
    CHECK(m.value(12) == 0 && m.hardestHeld() == 9);
    m.release(90, 9);
    CHECK(m.hardestHeld() == kNoPad);
}

void samePitchTwice()
{
    {  // two pads: the harder one, and the other one when that is released
        Player m;
        m.play(0, 12, 60);
        m.play(20, 9, 60);
        m.pressure(30, 12, 500);
        m.pressure(30, 9, 300);
        CHECK(m.padFor(0, 60) == 12);
        m.pressure(55, 9, 600);
        CHECK(m.padFor(0, 60) == 9);
        m.release(70, 9);
        CHECK(m.padFor(0, 60) == 12);
        m.off(71, 60);  // pad 9's, though pad 12's note is older
        CHECK(m.padFor(0, 60) == 12);
        m.release(90, 12);
        m.off(91, 60);
        CHECK(m.padFor(0, 60) == kNoPad);
    }
    {  // overlapping Harmonizer chords share 67; an arp plays it once for both
        Player m;
        m.press(0, 12, 651);
        m.on(1, 60, 78);
        m.on(1, 67, 78);
        m.press(20, 9, 651);
        m.on(21, 67, 78);
        m.on(21, 74, 78);
        m.pressure(30, 9, 300);
        CHECK(m.padFor(0, 67) == 9 && m.padFor(0, 60) == 12 && m.padFor(0, 74) == 9);
        m.off(40, 67);
        m.off(40, 67);
        CHECK(m.tick(50, 67) == 9);
        m.pressure(70, 12, 500);
        CHECK(m.tick(80, 67) == 12);
    }
    {  // a pattern note on the pitch of a held pad comes and goes
        Player m;
        m.on(0, 60, 90, 0, true);
        CHECK(m.padFor(0, 60) == kNoPad);
        m.play(10, 12, 60);
        CHECK(m.padFor(0, 60) == 12);
        m.off(50, 60);
        CHECK(m.padFor(0, 60) == 12);
        m.release(60, 12);
        m.off(61, 60);
        CHECK(m.padFor(0, 60) == kNoPad);
    }
    {  // note-offs that never come do not pile up
        Player m;
        for (int i = 0; i < 100'000; ++i)
            m.on(i, i % 128, 78);
        m.play(100'100, 12, 60);
        CHECK(m.padFor(0, 60) == 12);
    }
}

// -------------------------------------------------------------------------------- recordings

using Recording = std::vector<std::variant<PadEvent, HostNote>>;

/// PadTap's format: ms,kind,pad_or_pitch,type_or_offset,value, with # for comments.
Recording readRecording(const std::filesystem::path &path)
{
    Recording r;
    std::ifstream file(path);
    for (std::string line; std::getline(file, line);) {
        double ms = 0, value = 0;
        char kind[16] = {};
        int number = 0, type = 0;
        if (sscanf(line.c_str(), "%lf,%15[^,],%d,%d,%lf", &ms, kind, &number, &type, &value) != 5)
            continue;
        const std::string k = kind;
        if (k == "pad")
            r.push_back(PadEvent{ns(ms), static_cast<uint8_t>(number), static_cast<uint8_t>(type), static_cast<uint16_t>(value)});
        else if (k == "note_on" || k == "note_off")
            r.push_back(HostNote{ns(ms), 0, k == "note_on", static_cast<uint8_t>(number),
                                        static_cast<uint8_t>(std::lround(value * 127)), true});
    }
    return r;
}

int orderOf(int pad) { return (3 - pad / 4) * 4 + pad % 4; }
bool chromatic(int pad, int pitch) { return (pitch - 60 - orderOf(pad)) % 24 == 0; }

/// taps.csv was played in the chromatic scale and in natural minor.
bool inSomeScale(int pad, int pitch)
{
    constexpr int kMinor[] = {0, 2, 3, 5, 7, 8, 10};
    const int order = orderOf(pad);
    return (pitch - order) % 12 == 0 || (pitch - kMinor[order % 7]) % 12 == 0;
}

struct Score {
    int right = 0, wrong = 0, undecided = 0;
    int checked() const { return right + wrong + undecided; }
    void count(int got, int expected) { ++(got == expected ? right : got == kNoPad ? undecided : wrong); }
};

/// Every note shortly after a press whose pad plays it in chromatic order must get that pad, and so must the
/// other notes of its block and velocity (Harmonizer). Every other note is only counted: it may be the arp's.
/// With lateNs, pad events are read that much later than they were stamped. Further recordings only need to
/// be put into tests/data; they are expected to be chromatic, or at least partly.
void replay(const std::filesystem::path &path, int64_t lateNs, int atLeast)
{
    const Recording recording = readRecording(path);
    PadMatcher m;
    std::vector<PadEvent> presses, waiting;
    Score roots, others;
    int arpWithPad = 0, arpWrong = 0, arpWithout = 0;
    HostNote root{};
    int rootPad = kNoPad;
    struct Expected { HostNote note; int pad; };
    std::vector<Expected> open;  // notes whose presses may still be unread

    const auto judge = [&](int64_t now) {
        size_t i = 0;
        for (; i < open.size() && open[i].note.ns + lateNs <= now; ++i) {
            const auto &[note, pad] = open[i];
            const int got = m.padFor(0, note.pitch);
            if (pad != kNoPad) {
                (chromatic(pad, note.pitch) ? roots : others).count(got, pad);
                if (got != pad)
                    printf("  %.3f ms: note %d v%d got %d, not %d\n", static_cast<double>(note.ns) / 1e6, note.pitch, note.velocity, got, pad);
            } else if (got == kNoPad)
                ++arpWithout;
            else {
                ++arpWithPad;
                arpWrong += !inSomeScale(got, note.pitch);
            }
        }
        open.erase(open.begin(), open.begin() + static_cast<std::ptrdiff_t>(i));
    };
    const auto readPads = [&](int64_t now) {
        size_t i = 0;
        for (; i < waiting.size() && waiting[i].ns + lateNs <= now; ++i)
            m.onPad(waiting[i]);
        waiting.erase(waiting.begin(), waiting.begin() + static_cast<std::ptrdiff_t>(i));
    };

    for (const auto &event : recording) {
        const int64_t now = std::visit([](const auto &e) { return e.ns; }, event);
        readPads(now);
        judge(now);
        if (const auto *pad = std::get_if<PadEvent>(&event)) {
            waiting.push_back(*pad);
            readPads(now);
            if (pad->type < 2)
                presses.push_back(*pad);
            continue;
        }
        const HostNote &note = std::get<HostNote>(event);
        m.onNote(note);
        if (!note.on)
            continue;
        int pad = kNoPad;
        for (const PadEvent &p : presses)
            if (note.ns - p.ns <= PadMatcher::kPressWindowNs && chromatic(p.pad, note.pitch))
                pad = p.pad;
        if (pad != kNoPad) {
            root = note;
            rootPad = pad;
        } else if (rootPad != kNoPad && note.ns == root.ns && note.velocity == root.velocity)
            pad = rootPad;
        open.push_back({note, pad});
        judge(now);
    }
    readPads(INT64_MAX / 2);
    judge(INT64_MAX / 2);
    printf("  %s, pads read %.0f ms late: %d notes checked: %d right, %d wrong, %d undecided\n", path.filename().c_str(),
           static_cast<double>(lateNs) / 1e6, roots.checked(), roots.right, roots.wrong, roots.undecided);
    // Not proof for the other notes: in taps.csv, from 1567451 ms on, 7 notes 94 go to pad 10, which played 94
    // in the scale before; by their velocity they are the arpeggiated Harmonizer notes of pad 12.
    printf("    their Harmonizer notes: %d right, %d wrong, %d undecided; other notes: %d with a pad (%d of a pitch it cannot play), %d without\n",
           others.right, others.wrong, others.undecided, arpWithPad, arpWrong, arpWithout);
    CHECK(roots.right == roots.checked() && others.right == others.checked() && arpWrong == 0);
    CHECK(roots.checked() >= atLeast);
}

void recordings()
{
    int files = 0;
    for (const auto &entry : std::filesystem::directory_iterator(TEST_DATA)) {
        if (entry.path().extension() != ".csv")
            continue;
        ++files;
        const int atLeast = entry.path().filename() == "taps.csv" ? 70 : 1;
        for (const int64_t lateNs : {0, 3'000'000, 10'000'000})
            replay(entry.path(), lateNs, atLeast);
    }
    CHECK(files > 0);
}

} // namespace

int main()
{
    velocityMap();
    chords();
    readLate();
    arp();
    keyboardModeChanges();
    otherNotes();
    instances();
    values();
    samePitchTwice();
    recordings();
    printf("matcher_test: %d failed\n", checkFailures);
    return checkExit();
}
