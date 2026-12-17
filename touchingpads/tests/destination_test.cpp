// Learning where Maschine sends a Sound's notes, from the notes alone.
#include "core/DestinationLearner.h"
#include "tests/Check.h"

#include <initializer_list>

using namespace touchingpads;

namespace {

constexpr int64_t kMs = 1'000'000;

HostNote host(double ms, int instance, int pitch, int velocity, bool on = true)
{
    return {static_cast<int64_t>(ms * kMs), instance, on, static_cast<uint8_t>(pitch), static_cast<uint8_t>(velocity), false};
}
OutNote out(double ms, int port, int channel, int pitch, int velocity, bool on = true)
{
    return {static_cast<int64_t>(ms * kMs), port, static_cast<uint8_t>(channel), on, static_cast<uint8_t>(pitch),
            static_cast<uint8_t>(velocity)};
}
bool at(const DestinationLearner &l, int instance, int port, int channel)
{
    const Destination d = l.destination(instance);
    return d.port == port && d.channel == channel;
}

void oneInstance()
{
    DestinationLearner l;
    CHECK(!l.destination(0).known());
    l.onHostNote(host(0, 0, 60, 80));
    CHECK(!l.destination(0).known());
    l.onOutNote(out(2, 1, 7, 60, 80));
    CHECK(at(l, 0, 1, 7) && l.transpose(0) == 0);
    CHECK(l.delayNs(0) == 2 * kMs);

    l.onHostNote(host(100, 0, 60, 81));  // the channel was changed on the CHANNEL page
    l.onOutNote(out(101, 1, 9, 60, 81));
    CHECK(at(l, 0, 1, 9));

    l.onHostNote(host(200, 0, 60, 82));  // Transpose +12
    l.onOutNote(out(201, 1, 9, 72, 82));
    CHECK(at(l, 0, 1, 9) && l.transpose(0) == 12);
}

/// A note that is held while the CHANNEL page changes still ends at its old place. That is no news.
void noteOffsTeachNothing()
{
    for (const bool outFirst : {false, true})
        for (const int offVelocity : {0, 64}) {
            DestinationLearner l;
            l.onHostNote(host(0, 0, 60, 80));
            l.onOutNote(out(1, 1, 7, 60, 80));
            l.onHostNote(host(1000, 0, 64, 90));
            l.onOutNote(out(1001, 1, 9, 76, 90));  // channel 8 to 10, and Transpose +12
            CHECK(at(l, 0, 1, 9) && l.transpose(0) == 12);
            if (outFirst)
                l.onOutNote(out(2000, 1, 7, 60, offVelocity, false));
            l.onHostNote(host(2001, 0, 60, offVelocity, false));
            if (!outFirst)
                l.onOutNote(out(2002, 1, 7, 60, offVelocity, false));
            CHECK(at(l, 0, 1, 9) && l.transpose(0) == 12);
            l.onHostNote(host(3000, 0, 30, 20));  // nor once that moment is over
            CHECK(at(l, 0, 1, 9) && l.transpose(0) == 12);
        }
    DestinationLearner l;  // nor if nothing is known yet
    l.onHostNote(host(0, 0, 60, 0, false));
    l.onOutNote(out(1, 1, 7, 60, 0, false));
    CHECK(!l.destination(0).known());
}

void outBeforeHost()
{
    DestinationLearner l;
    l.onOutNote(out(0, 1, 7, 60, 80));
    CHECK(!l.destination(0).known());
    l.onHostNote(host(2, 0, 60, 80));
    CHECK(at(l, 0, 1, 7));
    CHECK(l.delayNs(0) == -2 * kMs);
}

void noMatch()
{
    DestinationLearner l;
    l.onHostNote(host(0, 0, 60, 80));
    l.onOutNote(out(25, 1, 7, 60, 80));        // too late
    CHECK(!l.destination(0).known());
    l.onHostNote(host(100, 0, 60, 80));
    l.onOutNote(out(101, 1, 7, 60, 79));       // another velocity
    l.onOutNote(out(101, 1, 7, 60, 80, false)); // an off is not an on
    CHECK(!l.destination(0).known());
    l.onHostNote(host(200, 0, 60, 80));
    l.onOutNote(out(220, 1, 7, 60, 80));       // exactly the window
    CHECK(at(l, 0, 1, 7));
}

void severalInstances()
{
    for (const bool samePitch : {true, false}) {
        DestinationLearner l;  // no history: both could be meant
        l.onHostNote(host(0, 0, 60, 80));
        l.onHostNote(host(0, 1, samePitch ? 60 : 64, 80));
        l.onOutNote(out(1, 1, 7, 60, 80));
        l.onOutNote(out(1, 1, 9, samePitch ? 60 : 64, 80));
        CHECK(!l.destination(0).known() && !l.destination(1).known());
    }
    {
        DestinationLearner l;  // the second candidate arrives after the first seemed clear
        l.onHostNote(host(0, 0, 60, 80));
        l.onOutNote(out(1, 1, 9, 60, 80));
        l.onHostNote(host(2, 1, 60, 80));
        CHECK(!l.destination(0).known() && !l.destination(1).known());
    }
    DestinationLearner l;
    l.onHostNote(host(0, 0, 60, 80));
    l.onOutNote(out(1, 1, 7, 72, 80));   // instance 0: transpose 12
    l.onHostNote(host(100, 1, 60, 80));
    l.onOutNote(out(101, 1, 9, 60, 80)); // instance 1: transpose 0
    CHECK(at(l, 0, 1, 7) && at(l, 1, 1, 9));
    // Same pitch and velocity, both moved to new channels: the transpose tells them apart.
    l.onHostNote(host(200, 0, 50, 90));
    l.onHostNote(host(200, 1, 50, 90));
    l.onOutNote(out(201, 2, 3, 50, 90));
    l.onOutNote(out(201, 2, 4, 62, 90));
    CHECK(at(l, 1, 2, 3) && at(l, 0, 2, 4));
    CHECK(l.transpose(0) == 12 && l.transpose(1) == 0);
}

void sameTransposeBothMoved()
{
    DestinationLearner l;
    l.onHostNote(host(0, 0, 60, 80));
    l.onOutNote(out(1, 1, 7, 60, 80));
    l.onHostNote(host(100, 1, 60, 80));
    l.onOutNote(out(101, 1, 9, 60, 80));
    l.onHostNote(host(200, 0, 50, 90));
    l.onHostNote(host(200, 1, 50, 90));
    l.onOutNote(out(201, 1, 2, 50, 90));
    l.onOutNote(out(201, 1, 3, 50, 90));
    CHECK(at(l, 0, 1, 7) && at(l, 1, 1, 9));  // unclear: nothing changes
}

/// Another Sound without this plug-in plays the same velocity at the same time (a quantized pattern).
void otherSound()
{
    for (const bool strangerFirst : {true, false}) {
        DestinationLearner l;
        l.onHostNote(host(0, 0, 60, 80));
        l.onOutNote(out(1, 1, 7, 60, 80));
        l.onHostNote(host(100, 0, 60, 100));
        l.onOutNote(strangerFirst ? out(101, 1, 2, 36, 100) : out(101, 1, 7, 60, 100));
        l.onOutNote(strangerFirst ? out(102, 1, 7, 60, 100) : out(102, 1, 2, 36, 100));
        CHECK(at(l, 0, 1, 7) && l.transpose(0) == 0);
        l.onHostNote(host(500, 0, 61, 33));  // and it still holds when that moment is over
        CHECK(at(l, 0, 1, 7) && l.transpose(0) == 0);
    }
    DestinationLearner l;  // nothing known: either place could be ours
    l.onHostNote(host(0, 0, 60, 100));
    l.onOutNote(out(1, 1, 2, 36, 100));
    l.onOutNote(out(1, 1, 7, 60, 100));
    CHECK(!l.destination(0).known());
}

/// A Harmonizer chord: several notes, one velocity.
void chord()
{
    DestinationLearner l;
    for (const int p : {60, 64, 67})
        l.onHostNote(host(0, 0, p, 80));
    for (const int p : {72, 76, 79})
        l.onOutNote(out(1, 1, 7, p, 80));
    CHECK(at(l, 0, 1, 7) && l.transpose(0) == 12);
    for (const int p : {72, 76, 79})
        l.onOutNote(out(100, 1, 7, p, 0, false));
    for (const int p : {60, 64, 67})
        l.onHostNote(host(101, 0, p, 0, false));
    CHECK(at(l, 0, 1, 7) && l.transpose(0) == 12);
}

/// Two Sounds in step with equal notes cannot be told apart. They keep what they had, right or wrong,
/// and the first note that one of them plays alone puts it right.
void inStepThenAlone()
{
    for (const bool swapped : {false, true}) {
        DestinationLearner l;
        l.onHostNote(host(0, 0, 60, 80));
        l.onOutNote(out(1, 1, 7, 60, 80));
        l.onHostNote(host(100, 1, 60, 80));
        l.onOutNote(out(101, 1, 9, 60, 80));
        // Both move: to two new channels, or to each other's.
        const int to0 = swapped ? 9 : 2, to1 = swapped ? 7 : 3;
        for (int beat = 1; beat <= 8; ++beat) {
            l.onHostNote(host(500 * beat, 0, 50, 90));
            l.onHostNote(host(500 * beat, 1, 50, 90));
            l.onOutNote(out(500 * beat + 1, 1, to0, 50, 90));
            l.onOutNote(out(500 * beat + 1, 1, to1, 50, 90));
            CHECK(at(l, 0, 1, 7) && at(l, 1, 1, 9));  // known weakness: the old places, now wrong
        }
        l.onHostNote(host(5000, 0, 50, 90));
        l.onOutNote(out(5001, 1, to0, 50, 90));
        CHECK(at(l, 0, 1, to0));
        l.onHostNote(host(5100, 1, 50, 90));
        l.onOutNote(out(5101, 1, to1, 50, 90));
        CHECK(at(l, 0, 1, to0) && at(l, 1, 1, to1));
    }
}

/// Twelve Sounds play three-note chords on the beat with one velocity; each beat also ends the last chord.
void denseBeat()
{
    constexpr int kSounds = 12;
    DestinationLearner l;
    for (int i = 0; i < kSounds; ++i) {
        l.onHostNote(host(100 * i, i, 60, 100));
        l.onOutNote(out(100 * i + 1, 0, i, 60, 100));
    }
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

/// A match can be withdrawn by a note that comes within the window; after it, the place is final.
void settledAfterTheWindow()
{
    DestinationLearner l;
    CHECK(l.settled(0, 0));  // nothing to withdraw
    l.onHostNote(host(0, 0, 60, 80));
    l.onOutNote(out(1, 1, 2, 60, 80));
    CHECK(at(l, 0, 1, 2));
    CHECK(!l.settled(0, 10 * kMs));
    CHECK(l.settled(0, 30 * kMs));
    CHECK(l.settled(1, 10 * kMs));  // another instance

    DestinationLearner w;
    w.onHostNote(host(0, 0, 60, 80));
    w.onOutNote(out(1, 1, 2, 60, 80));
    CHECK(at(w, 0, 1, 2) && !w.settled(0, 7 * kMs));
    w.onOutNote(out(8, 1, 3, 60, 80));  // two places for one note
    CHECK(!w.destination(0).known());
    CHECK(w.settled(0, 8 * kMs));
}

void restoreAndRemove()
{
    DestinationLearner l;
    l.restore(0, {1, 7});
    CHECK(at(l, 0, 1, 7));
    l.onHostNote(host(0, 0, 60, 80));
    CHECK(at(l, 0, 1, 7));
    l.onOutNote(out(1, 1, 9, 60, 80));
    CHECK(at(l, 0, 1, 9));
    l.remove(0);
    CHECK(!l.destination(0).known() && l.transpose(0) == 0);
    l.onOutNote(out(2, 1, 9, 60, 80));  // the removed instance's note is forgotten too
    CHECK(!l.destination(0).known());

    // Removing one of two candidates does not make the other one "clear".
    l.onHostNote(host(100, 0, 60, 80));
    l.onHostNote(host(100, 1, 60, 80));
    l.onOutNote(out(101, 1, 7, 60, 80));
    l.remove(0);
    l.onHostNote(host(102, 1, 30, 20));
    CHECK(!l.destination(1).known());
}

} // namespace

int main()
{
    oneInstance();
    noteOffsTeachNothing();
    outBeforeHost();
    noMatch();
    severalInstances();
    sameTransposeBothMoved();
    otherSound();
    chord();
    inStepThenAlone();
    denseBeat();
    settledAfterTheWindow();
    restoreAndRemove();
    printf("destination_test: %d failed\n", checkFailures);
    return checkExit();
}
