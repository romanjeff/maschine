// Which pad made which note: the rules one by one, then every recording in tests/data.
#include "core/PadMatcher.h"
#include "tests/Check.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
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
    int tick(double ms, int pitch, bool playing = false, int velocity = 50)
    {
        on(ms, pitch, velocity, 0, playing);
        const int pad = padFor(0, pitch);
        off(ms + 10, pitch);
        return pad;
    }
};

/// Whether velocity still counts: of two presses, the later one fits the note. Needs pads 0 and 1.
bool trustsVelocity(Player m, double ms)
{
    m.press(ms, 0, 651);
    m.press(ms + 1, 1, 164);
    m.on(ms + 2, 20, 41);
    const int pad = m.padFor(0, 20);
    CHECK(pad == 0 || pad == 1);
    return pad == 1;
}

// -------------------------------------------------------------------------------- velocity map

void velocityMap()
{
    VelocityMap m;
    CHECK(m.trusted() && !m.flat());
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
    CHECK(m.expected(5) == 90 && m.expected(4000) == 105);  // nothing is left of the old map
    for (int i = 0; i < 15; ++i)
        m.learn(768, 100);
    CHECK(!m.trusted());
    m.learn(768, 100);
    CHECK(m.trusted());
    for (int i = 0; i < 3; ++i)
        m.learn(651, 78);  // the measured map again, but it has been dropped
    CHECK(!m.trusted());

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
        CHECK(!learned.flat());
    }

    // Fixed velocity.
    VelocityMap fixed;
    for (int round = 0; round < 3; ++round)
        for (const int press : {5, 50, 500, 20, 200, 4000, 8, 80, 800})
            fixed.learn(press, 100);
    CHECK(fixed.trusted() && fixed.expected(5) == 100 && fixed.expected(4000) == 100);
    CHECK(fixed.flat());
    for (int i = 0; i < 25; ++i)  // another one, and only hard presses
        fixed.learn(300 + 100 * i, 127);
    CHECK(fixed.trusted() && fixed.flat() && fixed.expected(5) == 127);
}

/// Trust was lost although the setting is the same: the map comes back as it was.
void falseAlarm()
{
    VelocityMap learned;  // not the measured one, to see that it is kept too
    const auto velocity = [](int press) { return static_cast<int>(std::lround(127 * std::sqrt(press / 4095.0))); };
    for (int i = 0; !(i > 10 && learned.trusted()); ++i)
        learned.learn(10 + i * 997 % 3000, velocity(10 + i * 997 % 3000));
    for (VelocityMap m : {VelocityMap(), learned}) {
        const VelocityMap before = m;
        const auto own = [&](int press) { return static_cast<int>(std::lround(before.expected(press))); };
        for (const int press : {100, 500, 900})
            m.learn(press, 1);
        CHECK(!m.trusted());
        m.learn(500, own(500));
        m.learn(900, own(900) - 2);  // not within 1: not in a row
        m.learn(100, own(100));
        m.learn(700, own(700));
        CHECK(!m.trusted());
        m.learn(2000, own(2000));
        CHECK(m.trusted());
        bool same = true;
        for (int press = 0; press < 4096; ++press)
            same &= m.expected(press) == before.expected(press);
        CHECK(same);
    }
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
    {  // Maschine's velocity setting changes: three single presses get no pad, then order decides
        Player m;
        for (int i = 0; i < 3; ++i) {
            m.press(i * 100, 12, 651);
            m.on(i * 100 + 1, 60, 30);
            CHECK(m.padFor(0, 60) == kNoPad);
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

/// Notes that are not the press's own, though they come right after it.
void notesBesidePresses()
{
    {  // the arp plays pad 9's note just when pad 10 joins
        Player m;
        m.play(0, 9, 65);
        m.off(100, 65);
        m.pressure(110, 9, 1700);
        m.press(124, 10, 300);
        CHECK(m.tick(126, 65, false, 110) == 9);
        CHECK(m.tick(250, 66, true, 60) == kNoPad && m.tick(375, 65, true, 110) == 9 && m.tick(500, 66, true, 60) == 10);
    }
    {  // another instance's pattern
        Player m;
        m.press(0, 9, 651);
        m.on(1, 50, 110, 1, true);
        m.on(2, 65, 78, 0, true);
        CHECK(m.padFor(1, 50) == kNoPad && !m.owns(1) && m.padFor(0, 65) == 9);
    }
    {  // 4 off is still taken, 5 is not
        Player m;
        m.press(0, 9, 651);
        m.on(1, 50, 83, 0, true);
        m.on(2, 65, 82, 0, true);
        CHECK(m.padFor(0, 50) == kNoPad && m.padFor(0, 65) == 9);
    }
    const int others[] = {10, 11, 4, 5, 6};
    {  // arp ticks beside five presses that get no note of their own
        Player m;
        m.play(0, 9, 65);
        m.off(50, 65);
        m.pressure(60, 9, 1700);
        for (int i = 0; i < 5; ++i) {
            m.press(100 + 20 * i, others[i], 300);
            CHECK(m.tick(102 + 20 * i, 65, false, 110) == 9);
        }
        CHECK(trustsVelocity(m, 300));
    }
    {  // another Sound's pattern beside five such presses
        Player m;
        m.play(0, 9, 65);
        for (int i = 0; i < 5; ++i) {
            m.press(100 + 20 * i, others[i], 300);
            m.on(102 + 20 * i, 36, 110, 1, true);
        }
        CHECK(trustsVelocity(m, 300));
    }
    {  // beside presses with a note of their own
        Player m;
        for (int i = 0; i < 5; ++i) {
            m.press(20 * i, others[i], 651);
            m.on(20 * i + 1, 36, 110, 0, true);
            m.on(20 * i + 2, 60 + i, 78, 0, true);
            CHECK(m.padFor(0, 60 + i) == others[i]);
        }
        CHECK(trustsVelocity(m, 300));
    }
    {  // several misfits beside one press are one miss
        Player m;
        m.press(0, 10, 300);
        for (int i = 1; i < 6; ++i)
            m.on(i, 36 + i, 110, 0, true);
        CHECK(trustsVelocity(m, 300));
    }
    {  // another velocity setting: noticed, whether the pads are known or new, and beside a pattern
        for (const bool known : {false, true}) {
            Player m;
            if (known) {
                m.play(0, 12, 60);
                m.release(50, 12);
                m.off(51, 60);
            }
            for (int i = 0; i < 3; ++i) {
                CHECK(trustsVelocity(m, 190 + 100 * i));
                m.press(100 + 100 * i, 12, 651);
                m.on(101 + 100 * i, 60, 30);
                m.on(150 + 100 * i, 36, 110, 1, true);
                m.release(160 + 100 * i, 12);
                m.off(161 + 100 * i, 60);
            }
            CHECK(!trustsVelocity(m, 500));
        }
    }
}

/// One press in one Sound, then Fixed Velocity is switched on and another Sound is played.
void settingChangesInAnotherSound()
{
    Player m;
    m.play(0, 12, 60);
    m.release(50, 12);
    m.off(51, 60);
    unsigned random = 1;
    int without = 0, last = 0;
    for (int i = 1; i <= 200; ++i) {
        random = random * 1103515245 + 12345;
        const double ms = i * 100;
        m.press(ms, 9, static_cast<int>(30 * std::pow(50, (random >> 16 & 0x7FFF) / 32768.0)));  // 30 to 1500
        m.on(ms + 1, 65, 127, 1);
        if (m.padFor(1, 65) != 9) {
            ++without;
            last = i;
        }
        m.release(ms + 50, 9);
        m.off(ms + 51, 65, 1);
    }
    printf("  Fixed Velocity in another Sound: %d of 200 presses without a pad, the last one is no. %d\n", without, last);
    CHECK(without <= 40);
}

/// A pattern is chosen with the pads while another Sound's pattern plays: presses without notes, and now and
/// then a note right after one, which looks like a press's note with a wrong velocity.
void choosingPatterns()
{
    int lost = 0, back = 0, memory = 0;
    for (unsigned seed = 1; seed <= 200; ++seed) {
        unsigned random = seed;
        const auto next = [&](int below) {
            random = random * 1103515245 + 12345;
            return static_cast<int>((random >> 16 & 0x7FFF) * static_cast<unsigned>(below) / 32768);
        };
        Player m;
        m.play(0, 8, 64);
        m.play(20, 9, 65);
        m.release(50, 8);
        m.release(50, 9);
        m.off(51, 64);
        m.off(51, 65);
        int step = 1;  // the pattern's, 125 ms each
        const auto patternUntil = [&](double ms) {
            for (; step * 125 < ms; ++step) {
                m.on(step * 125, 36, 100, 1, true);
                m.off(step * 125 + 60, 36, 1);
            }
        };
        double ms = 200;
        for (int i = 0; i < 100; ++i, ms += 300 + next(250)) {
            patternUntil(ms);
            m.press(ms, next(4), 100 + next(1000));  // the top row
            patternUntil(ms + 100);
            m.release(ms + 100, 0);
            for (int p = 1; p < 4; ++p)
                m.release(ms + 100, p);
        }
        lost += !trustsVelocity(m, ms);
        for (int i = 0; i < 3; ++i) {
            m.play(ms + 100 * i, 12, 60);
            CHECK(m.padFor(0, 60) == 12);
            m.release(ms + 100 * i + 50, 12);
            m.off(ms + 100 * i + 51, 60);
        }
        back += trustsVelocity(m, ms + 400);
        // What the pads played is still known: 9 joins an arp on 8.
        m.play(ms + 500, 8, 64);
        m.press(ms + 600, 9, 300);
        memory += m.tick(ms + 700, 65, true) == 9;
    }
    printf("  choosing patterns: velocity map lost in %d of 200 runs; back after 3 presses in %d, notes known in %d\n", lost, back, memory);
    CHECK(lost > 100 && back == 200 && memory == 200);
}

/// Fixed Velocity after other settings: still no velocity can show a pad.
void settingsInARow()
{
    const auto root = [](int press) { return static_cast<int>(std::lround(127 * std::sqrt(press / 4095.0))); };
    for (const bool fixedFirst : {true, false})
        for (const int softest : {300, 30}) {
            int taken = 0;
            for (unsigned seed = 1; seed <= 200; ++seed) {
                unsigned random = seed;
                Player m;
                double ms = 0;
                const int fixed = fixedFirst ? 127 : 100;
                for (int i = 0; i < 160; ++i) {
                    random = random * 1103515245 + 12345;
                    const int press = static_cast<int>(softest * std::pow(3000.0 / softest, (random >> 16 & 0x7FFF) / 32768.0));
                    m.press(ms += 100, 12, press);
                    m.on(ms + 1, 84, i >= 80 ? fixed : fixedFirst ? 100 : root(press));
                    if (i == 159)
                        break;
                    m.release(ms + 50, 12);
                    m.off(ms + 51, 84);
                }
                m.off(ms + 10, 84);
                for (int i = 1; i < 4; ++i) {
                    m.tick(ms + 100 * i, 84, true, fixed);
                    taken += m.tick(ms + 100 * i + 50, 36, true, fixed) != kNoPad;
                }
            }
            printf("  %s, presses from %d: the pattern took the pad %d times in 200 runs\n",
                   fixedFirst ? "Fixed 100, then Fixed 127" : "press^0.5, then Fixed 100", softest, taken);
            CHECK(taken == 0);
        }
}

/// Pads hit equally hard, all in one block: one note for each press.
void equalVelocities()
{
    {
        Player m;
        m.press(0, 9, 1279);
        m.press(1, 8, 1279);
        m.on(2, 65, 101);
        m.on(2, 64, 101);
        CHECK(m.padFor(0, 65) == 9 && m.padFor(0, 64) == 8);
    }
    {  // and asked after every note: the answer changes once the block is complete
        Player m;
        m.press(0, 10, 640);
        m.press(1, 4, 660);
        m.press(2, 12, 651);
        m.on(3, 66, 78);
        CHECK(m.padFor(0, 66) == 10);
        m.on(3, 60, 78);
        m.on(3, 68, 78);
        CHECK(m.padFor(0, 60) == 12 && m.padFor(0, 66) == 10 && m.padFor(0, 68) == 4);
    }
    for (const int size : {2, 3}) {  // Fixed Velocity, not learned yet
        Player m;
        const int pads[] = {9, 12, 4}, pitches[] = {65, 60, 68};
        for (int i = 0; i < 3; ++i) {
            m.press(100 * i, 3, 100);
            m.on(100 * i + 1, 75, 127);
            m.release(100 * i + 50, 3);
            m.off(100 * i + 51, 75);
        }
        for (int i = 0; i < size; ++i)
            m.press(400 + i, pads[i], 100 + 300 * i);
        for (int i = size - 1; i >= 0; --i)
            m.on(403, pitches[i], 127);
        for (int i = 0; i < size; ++i)
            CHECK(m.padFor(0, pitches[i]) == pads[i]);
    }
    {  // a Harmonizer chord from one pad
        Player m;
        m.press(0, 12, 651);
        for (const int pitch : {60, 64, 67})
            m.on(1, pitch, 78);
        CHECK(m.padFor(0, 60) == 12 && m.padFor(0, 64) == 12 && m.padFor(0, 67) == 12);
    }
    {  // almost equal presses (42.8 and 39.8 expected), each with a Harmonizer chord of two
        Player m;
        m.press(0, 4, 179);
        m.press(1.4, 5, 155);
        m.on(1.5, 92, 43);
        m.on(1.5, 96, 43);
        m.on(4.4, 93, 40);
        m.on(4.4, 97, 40);
        CHECK(m.padFor(0, 92) == 4 && m.padFor(0, 96) == 4 && m.padFor(0, 93) == 5 && m.padFor(0, 97) == 5);
    }
    {  // 2 apart (78 and 80): not paired
        Player m;
        m.press(0, 9, 651);
        m.press(1, 8, 690);
        m.on(2, 65, 78);
        m.on(2, 64, 78);
        CHECK(m.padFor(0, 65) == 9 && m.padFor(0, 64) == 9);
    }
    {  // a press that does not fit is not counted
        Player m;
        m.press(0, 12, 651);
        m.press(1, 9, 100);
        m.on(2, 60, 78);
        m.on(2, 67, 78);
        CHECK(m.padFor(0, 60) == 12 && m.padFor(0, 67) == 12);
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

/// As recorded at 1439570 ms: the scale has changed, but pad 12 plays the same note in both scales.
void outdatedMemory()
{
    Player m;
    m.play(0, 4, 92);
    m.release(50, 4);
    m.off(51, 92);
    m.play(100, 12, 84);
    m.off(120, 84);
    m.press(140, 4, 300);
    Player other = m;
    CHECK(m.tick(225, 98, true) == kNoPad);
    CHECK(m.tick(350, 84, true) == 12);
    CHECK(m.tick(475, 98, true) == 4 && m.tick(600, 84, true) == 12 && m.tick(725, 98, true) == 4);
    CHECK(m.tick(850, 92, true) == kNoPad);  // replaced

    // Once its old note sounds, also octaves up, the pad is known, and a strange note is strange.
    CHECK(other.tick(225, 104, true) == 4);
    for (int i = 0; i < 3; ++i)
        CHECK(other.tick(350 + 125 * i, 98, true) == kNoPad);
    CHECK(other.tick(850, 92, true) == 4);
}

/// As recorded at 1567451 ms: pad 12 plays an arpeggiated Harmonizer chord, whose added notes keep the
/// velocity of its press. One of them is what pad 10 played in an earlier scale.
void contradictedByVelocity()
{
    Player m;
    m.play(0, 10, 94);
    m.release(50, 10);
    m.off(51, 94);
    m.press(100, 12, 1172);
    m.on(102, 84, 98);
    m.off(120, 84);
    m.pressure(125, 12, 3700);
    for (int cycle = 0; cycle < 3; ++cycle) {  // nothing but their velocity says whose they are
        for (int i = 0; i < 3; ++i)
            CHECK(m.tick(200 + 100 * cycle + 25 * i, (const int[]){92, 94, 99}[i], true, 98) == (cycle == 0 ? kNoPad : 12));
        CHECK(m.tick(275 + 100 * cycle, 84, true, 126) == 12);  // only this shows that an arp runs
    }
    m.press(600, 10, 418);
    CHECK(m.tick(610, 94, true, 98) == 10);  // no pressure yet, so nothing to compare with
    m.pressure(625, 10, 3250);
    m.pressure(650, 10, 3300);
    CHECK(m.tick(700, 94, true, 98) == 12 && m.tick(800, 94, false, 98) == 12);
    CHECK(m.tick(850, 94, true, 110) == kNoPad && m.tick(860, 94, false, 110) == kNoPad);  // nobody's
    CHECK(m.tick(900, 94, true, 126) == 10);  // an arp's note has the velocity of the pressure
    CHECK(m.tick(1000, 94, true, 64) == 10);  // or of the press
    CHECK(m.tick(1100, 84, true, 126) == 12);
    CHECK(m.tick(1200, 50, true, 98) == kNoPad);  // a pattern note that happens to have pad 12's velocity

    // As recorded at 1548663 ms: the pressure has just changed, and the arp still used the one before.
    m.pressure(1275, 12, 1541);
    m.pressure(1299.9, 12, 1824);
    CHECK(m.tick(1300, 84, true, 107) == 12);
    m.pressure(1325, 12, 2134);
    CHECK(m.tick(1330, 84, true, 107) == kNoPad);
}

/// Pads 12 (plays 84) and 10 (plays 90) are held, with steady pressures.
/// With an arp, both notes have sounded again.
Player twoPads(int pressure12, int pressure10, bool arp = true)
{
    Player m;
    m.play(0, 12, 84);
    m.play(10, 10, 90);
    m.off(20, 84);
    m.off(20, 90);
    for (const double ms : {30.0, 55.0}) {
        m.pressure(ms, 12, pressure12);
        m.pressure(ms, 10, pressure10);
    }
    if (arp) {
        const VelocityMap map;
        CHECK(m.tick(60, 84, true, static_cast<int>(std::lround(map.expected(pressure12)))) == 12);
        CHECK(m.tick(75, 90, true, static_cast<int>(std::lround(map.expected(pressure10)))) == 10);
    }
    return m;
}

/// Notes that no pad remembers, or the wrong one, go to the pad whose pressure they show.
void recognisedByPressure()
{
    {  // from the second time on
        Player m = twoPads(1172, 2766);  // 98 and 123
        CHECK(m.tick(100, 70, true, 98) == kNoPad);
        CHECK(m.tick(200, 70, true, 99) == 12 && m.tick(300, 70, true, 97) == 12);
        CHECK(m.tick(400, 71, true, 123) == kNoPad && m.tick(500, 71, true, 123) == 10);
        // Nothing is remembered: 3 off would do for rule 2, but not here.
        CHECK(m.tick(600, 70, true, 101) == kNoPad && m.tick(700, 70, true, 98) == 12);
        // A known pitch with the other pad's pressure is the other pad's, at once.
        CHECK(m.tick(800, 90, true, 98) == 12 && m.tick(900, 90, true, 123) == 10);
    }
    {  // a pattern note that fits once, with other velocities otherwise
        Player m = twoPads(1172, 2766);
        for (const int velocity : {98, 110, 60, 90})
            CHECK(m.tick(100 + velocity, 50, true, velocity) == kNoPad);
    }
    {  // another pad each time
        Player m = twoPads(1172, 2766);
        for (int i = 0; i < 4; ++i)
            CHECK(m.tick(100 + 100 * i, 70, true, i % 2 ? 98 : 123) == kNoPad);
    }
    for (const int other : {1172, 1260, 1330}) {  // similar pressures: 98, 100 and 102
        Player m = twoPads(1172, other);
        for (int i = 0; i < 3; ++i)
            CHECK(m.tick(100 + 100 * i, 70, true, 98) == kNoPad);
    }
    {  // the pressure before the last one counts too
        Player m = twoPads(1172, 2766);
        m.pressure(80, 12, 1858);
        CHECK(m.tick(100, 70, true, 98) == kNoPad && m.tick(200, 70, true, 113) == 12);
        m.pressure(250, 12, 1858);
        CHECK(m.tick(300, 70, true, 98) == kNoPad);
    }
    {  // a new press starts again
        Player m = twoPads(1172, 2766);
        m.tick(100, 70, true, 98);
        m.release(150, 12);
        m.play(160, 12, 84);
        m.off(165, 84);
        m.pressure(170, 12, 1172);
        m.pressure(195, 12, 1172);
        CHECK(m.tick(200, 70, true, 98) == kNoPad && m.tick(250, 70, true, 98) == kNoPad);
        CHECK(m.tick(275, 84, true, 98) == 12 && m.tick(300, 70, true, 98) == 12);
    }
    {  // without an arp: a pattern that happens to have the velocity of a press, or of the pressure
        Player m = twoPads(1172, 2766, false);
        for (int i = 0; i < 4; ++i) {
            CHECK(m.tick(100 + 100 * i, 36, true, 78) == kNoPad);
            CHECK(m.tick(130 + 100 * i, 38, true, 98) == kNoPad);
            CHECK(m.tick(160 + 100 * i, 90, true, 98) == kNoPad);  // nor does rule 2 give pad 10's note away
        }
        CHECK(m.tick(600, 84, true, 98) == 12 && m.tick(700, 38, true, 98) == 12);  // what was seen before counts
    }
    {  // the arp has stopped; a pattern plays the same velocity
        Player m = twoPads(1172, 2766);
        CHECK(m.tick(1000, 84, true, 98) == 12);
        CHECK(m.tick(1200, 36, true, 98) == kNoPad && m.tick(2990, 36, true, 98) == 12);
        CHECK(m.tick(3010, 36, true, 98) == kNoPad && m.tick(3020, 90, true, 98) == kNoPad);
        CHECK(m.tick(3100, 96, true, 98) == 12 && m.tick(3200, 36, true, 98) == 12);  // an octave up counts too
    }
    for (const int press : {1172, 4095}) {  // the same with one pad, also hit as hard as possible
        Player m;
        const int velocity = press == 4095 ? 127 : 98;
        m.press(0, 12, press);
        m.on(1, 84, velocity);
        for (int i = 1; i < 5; ++i)
            m.pressure(25 * i, 12, 4095);
        for (int i = 0; i < 4; ++i)
            CHECK(m.tick(200 + 100 * i, 36, true, velocity) == kNoPad && m.tick(250 + 100 * i, 38, true, 127) == kNoPad);
    }
    {  // Fixed Velocity, learned: every note has the velocity of every pad
        Player m;
        double ms = 0;
        for (int round = 0; round < 2; ++round)
            for (const int press : {5, 50, 500, 20, 200, 4000, 8, 80, 800}) {
                m.press(ms += 100, 12, press);
                m.on(ms + 1, 84, 100);
                m.release(ms + 50, 12);
                m.off(ms + 51, 84);
            }
        m.press(ms += 100, 12, 651);
        m.on(ms + 1, 84, 100);
        m.off(ms + 10, 84);
        CHECK(m.tick(ms + 20, 84, true, 100) == 12);
        for (int i = 1; i < 4; ++i)
            CHECK(m.tick(ms + 100 * i, 36, true, 100) == kNoPad);
    }
    {  // stronger than the arp's cycle, which would give 91 to pad 9, the only unknown one
        Player m = twoPads(1172, 2766);
        m.press(60, 9, 300);
        m.pressure(70, 9, 357);
        m.pressure(95, 9, 357);
        CHECK(m.tick(100, 91, true, 98) == kNoPad && m.tick(200, 91, true, 98) == 12);
        CHECK(m.tick(300, 91, true, 110) == kNoPad);
    }
}

/// Rule 3 gives no pad a note whose velocity it cannot have made.
void cycleAgainstVelocity()
{
    {  // a pattern beside pad 9, which is unknown
        Player m = twoPads(1172, 2766);
        m.press(80, 9, 300);
        m.pressure(90, 9, 357);
        m.pressure(115, 9, 357);
        for (int i = 0; i < 4; ++i)
            CHECK(m.tick(200 + 100 * i, 36, true, 110) == kNoPad);
    }
    for (const bool fits : {false, true}) {  // pads 8 (60) and 9 (113) are unknown
        Player m = twoPads(1172, 2766);
        m.press(80, 8, 300);
        m.press(90, 9, 300);
        for (const double ms : {100.0, 125.0}) {
            m.pressure(ms, 8, 357);
            m.pressure(ms, 9, 1858);
        }
        const int lower = fits ? 60 : 113, upper = fits ? 111 : 62;
        CHECK(m.tick(200, 64, true, lower) == kNoPad && m.tick(300, 65, true, upper) == kNoPad);
        CHECK(m.tick(400, 64, true, lower) == (fits ? 8 : kNoPad) && m.tick(500, 65, true, upper) == (fits ? 9 : kNoPad));
    }
    {  // a remembered pitch that cannot be the pad's does not make the memory valid
        Player m;
        m.play(0, 10, 94);
        m.release(50, 10);
        m.off(51, 94);
        m.press(100, 12, 1172);
        m.on(101, 84, 98);
        m.press(120, 10, 418);
        for (const double ms : {130.0, 155.0}) {
            m.pressure(ms, 12, 1858);
            m.pressure(ms, 10, 3300);
        }
        CHECK(m.tick(200, 94, true, 98) == kNoPad);
        CHECK(m.tick(300, 97, true, 126) == kNoPad && m.tick(400, 97, true, 126) == 10);
        CHECK(m.tick(500, 97, true, 122) == 10);  // remembered now
    }
}

/// The pad queue was full, so a release may be lost.
void lostRelease()
{
    Player m;
    m.play(0, 12, 60);
    m.pressure(20, 12, 400);
    m.releaseAll(ns(30));
    CHECK(m.hardestHeld() == kNoPad && !m.owns(0) && m.value(12) == 0 && m.tick(40, 50) == kNoPad);
    m.play(50, 12, 60);
    CHECK(m.hardestHeld() == 12 && m.owns(0));
}

/// What each note got at its start, once nothing can change it any more.
void decided()
{
    Player m;
    m.on(2, 60, 78);
    m.off(3, 60);  // over before its press is read
    m.press(1, 12, 651);
    CHECK(m.takeDecided(ns(21)).empty());
    m.on(10, 50, 78);
    m.off(11, 50);
    std::vector<PadMatcher::Decided> got = m.takeDecided(ns(23));
    CHECK(got.size() == 1 && got[0].note.pitch == 60 && got[0].pad == 12);
    got = m.takeDecided(INT64_MAX);
    CHECK(got.size() == 1 && got[0].note.pitch == 50 && got[0].pad == kHardest);
    CHECK(m.takeDecided(INT64_MAX).empty() && m.owns(0) && m.hardestHeld() == 12);
    m.release(30, 12);
    CHECK(!m.owns(0));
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
        CHECK(m.tick(80, 67, false, 70) == 12);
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
Recording readRecording(const std::filesystem::path &path, bool playing)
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
                                        static_cast<uint8_t>(std::lround(value * 127)), playing});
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

/// Part of taps.csv is an arpeggiated Harmonizer chord. Its added notes keep the velocity of the press.
bool addedByHarmonizer(int pad, int pitch, int velocity, int pressValue)
{
    static const VelocityMap measured;
    const int distance = (pitch - orderOf(pad)) % 12;
    return (distance == 8 || distance == 10 || distance == 3) && std::abs(measured.expected(pressValue) - velocity) <= 1;
}

struct Score {
    int right = 0, wrong = 0, undecided = 0;
    int checked() const { return right + wrong + undecided; }
    void count(int got, int expected) { ++(got == expected ? right : got < 0 ? undecided : wrong); }
};

/// Every note shortly after a press whose pad plays it in chromatic order must get that pad, and so must the
/// other notes of its block and velocity (Harmonizer). Every other note is only counted: it may be the arp's.
/// With lateNs, pad events are read that much later than they were stamped. Further recordings only need to
/// be put into tests/data; they are expected to be chromatic, or at least partly.
struct Minimum {
    int checked, arpRight, othersWithPad;
};
void replay(const std::filesystem::path &path, int64_t lateNs, bool playing, Minimum atLeast)
{
    const Recording recording = readRecording(path, playing);
    PadMatcher m;
    std::vector<PadEvent> presses, waiting;
    Score roots, others, arp;
    int arpWithPad = 0, arpWrong = 0, arpWithout = 0, plausible = 0, hardest = 0;
    std::set<int> held;
    std::array<std::set<int>, kPads> playedBy;  // the notes near each held pad's own press
    bool owned = false;                         // one of them has come since a pad was first held
    HostNote root{};
    int rootPad = kNoPad;
    struct Expected { HostNote note; int pad, arpPad; bool owned; };
    std::vector<Expected> open;  // notes whose presses may still be unread

    const auto judge = [&](int64_t now) {
        size_t i = 0;
        for (; i < open.size() && open[i].note.ns + lateNs < now; ++i) {  // the whole block is in
            const auto &[note, pad, arpPad, wasOwned] = open[i];
            const int got = m.padFor(0, note.pitch);
            if (arpPad != kNoPad)
                arp.count(got, arpPad);
            hardest += got == kHardest;
            CHECK(got != kHardest || (wasOwned && !playing));
            if (pad != kNoPad) {
                (chromatic(pad, note.pitch) ? roots : others).count(got, pad);
                if (got != pad)
                    printf("  %.3f ms: note %d v%d got %d, not %d\n", static_cast<double>(note.ns) / 1e6, note.pitch, note.velocity, got, pad);
            } else if (got < 0)
                ++arpWithout;
            else {
                ++arpWithPad;
                int press = 0;
                for (const PadEvent &p : presses)
                    if (p.pad == got && p.ns <= note.ns)
                        press = p.value;
                if (!inSomeScale(got, note.pitch))
                    ++(addedByHarmonizer(got, note.pitch, note.velocity, press) ? plausible : arpWrong);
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
            if (pad->type < 2) {
                presses.push_back(*pad);
                held.insert(pad->pad);
                playedBy[pad->pad].clear();
            } else if (pad->type < 4) {
                held.erase(pad->pad);
                playedBy[pad->pad].clear();
                owned &= !held.empty();
            }
            continue;
        }
        const HostNote &note = std::get<HostNote>(event);
        m.onNote(note);
        if (!note.on)
            continue;
        int pad = kNoPad;
        for (const PadEvent &p : presses)
            if (note.ns - p.ns <= PressMatcher::kWindowNs && chromatic(p.pad, note.pitch))
                pad = p.pad;
        if (pad != kNoPad) {
            root = note;
            rootPad = pad;
        } else if (rootPad != kNoPad && note.ns == root.ns && note.velocity == root.velocity)
            pad = rootPad;
        // Whose note it is for certain, by pitch alone: near a press, that pad's; later, that of the only pad
        // that has played it since its press.
        int arpPad = kNoPad;
        std::set<int> near;
        for (const PadEvent &p : presses)
            if (note.ns - p.ns <= PressMatcher::kWindowNs)
                near.insert(p.pad);
        if (pad != kNoPad || near.size() == 1) {
            playedBy[pad != kNoPad ? pad : *near.begin()].insert(note.pitch);
            owned = true;
        } else if (near.empty() && std::count_if(held.begin(), held.end(), [&](int p) { return playedBy[p].contains(note.pitch); }) == 1)
            arpPad = *std::find_if(held.begin(), held.end(), [&](int p) { return playedBy[p].contains(note.pitch); });
        open.push_back({note, pad, arpPad, owned && !held.empty()});
    }
    readPads(INT64_MAX / 2);
    judge(INT64_MAX / 2);
    printf("  %s, %s, pads read %.0f ms late: %d notes checked: %d right, %d wrong, %d undecided\n", path.filename().c_str(),
           playing ? "playing" : "stopped", static_cast<double>(lateNs) / 1e6, roots.checked(), roots.right, roots.wrong, roots.undecided);
    printf("    their Harmonizer notes: %d right, %d wrong, %d undecided\n", others.right, others.wrong, others.undecided);
    printf("    arp notes whose pad is certain by pitch: %d right, %d wrong, %d undecided\n", arp.right, arp.wrong, arp.undecided);
    printf("    all notes not near a press: %d with a pad, %d without (%d of these follow the hardest)\n", arpWithPad, arpWithout, hardest);
    printf("    of those with a pad: %d of a pitch it cannot play; %d arpeggiated Harmonizer notes are only plausible,\n"
           "    by the velocity map that the matcher itself uses\n", arpWrong, plausible);
    CHECK(roots.right == roots.checked() && others.right == others.checked() && arpWrong == 0 && arp.wrong == 0);
    CHECK(roots.checked() >= atLeast.checked && arp.right >= atLeast.arpRight && arpWithPad >= atLeast.othersWithPad);
}

void recordings()
{
    int files = 0;
    for (const auto &entry : std::filesystem::directory_iterator(TEST_DATA)) {
        if (entry.path().extension() != ".csv")
            continue;
        ++files;
        const Minimum atLeast = entry.path().filename() == "taps.csv" ? Minimum{70, 230, 450} : Minimum{1, 0, 0};
        for (const int64_t lateNs : {0, 3'000'000, 10'000'000})
            replay(entry.path(), lateNs, true, atLeast);
        replay(entry.path(), 0, false, atLeast);
    }
    CHECK(files > 0);
}

} // namespace

int main()
{
    velocityMap();
    falseAlarm();
    chords();
    notesBesidePresses();
    settingChangesInAnotherSound();
    choosingPatterns();
    settingsInARow();
    equalVelocities();
    readLate();
    arp();
    outdatedMemory();
    contradictedByVelocity();
    recognisedByPressure();
    cycleAgainstVelocity();
    lostRelease();
    decided();
    keyboardModeChanges();
    otherNotes();
    instances();
    values();
    samePitchTwice();
    recordings();
    printf("matcher_test: %d failed\n", checkFailures);
    return checkExit();
}
