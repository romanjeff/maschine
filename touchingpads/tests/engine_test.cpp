// From pads and notes to pressure messages, case by case.
#include "tests/Check.h"
#include "tests/Rig.h"

#include <array>
#include <cstdio>
#include <ctime>

namespace {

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
    r.run(30);
    CHECK(r.take().empty());  // and one note does not make it known
    r.press(9);
    r.ms += 1;
    r.host(true, 64);
    r.out(true, 64);
    r.run(2);
    CHECK(r.take().size() == 1 && r.synth[Key(1, 0xA7, 60)] == 127);  // also the first note, which still sounds

    // The destination is known now, but this note does not come out: the Sound's output is off.
    r.press(11);
    r.ms += 1;
    r.host(true, 65);
    r.pressure(11, kFull);
    r.run(500);
    r.lift(11);
    r.host(false, 65);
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
        r.run(30);
        CHECK(r.take().empty());  // perhaps a coincidence: nothing leaves the old place, nothing goes to the new one
        r.press(10);
        r.ms += 1;
        r.host(true, 65);
        r.out(true, 65, {1, 9, 0});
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

/// The first note is let go after the Sound has moved: it ends at its old place, and the second one goes on.
void oldNoteEndsAfterTheMove()
{
    for (const Mode mode : {Mode::Poly, Mode::Channel}) {
        const bool poly = mode == Mode::Poly;
        const Place before{1, 7, 0}, after{1, 9, 12};
        const Key first(1, poly ? 0xA7 : 0xD7, poly ? 60 : 0), second(1, poly ? 0xA9 : 0xD9, poly ? 76 : 0);
        Rig r(1, {mode, 3, 0.0, 0, 74});
        r.play(8, 60, before);
        r.pressure(8, kFull);
        r.run(4);
        CHECK(r.synth[first] == 127);
        r.play(9, 64, after);
        r.pressure(9, 2048);
        r.run(4);
        CHECK(r.synth[first] == 0 && r.synth[second] == 64);
        r.take();
        r.stop(8, 60, before);
        r.run(50);
        CHECK(r.take().empty());  // no 0 in between
        r.pressure(9, kFull);
        r.run(4);
        CHECK(r.synth[first] == 0 && r.synth[second] == 127);
        r.stop(9, 64, after);
        CHECK(r.synth[second] == 0);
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
    const auto settings = [&] { return settingsFrom([&](Param id) { return values[id]; }, 21); };
    for (uint32_t i = 0; i < kNumParams; ++i)
        values[i] = normalizedOf(specOf(i).def, specOf(i).steps);
    Settings s = settings();
    CHECK(s.mode == Mode::Poly && s.curve == 3 && s.start == 0.05 && s.smoothingMs == 25 && s.cc == 21);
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
    CHECK(many.engine.raisedPorts() == std::vector<int>{1});
    many.run(60);
    CHECK(many.engine.raisedPorts().empty() && many.take().size() == 16);
    for (const auto &[key, value] : many.synth)
        CHECK(value == 0);
}

void failedSends()
{
    Rig r;
    r.play(10, 64);
    r.broken.insert(1);
    r.attempts = 0;
    const auto waitUntilTried = [&] {  // changing all the time
        const double start = r.ms;
        for (const int before = r.attempts; r.attempts == before && r.ms < start + 3000;) {
            r.pressure(10, 1000 + static_cast<int>(r.ms) % 1000);
            r.run(2);
        }
        return r.ms - start;
    };
    CHECK(waitUntilTried() == 2);
    for (const double wait : {50, 100, 200, 400, 800, 1000, 1000})  // soon at first, then without flooding
        CHECK(waitUntilTried() == wait);
    r.engine.retryNow();  // something changed, but the port is still broken: the waits start again
    CHECK(waitUntilTried() == 2);
    CHECK(waitUntilTried() == 50);
    CHECK(r.take().empty());
    r.broken.clear();
    r.pressure(10, 2000);
    r.run(20);
    CHECK(r.take().empty());
    r.engine.retryNow();  // something has changed
    r.run(2);
    std::vector<MidiMsg> sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA7, 64, 62));  // the newest value
    r.run(10);
    r.broken.insert(1);
    CHECK(waitUntilTried() == 2);
    CHECK(waitUntilTried() == 50);  // it has worked since: soon again
    r.broken.clear();
    r.run(200);
    r.take();

    // Several messages that fail together are one failure.
    Rig many;
    for (int pad = 0; pad < 4; ++pad)
        many.play(pad, 40 + pad);
    for (int pad = 0; pad < 4; ++pad)
        many.pressure(pad, kFull);
    many.broken.insert(1);
    many.attempts = 0;
    many.run(2);
    CHECK(many.attempts == 4);
    many.run(48);
    CHECK(many.attempts == 4);
    many.run(2);
    CHECK(many.attempts > 4);

    // The 0 of a note that ended is retried too, even if its instance is gone.
    r.broken.insert(1);
    r.stop(10, 64);
    r.remove(0);
    r.broken.clear();
    r.run(60);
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

/// The Sound's output is off now, but another Sound without this plug-in plays the same pitch at its old place.
void notAnotherSoundsNote()
{
    Rig r;
    r.play(8, 60);
    r.stop(8, 60);
    r.press(8);
    r.ms += 1;
    r.host(true, 60);
    r.engine.onOutNote({ns(r.ms), 1, 7, true, 60, 50});  // not this note's velocity
    r.pressure(8, kFull);
    r.run(50);
    CHECK(r.take().empty());
}

/// How far a synth's values are behind pads that are pressed harder and softer all the time, in ms.
struct Lag {
    double mean = 0;    // of the note that is worst off
    double worst = 0;
    double spread = 0;  // between the notes of one pad, on average
};
Lag lagOf(int pads, int notesEach, int smoothingMs)
{
    Rig r(1, {Mode::Poly, 3, 0.0, smoothingMs, 74});
    for (int pad = 0; pad < pads; ++pad) {
        r.press(pad);
        r.ms += 1;
        for (int n = 0; n < notesEach; ++n) {
            r.host(true, 40 + 10 * pad + n);
            r.out(true, 40 + 10 * pad + n);
        }
        r.run(30);
    }
    constexpr double kRamp = 500;  // ms from 0 to 127
    constexpr double kPerMs = 127 / kRamp;
    const double start = r.ms;
    const auto pressed = [&](double ms) { return 1 - std::abs(std::fmod((ms - start) / kRamp, 2.0) - 1); };
    std::vector<double> sums(static_cast<size_t>(pads * notesEach));
    Lag lag;
    int ticks = 0;
    for (double next = start; r.ms < start + 10 * kRamp; ++ticks) {
        if (r.ms >= next) {  // a report every 25 ms, as from the real pads
            for (int pad = 0; pad < pads; ++pad)
                r.pressure(pad, static_cast<int>(pressed(r.ms) * 4095));
            next += 25;
        }
        r.run(2);
        for (int pad = 0; pad < pads; ++pad) {
            double low = 1000, high = 0;
            for (int n = 0; n < notesEach; ++n) {
                const double value = r.synth[Key(1, 0xA7, 40 + 10 * pad + n)];
                const double late = std::abs(value - 127 * pressed(r.ms)) / kPerMs;
                sums[static_cast<size_t>(pad * notesEach + n)] += late;
                lag.worst = std::max(lag.worst, late);
                low = std::min(low, value);
                high = std::max(high, value);
            }
            lag.spread += (high - low) / kPerMs / pads;
        }
    }
    lag.mean = *std::max_element(sums.begin(), sums.end()) / ticks;
    lag.spread /= ticks;
    printf("%d pads with %d notes each, smoothing %d ms: %.0f ms behind (at most %.0f), notes of a pad %.0f ms apart\n", pads,
           notesEach, smoothingMs, lag.mean, lag.worst, lag.spread);
    return lag;
}

void keepsUp()
{
    for (const auto &[pads, notesEach, smoothingMs, mean, spread] :
         {std::tuple(3, 3, 25, 40, 10), std::tuple(3, 4, 25, 43, 17), std::tuple(2, 5, 50, 62, 20)}) {
        const Lag lag = lagOf(pads, notesEach, smoothingMs);
        CHECK(lag.mean < mean);
        CHECK(lag.spread < spread);
    }
}

/// However much is moving, the 0 of an ended note does not wait behind it.
void zerosFirst()
{
    Rig r(1, {Mode::Poly, 3, 0.0, 25, 74});
    for (int pad = 0; pad < 16; ++pad)
        r.play(pad, 40 + pad);
    for (int i = 0; i < 500; ++i) {
        for (int pad = 0; pad < 16; ++pad)
            r.pressure(pad, 1000 + (i * 97 + pad * 331) % 3000);
        r.run(2);
        if (i < 100 || i % 20 != 0)
            continue;
        const int pitch = 40 + i / 20 % 16;
        CHECK(r.synth[Key(1, 0xA7, pitch)] != 0);
        r.host(false, pitch);
        r.out(false, pitch);
        r.run(4);
        CHECK(r.synth[Key(1, 0xA7, pitch)] == 0);
        r.host(true, pitch);
        r.out(true, pitch);
    }
}

/// Two notes ask for the same value: the one that wants it at once is heard.
void shorterSmoothing()
{
    Rig r(2, {Mode::Channel, 3, 0.0, 100, 74});
    r.play(8, 60, {}, 0);
    r.play(9, 64, {}, 1);
    r.engine.set(1, {Mode::Channel, 3, 0.0, 0, 74});
    r.pressure(8, kFull);
    r.pressure(9, kFull);
    r.run(2);
    CHECK(r.synth[Key(1, 0xD7, 0)] == 127);
}

/// The first steps of a glide have not been sent yet when the note is played again: that one starts from 0 too.
void retriggerBeforeTheFirstStep()
{
    Rig r(1, {Mode::Poly, 3, 0.0, 25, 74});
    r.play(8, 60);
    r.broken.insert(1);
    r.pressure(8, kFull);
    r.run(24);  // the glide is nearly over, unheard
    r.broken.clear();
    r.engine.retryNow();
    r.host(false, 60);
    r.out(false, 60);
    r.host(true, 60);
    r.out(true, 60);
    r.run(2);
    const int first = r.synth[Key(1, 0xA7, 60)];
    CHECK(first > 0 && first < 20);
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

/// A place from a project replaces the learned one; only a note that is learned afterwards moves it again.
void restoredPlace()
{
    Rig r;
    const Place a{1, 7, 0}, b{2, 9, 0};
    r.play(8, 60, a);
    r.pressure(8, 2048);
    r.run(20);
    r.take();
    r.engine.restore(0, {2, 9});  // what the old synth holds goes back to 0; the held note never reached the new one
    r.run(20);
    std::vector<MidiMsg> sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA7, 60, 0));
    r.stop(8, 60, a);  // it ends where it began
    CHECK(r.take().empty());
    r.play(9, 62, b);
    r.pressure(9, kFull);
    r.run(20);
    sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 2, 0xA9, 62, 127));

    r.engine.restore(0, {});  // a project without a place, or with a port that is not there
    r.run(20);
    sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 2, 0xA9, 62, 0));
    r.pressure(9, 1000);
    r.run(20);
    CHECK(r.take().empty());
    r.stop(9, 62, b);

    r.engine.restore(0, {1, 3});
    r.play(10, 64, a);  // the place that is learned wins
    r.pressure(10, kFull);
    r.run(20);
    sent = r.take();
    CHECK(sent.size() == 1 && is(sent[0], 1, 0xA7, 64, 127));

    r.engine.restore(5, {2, 9});  // an instance that is not there
    r.run(20);
    CHECK(r.take().empty());
}

/// A new instance with the number of a removed one does not inherit its pads.
void reusedNumber()
{
    Rig r;
    const Place p{1, 7, 0};
    r.play(8, 60, p);  // pad 8 is held, and instance 0 owns the pads
    r.engine.takeDecided(INT64_MAX);
    r.remove(0);
    r.engine.add(0);
    r.engine.set(0, {Mode::Poly, 3, 0.0, 0, 74});
    r.host(true, 52);  // a note that no pad explains: the new instance has no pads yet
    r.ms += 1;
    r.out(true, 52, p);
    r.pressure(8, kFull);
    r.run(30);
    CHECK(r.take().empty());
    const auto decided = r.engine.takeDecided(INT64_MAX);
    CHECK(decided.size() == 1 && decided[0].pad == PadMatcher::kNoPad);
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

double cpuUs()
{
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return static_cast<double>(t.tv_sec) * 1e6 + static_cast<double>(t.tv_nsec) / 1e3;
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
        const double start = cpuUs();
        if (i % 12 == 0)
            for (int pad = 0; pad < 16; ++pad)
                r.pressure(pad, 1000 + (i * 97 + pad * 331) % 3000);
        std::vector<MidiMsg> out;
        r.ms += 2;
        r.engine.tick(ns(r.ms), out);
        const double us = cpuUs() - start;
        worst = std::max(worst, us);
        sum += us;
    }
    printf("one tick with 16 pads and 32 notes: %.1f us of CPU time on average, %.0f us at worst\n", sum / kTicks, worst);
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
    oldNoteEndsAfterTheMove();
    modeChanges();
    smoothing();
    limited();
    removed();
    failedSends();
    hardestPad();
    hostPressure();
    releasedPad();
    twoEnds();
    notAnotherSoundsNote();
    keepsUp();
    zerosFirst();
    shorterSmoothing();
    retriggerBeforeTheFirstStep();
    twoInstances();
    sharedPlace();
    restoredPlace();
    reusedNumber();
    cost();
    printf("engine_test: %d failed\n", checkFailures);
    return checkExit();
}
