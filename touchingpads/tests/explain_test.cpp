// What the log says about notes without a partner, about pads, and the counters, with a clock of the test's own.
#include "io/Log.h"
#include "io/NoteLog.h"
#include "io/SpinGuard.h"
#include "io/Stats.h"
#include "tests/Check.h"
#include "tests/LogFolder.h"

#include <vector>

using namespace touchingpads;

namespace {

constexpr int64_t kMs = 1'000'000;

HostNote host(int64_t ms, int instance, int pitch, int velocity)
{
    return {ms * kMs, instance, true, static_cast<uint8_t>(pitch), static_cast<uint8_t>(velocity), false};
}
OutNote out(int64_t ms, int port, int channel, int pitch, int velocity)
{
    return {ms * kMs, port, static_cast<uint8_t>(channel), true, static_cast<uint8_t>(pitch), static_cast<uint8_t>(velocity)};
}

void unmatchedNotes()
{
    const LogFolder logs;
    logs.use();
    static Log log;
    log.start();
    NoteLog notes(log);
    const HostNote late = host(10'000, 3, 60, 100), lonely = host(20'000, 1, 61, 50);
    notes.onHostNote(late);
    notes.unmatched({late}, {}, 10'041 * kMs, false);  // its note out comes after 45 ms: too late to match, but told
    notes.onOutNote(out(10'045, 0, 7, 60, 100));
    notes.onOutNote(out(10'045, 0, 7, 64, 90));
    notes.unmatched({}, {out(10'045, 0, 7, 64, 90)}, 10'100 * kMs, false);
    log.stop();
    CHECK(logs.count("unmatched") == 0);
    log.start();
    notes.unmatched({}, {}, 10'300 * kMs, false);
    notes.onHostNote(lonely);
    notes.unmatched({lonely}, {}, 20'300 * kMs, false);
    log.stop();
    CHECK(logs.count("unmatched: instance 3 got pitch 60 v100; nearest note out: pitch 60 v100 on port 0 ch 8, 45.00 ms after\n") == 1);
    CHECK(logs.count("unmatched: pitch 64 v90 went out on port 0 ch 8; nearest note in: pitch 60 v100 of instance 3, 45.00 ms before\n") == 1);
    CHECK(logs.count("unmatched: instance 1 got pitch 61 v50; nearest note out: none\n") == 1);

    // Twenty of each side, however many there are of the other.
    log.start();
    for (int i = 0; i < 100; ++i)
        notes.unmatched({}, {out(30'000 + i, 1, 1, 36, 90)}, 31'000 * kMs, false);
    log.stop();
    CHECK(logs.count(" went out on port") == NoteLog::kMaxUnmatched);
    log.start();
    for (int i = 0; i < 100; ++i)
        notes.unmatched({host(40'000 + i, 0, 36, 90)}, {}, 41'000 * kMs, false);
    log.stop();
    CHECK(logs.count(" got pitch ") == NoteLog::kMaxUnmatched);
}

void pressOfANote()
{
    const LogFolder logs;
    logs.use();
    static Log log;
    log.start();
    NoteLog notes(log);
    const auto expected = [](int value) { return value / 10.0; };
    notes.decided({{host(900, 0, 59, 70), PadMatcher::kNoPad}}, expected, 1000 * kMs, false);
    notes.onPad({1000 * kMs, 8, 1, 700});
    notes.onPad({1001 * kMs, 8, 4, 4000});  // a pressure is no press
    notes.onPad({1010 * kMs, 9, 0, 300});
    notes.decided({{host(1002, 0, 60, 71), 8}}, expected, 1030 * kMs, false);
    notes.decided({{host(1009, 0, 61, 30), PadMatcher::kHardest}}, expected, 1030 * kMs, false);  // the clock of the notes is behind
    for (int i = 0; i < 100; ++i)
        notes.decided({{host(1100, 0, 62, 30), 9}}, expected, 1130 * kMs, false);
    log.stop();
    CHECK(logs.count("note 59 of instance 0, v70, belongs to pad none; nearest press: none\n") == 1);
    CHECK(logs.count("note 60 of instance 0, v71, belongs to pad 8; nearest press: pad 8, 2.00 ms before, value 700, for which v70 is expected\n") == 1);
    CHECK(logs.count("note 61 of instance 0, v30, belongs to pad hardest; nearest press: pad 9, 1.00 ms after, value 300, for which v30 is expected\n") == 1);
    CHECK(logs.count(" belongs to pad ") == NoteLog::kMaxExplained);
}

void everyTenSeconds()
{
    const LogFolder logs;
    logs.use();
    static Log log;
    log.start();
    Stats stats;
    const auto lines = [&] {
        log.stop();
        const int count = logs.count("stats: sent/failed:");
        log.start();
        return count;
    };
    int64_t now = 5'000 * kMs;
    stats.write(log, now, {}, {}, false);
    for (int second = 1; second <= 60; ++second)
        stats.write(log, now + second * 1000 * kMs, {}, {}, false);
    CHECK(lines() == 0);  // nothing has moved
    now += 60'000 * kMs;
    stats.turn(3 * kMs, kMs / 2);
    stats.turn(kMs, -kMs);
    stats.padReports = 7;
    stats.hostNotes[0] = 5;
    stats.hostNotes[12] = 6;
    stats.pressure.count(true);
    stats.pressure.count(false);
    for (int ms = 2; ms <= 25'000; ms += 2)
        stats.write(log, now + ms * kMs, {4, 1, 2}, {{{14, 0}, 8}, {{14, 1}, 9}}, false);
    CHECK(lines() == 1);
    CHECK(logs.count("stats: pad reports 7, presses 0; notes matched 4, unmatched 1 in and 2 out\n") == 1);
    CHECK(logs.count("stats: note-ons in, by instance: 0:5, 12:6; out, by Maschine's port: 14:0 8, 14:1 9\n") == 1);
    CHECK(logs.count("pressure 1/1, setup 0/0, program 0/0, knobs 0/0; since the last stats: longest turn 3.00 ms, latest wake 0.50 ms late\n") == 1);
    now += 25'000 * kMs;
    for (int ms = 2; ms <= 25'000; ms += 2) {  // moving all the time: once every 10 s
        ++stats.knobs.sent;
        stats.write(log, now + ms * kMs, {4, 1, 2}, {}, false);
    }
    CHECK(lines() >= 3 && lines() <= 4);
    CHECK(logs.count("longest turn 0.00 ms") >= 2);  // counted afresh
    const int before = lines();
    ++stats.presses;
    stats.write(log, now + 25'001 * kMs, {4, 1, 2}, {}, true);  // the last time does not wait
    CHECK(lines() == before + 1);

    stats.hostNotes.fill(123'456);  // longer than a line, so some are only counted
    stats.write(log, now + 25'002 * kMs, {}, {}, true);
    log.stop();
    CHECK(logs.count(" more; out, by Maschine's port: none\n") == 1);
}

void spinGuard()
{
    SpinGuard guard;
    for (int i = 1; i <= 200; ++i)
        CHECK(guard.mustSleep(20'000) == (i >= SpinGuard::kMaxQuick));
    CHECK(!guard.mustSleep(2'000'000));  // it has waited
    for (int round = 0; round < 10; ++round) {
        for (int i = 1; i < SpinGuard::kMaxQuick; ++i)  // a burst of MIDI
            CHECK(!guard.mustSleep(20'000));
        CHECK(!guard.mustSleep(150'000));
    }
}

} // namespace

int main()
{
    unmatchedNotes();
    pressOfANote();
    everyTenSeconds();
    spinGuard();
    printf("explain_test: %d failed\n", checkFailures);
    return checkExit();
}
