// Learning where Maschine sends a Sound's notes, from the notes alone.
#include "core/DestinationLearner.h"
#include "tests/Check.h"

#include <initializer_list>

using namespace touchingpads;

namespace {

constexpr int64_t kMs = 1'000'000;
constexpr int64_t kStart = 10'000 * kMs;  // the clock is never near 0

HostNote host(double ms, int instance, int pitch, int velocity, bool on = true)
{
    return {kStart + static_cast<int64_t>(ms * kMs), instance, on, static_cast<uint8_t>(pitch), static_cast<uint8_t>(velocity), false};
}
OutNote out(double ms, int port, int channel, int pitch, int velocity, bool on = true)
{
    return {kStart + static_cast<int64_t>(ms * kMs), port, static_cast<uint8_t>(channel), on, static_cast<uint8_t>(pitch),
            static_cast<uint8_t>(velocity)};
}
bool at(const DestinationLearner &l, int instance, int port, int channel)
{
    const Destination d = l.destination(instance);
    return d.port == port && d.channel == channel;
}

/// Two notes of different pitch that go out at once: what it takes to learn a place, whatever the transpose.
void teach(DestinationLearner &l, double ms, int instance, int port, int channel, int transpose = 0)
{
    for (const int n : {0, 1}) {
        l.onHostNote(host(ms + 50 * n, instance, 40 + n, 20 + n));
        l.onOutNote(out(ms + 50 * n + 1, port, channel, 40 + n + transpose, 20 + n));
    }
}

/// The case of the final review: another Sound plays the same velocity 1 ms after ours, once.
void oneCoincidence()
{
    DestinationLearner l;
    l.onHostNote(host(0, 0, 60, 100));
    l.onOutNote(out(1, 2, 8, 43, 100));
    CHECK(!l.destination(0).known() && l.transpose(0) == 0);
    l.onHostNote(host(100, 0, 60, 100));  // again, as a pattern would: one pitch says nothing about a transpose
    l.onOutNote(out(101, 2, 8, 43, 100));
    CHECK(!l.destination(0).known() && l.transpose(0) == 0);

    // Nor does it take away a place that is known, or change its transpose.
    teach(l, 1000, 0, 1, 7);
    CHECK(at(l, 0, 1, 7));
    l.onHostNote(host(2000, 0, 60, 100));
    l.onOutNote(out(2001, 2, 8, 43, 100));
    CHECK(at(l, 0, 1, 7) && l.transpose(0) == 0);
    l.onHostNote(host(3000, 0, 61, 33));
    CHECK(at(l, 0, 1, 7) && l.transpose(0) == 0);
}

void twoMatches()
{
    DestinationLearner l;
    CHECK(!l.destination(0).known());
    l.onHostNote(host(0, 0, 60, 80));
    l.onOutNote(out(2, 1, 7, 60, 80));
    CHECK(!l.destination(0).known());
    l.onHostNote(host(100, 0, 60, 81));  // the same pitch will do without a transpose, however long after
    CHECK(!l.destination(0).known());
    l.onOutNote(out(103, 1, 7, 60, 81));
    CHECK(at(l, 0, 1, 7) && l.transpose(0) == 0);
    CHECK(l.delayNs(0) == 3 * kMs);

    l.onHostNote(host(200, 0, 60, 81));  // the channel was changed on the CHANNEL page
    l.onOutNote(out(201, 1, 9, 60, 81));
    CHECK(at(l, 0, 1, 7));
    l.onHostNote(host(300, 0, 60, 81));
    l.onOutNote(out(301, 1, 9, 60, 81));
    CHECK(at(l, 0, 1, 9));

    l.onHostNote(host(400, 0, 60, 82));  // Transpose +12
    l.onOutNote(out(401, 1, 9, 72, 82));
    l.onHostNote(host(500, 0, 60, 82));
    l.onOutNote(out(501, 1, 9, 72, 82));
    CHECK(at(l, 0, 1, 9) && l.transpose(0) == 0);  // two, but of one pitch
    l.onHostNote(host(600, 0, 62, 82));
    l.onOutNote(out(601, 1, 9, 74, 82));
    CHECK(at(l, 0, 1, 9) && l.transpose(0) == 12);
}

/// What must not come between the two matches.
void notInARow()
{
    const auto first = [](DestinationLearner &l) {
        l.onHostNote(host(0, 0, 60, 80));
        l.onOutNote(out(1, 1, 9, 60, 80));
    };
    const auto second = [](DestinationLearner &l, double ms) {
        l.onHostNote(host(ms, 0, 62, 80));
        l.onOutNote(out(ms + 1, 1, 9, 62, 80));
    };
    for (const bool known : {false, true}) {
        const auto unchanged = [&](const DestinationLearner &l) { return known ? at(l, 0, 1, 7) : !l.destination(0).known(); };
        const auto start = [&](DestinationLearner &l) {
            if (known)
                teach(l, -1000, 0, 1, 7);
            first(l);
        };
        {
            DestinationLearner l;  // a note that does not go out
            start(l);
            l.onHostNote(host(100, 0, 61, 70));
            second(l, 200);
            CHECK(unchanged(l));
            second(l, 300);
            CHECK(at(l, 0, 1, 9));
        }
        {
            DestinationLearner l;  // its out note is only late: that counts as soon as it is there
            start(l);
            l.onHostNote(host(100, 0, 61, 70));
            second(l, 105);
            CHECK(unchanged(l));
            l.onOutNote(out(110, 1, 9, 61, 70));
            CHECK(at(l, 0, 1, 9));
        }
        for (const bool otherTranspose : {false, true}) {
            DestinationLearner l;  // another place, or another transpose at that place: the count starts again
            start(l);
            l.onHostNote(host(100, 0, 61, 70));
            l.onOutNote(otherTranspose ? out(101, 1, 9, 64, 70) : out(101, 2, 9, 61, 70));
            second(l, 200);
            CHECK(unchanged(l));
            second(l, 300);
            CHECK(at(l, 0, 1, 9) && l.transpose(0) == 0);
        }
        {
            DestinationLearner l;  // another instance's unmatched note does not matter, nor does a stranger's
            start(l);
            l.onHostNote(host(100, 1, 61, 70));
            l.onOutNote(out(150, 3, 3, 61, 71));
            second(l, 200);
            CHECK(at(l, 0, 1, 9));
        }
    }
    DestinationLearner l;  // a note at the old place in between
    teach(l, 0, 0, 1, 7);
    for (int i = 0; i < 3; ++i) {
        l.onHostNote(host(1000 + 200 * i, 0, 60, 80));
        l.onOutNote(out(1001 + 200 * i, 1, 9, 60, 80));
        l.onHostNote(host(1100 + 200 * i, 0, 60, 80));
        l.onOutNote(out(1101 + 200 * i, 1, 7, 60, 80));
        CHECK(at(l, 0, 1, 7));
    }
}

/// A note that is held while the CHANNEL page changes still ends at its old place. That is no news.
void noteOffsTeachNothing()
{
    for (const bool outFirst : {false, true})
        for (const int offVelocity : {0, 64}) {
            DestinationLearner l;
            teach(l, 0, 0, 1, 7);
            teach(l, 1000, 0, 1, 9, 12);  // channel 8 to 10, and Transpose +12
            CHECK(at(l, 0, 1, 9) && l.transpose(0) == 12);
            for (const int pitch : {60, 62}) {
                if (outFirst)
                    l.onOutNote(out(2000, 1, 7, pitch, offVelocity, false));
                l.onHostNote(host(2001, 0, pitch, offVelocity, false));
                if (!outFirst)
                    l.onOutNote(out(2002, 1, 7, pitch, offVelocity, false));
            }
            CHECK(at(l, 0, 1, 9) && l.transpose(0) == 12);
            l.onHostNote(host(3000, 0, 30, 20));  // nor once that moment is over
            CHECK(at(l, 0, 1, 9) && l.transpose(0) == 12);
        }
    DestinationLearner l;  // nor if nothing is known yet
    for (const int pitch : {60, 62}) {
        l.onHostNote(host(0, 0, pitch, 0, false));
        l.onOutNote(out(1, 1, 7, pitch, 0, false));
    }
    CHECK(!l.destination(0).known());
}

void outBeforeHost()
{
    DestinationLearner l;
    for (const int n : {0, 1}) {
        l.onOutNote(out(100 * n, 1, 7, 60 + n, 80));
        CHECK(!l.destination(0).known());
        l.onHostNote(host(100 * n + 2, 0, 60 + n, 80));
    }
    CHECK(at(l, 0, 1, 7));
    CHECK(l.delayNs(0) == -2 * kMs);
}

void noMatch()
{
    DestinationLearner l;
    l.onHostNote(host(-100, 0, 60, 80));
    l.onOutNote(out(-99, 1, 7, 60, 80));       // one good match first: one more would do
    l.onHostNote(host(0, 0, 60, 80));
    l.onOutNote(out(25, 1, 7, 60, 80));        // too late
    CHECK(!l.destination(0).known());
    l.onHostNote(host(100, 0, 60, 80));
    l.onOutNote(out(101, 1, 7, 60, 79));       // another velocity
    l.onOutNote(out(101, 1, 7, 60, 80, false)); // an off is not an on
    CHECK(!l.destination(0).known());
    for (const double ms : {200, 300}) {
        l.onHostNote(host(ms, 0, 60, 80));
        l.onOutNote(out(ms + 20, 1, 7, 60, 80));  // exactly the window
    }
    CHECK(at(l, 0, 1, 7));
}

void severalInstances()
{
    for (const bool samePitch : {true, false}) {
        DestinationLearner l;  // no history: both could be meant
        for (const double ms : {0, 100, 200}) {
            l.onHostNote(host(ms, 0, 60, 80));
            l.onHostNote(host(ms, 1, samePitch ? 60 : 64, 80));
            l.onOutNote(out(ms + 1, 1, 7, 60, 80));
            l.onOutNote(out(ms + 1, 1, 9, samePitch ? 60 : 64, 80));
            CHECK(!l.destination(0).known() && !l.destination(1).known());
        }
    }
    {
        DestinationLearner l;  // the second candidate arrives after the second match seemed clear
        l.onHostNote(host(0, 0, 60, 80));
        l.onOutNote(out(1, 1, 9, 60, 80));
        l.onHostNote(host(100, 0, 60, 80));
        l.onOutNote(out(101, 1, 9, 60, 80));
        CHECK(at(l, 0, 1, 9));
        l.onHostNote(host(102, 1, 60, 80));
        CHECK(!l.destination(0).known() && !l.destination(1).known());
    }
    DestinationLearner l;
    teach(l, 0, 0, 1, 7, 12);    // instance 0: transpose 12
    teach(l, 200, 1, 1, 9);      // instance 1: transpose 0
    CHECK(at(l, 0, 1, 7) && at(l, 1, 1, 9));
    // Same pitches and velocities, both moved to new channels: the transpose tells them apart.
    for (const int n : {0, 1}) {
        l.onHostNote(host(400 + 100 * n, 0, 50 + n, 90));
        l.onHostNote(host(400 + 100 * n, 1, 50 + n, 90));
        l.onOutNote(out(401 + 100 * n, 2, 3, 50 + n, 90));
        l.onOutNote(out(401 + 100 * n, 2, 4, 62 + n, 90));
    }
    CHECK(at(l, 1, 2, 3) && at(l, 0, 2, 4));
    CHECK(l.transpose(0) == 12 && l.transpose(1) == 0);
}

void sameTransposeBothMoved()
{
    DestinationLearner l;
    teach(l, 0, 0, 1, 7);
    teach(l, 200, 1, 1, 9);
    for (const int n : {0, 1}) {
        l.onHostNote(host(400 + 100 * n, 0, 50 + n, 90));
        l.onHostNote(host(400 + 100 * n, 1, 50 + n, 90));
        l.onOutNote(out(401 + 100 * n, 1, 2, 50 + n, 90));
        l.onOutNote(out(401 + 100 * n, 1, 3, 50 + n, 90));
    }
    CHECK(at(l, 0, 1, 7) && at(l, 1, 1, 9));  // unclear: nothing changes
}

/// Another Sound without this plug-in plays the same velocity at the same time (a quantized pattern).
void otherSound()
{
    for (const bool strangerFirst : {true, false}) {
        DestinationLearner l;
        teach(l, -1000, 0, 1, 7);
        for (const int n : {0, 1}) {
            const double ms = 100 * n;
            l.onHostNote(host(ms, 0, 60 + n, 100));
            l.onOutNote(strangerFirst ? out(ms + 1, 1, 2, 36 + n, 100) : out(ms + 1, 1, 7, 60 + n, 100));
            l.onOutNote(strangerFirst ? out(ms + 2, 1, 7, 60 + n, 100) : out(ms + 2, 1, 2, 36 + n, 100));
            CHECK(at(l, 0, 1, 7) && l.transpose(0) == 0);
        }
        l.onHostNote(host(500, 0, 61, 33));  // and it still holds when that moment is over
        CHECK(at(l, 0, 1, 7) && l.transpose(0) == 0);
    }
    DestinationLearner l;  // nothing known: either place could be ours
    for (const int n : {0, 1}) {
        l.onHostNote(host(100 * n, 0, 60 + n, 100));
        l.onOutNote(out(100 * n + 1, 1, 2, 36 + n, 100));
        l.onOutNote(out(100 * n + 1, 1, 7, 60 + n, 100));
        CHECK(!l.destination(0).known());
    }
}

/// A Harmonizer chord: several notes, one velocity. Two of them are enough.
void chord()
{
    DestinationLearner l;
    for (const int p : {60, 64, 67})
        l.onHostNote(host(0, 0, p, 80));
    l.onOutNote(out(1, 1, 7, 72, 80));
    CHECK(!l.destination(0).known());
    l.onOutNote(out(1, 1, 7, 76, 80));
    CHECK(at(l, 0, 1, 7) && l.transpose(0) == 12);
    l.onOutNote(out(1, 1, 7, 79, 80));
    CHECK(at(l, 0, 1, 7) && l.transpose(0) == 12);
    for (const int p : {72, 76, 79})
        l.onOutNote(out(100, 1, 7, p, 0, false));
    for (const int p : {60, 64, 67})
        l.onHostNote(host(101, 0, p, 0, false));
    CHECK(at(l, 0, 1, 7) && l.transpose(0) == 12);

    // Three pads: three velocities, in any order of arrival.
    DestinationLearner m;
    m.onOutNote(out(1, 1, 7, 55, 92));
    m.onHostNote(host(0, 0, 60, 80));
    m.onHostNote(host(0, 0, 67, 92));
    m.onOutNote(out(1, 1, 7, 48, 80));
    CHECK(at(m, 0, 1, 7) && m.transpose(0) == -12);
}

/// Two Sounds in step with equal notes cannot be told apart. They keep what they had, right or wrong,
/// and two notes that one of them plays alone put it right.
void inStepThenAlone()
{
    for (const bool swapped : {false, true}) {
        DestinationLearner l;
        teach(l, 0, 0, 1, 7);
        teach(l, 200, 1, 1, 9);
        // Both move: to two new channels, or to each other's.
        const int to0 = swapped ? 9 : 2, to1 = swapped ? 7 : 3;
        for (int beat = 1; beat <= 8; ++beat) {
            l.onHostNote(host(500 * beat, 0, 50, 90));
            l.onHostNote(host(500 * beat, 1, 50, 90));
            l.onOutNote(out(500 * beat + 1, 1, to0, 50, 90));
            l.onOutNote(out(500 * beat + 1, 1, to1, 50, 90));
            CHECK(at(l, 0, 1, 7) && at(l, 1, 1, 9));  // known weakness: the old places, now wrong
        }
        teach(l, 5000, 0, 1, to0);
        CHECK(at(l, 0, 1, to0));
        teach(l, 5200, 1, 1, to1);
        CHECK(at(l, 0, 1, to0) && at(l, 1, 1, to1));
    }
}

/// Twelve Sounds play three-note chords on the beat with one velocity; each beat also ends the last chord.
void denseBeat()
{
    constexpr int kSounds = 12;
    DestinationLearner l;
    for (int i = 0; i < kSounds; ++i)
        teach(l, 200 * i, i, 0, i);
    for (int beat = 0; beat < 4; ++beat) {
        const double ms = 5000 + 500 * beat;
        for (int i = 0; i < kSounds; ++i)
            for (const bool on : {false, true})
                for (const int p : {60, 64, 67})
                    l.onHostNote(host(ms, i, p, 100, on));
        for (int i = 0; i < kSounds; ++i)
            for (const bool on : {false, true})
                for (const int p : {60, 64, 67})
                    l.onOutNote(out(ms + 1, 0, i == 0 ? 14 : i, p, 100, on));
    }
    CHECK(at(l, 0, 0, 14));
    for (int i = 1; i < kSounds; ++i)
        CHECK(at(l, i, 0, i));
    for (int i = 0; i < kSounds; ++i)
        CHECK(l.transpose(i) == 0);
}

void restoreAndRemove()
{
    DestinationLearner l;
    l.restore(0, {1, 7});
    CHECK(at(l, 0, 1, 7));
    l.onHostNote(host(0, 0, 60, 80));
    l.onOutNote(out(1, 1, 9, 60, 80));
    CHECK(at(l, 0, 1, 7));  // one note does not move a project's place either
    l.onHostNote(host(100, 0, 60, 80));
    l.onOutNote(out(101, 1, 9, 60, 80));
    CHECK(at(l, 0, 1, 9));
    l.remove(0);
    CHECK(!l.destination(0).known() && l.transpose(0) == 0);
    l.onOutNote(out(102, 1, 9, 60, 80));  // the removed instance's notes are forgotten too
    CHECK(!l.destination(0).known());
    l.onHostNote(host(200, 0, 60, 80));
    l.onOutNote(out(201, 1, 9, 60, 80));
    CHECK(!l.destination(0).known());
    l.restore(0, {});  // and so is a first match when a project is loaded
    l.onHostNote(host(300, 0, 60, 80));
    l.onOutNote(out(301, 1, 9, 60, 80));
    CHECK(!l.destination(0).known());

    // Removing one of two candidates does not make the other one "clear".
    for (const double ms : {1000, 1100}) {
        l.onHostNote(host(ms, 0, 60, 80));
        l.onHostNote(host(ms, 1, 60, 80));
        l.onOutNote(out(ms + 1, 1, 7, 60, 80));
        l.remove(0);
    }
    l.onHostNote(host(1102, 1, 30, 20));
    CHECK(!l.destination(1).known());
}

/// For the log: every note-on is counted once, when its time is over, and those without a partner are handed out.
void counts()
{
    DestinationLearner l;
    teach(l, 0, 0, 1, 7);
    l.onHostNote(host(200, 0, 60, 80));
    l.onOutNote(out(210, 3, 2, 36, 81));
    CHECK(l.takeHostAlone().empty() && l.takeOutAlone().empty());
    l.onHostNote(host(300, 0, 61, 80));
    l.onOutNote(out(301, 1, 7, 61, 80));
    const DestinationLearner::Counts now{2, 1, 1};
    CHECK(l.counts() == now);
    const std::vector<HostNote> hosts = l.takeHostAlone();
    const std::vector<OutNote> outs = l.takeOutAlone();
    CHECK(hosts.size() == 1 && hosts[0].pitch == 60 && outs.size() == 1 && outs[0].pitch == 36);
    CHECK(l.takeHostAlone().empty() && l.takeOutAlone().empty());
    l.settleUntil(kStart + 400 * kMs);  // no further note has to come
    CHECK(l.counts().matched == 3);
    for (int i = 0; i < 1000; ++i)  // nobody asks: not for ever more
        l.onHostNote(host(1000 + i, 0, 60, 80));
    CHECK(l.takeHostAlone().size() <= DestinationLearner::kMaxOpen);
}

} // namespace

int main()
{
    oneCoincidence();
    twoMatches();
    notInARow();
    noteOffsTeachNothing();
    outBeforeHost();
    noMatch();
    severalInstances();
    sameTransposeBothMoved();
    otherSound();
    chord();
    inStepThenAlone();
    denseBeat();
    restoreAndRemove();
    counts();
    printf("destination_test: %d failed\n", checkFailures);
    return checkExit();
}
