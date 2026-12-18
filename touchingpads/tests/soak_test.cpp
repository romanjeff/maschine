// Thousands of random pads, notes, changes and failures. What was sent is judged by the test's own knowledge of
// what was played, never by asking the Engine.
#include "tests/Check.h"
#include "tests/Rig.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <random>

namespace {

constexpr int kInstances = 4;

/// The curve as the spec states it.
int curved(int curve, double start, int raw)
{
    constexpr std::array half{96.0, 87.0, 76.0, 63.5, 51.0, 36.0, 22.0};
    const double x = std::max(0.0, (raw / 4095.0 - start) / (1 - start));
    return static_cast<int>(std::lround(127 * std::pow(x, std::log(half[static_cast<size_t>(curve)] / 127) / std::log(0.5))));
}

/// Two kinds. Wild: anything at any time, both streams of notes delayed against each other; no message may be out
/// of place, and nothing may hang at the end. Orderly: the same, but the starts and ends of notes are 50 ms apart,
/// so that there is no doubt about whose note it is; then, whenever all is held still, every value must be right.
class Soak {
public:
    Soak(unsigned seed, bool orderly) : random_(seed), orderly_(orderly), rig_(kInstances)
    {
        for (int i = 0; i < kInstances; ++i) {
            Sound &s = sounds_[static_cast<size_t>(i)];
            s.place = placeOf(1 + i % 2, i);
            s.settings = {Mode::Poly, 3, 0.0, 0, 74};
        }
    }

    void run()
    {
        for (int i = 0; i < 20'000; ++i) {
            anything();
            step();
            if (orderly_ && i % 50 == 49) {
                repair();
                for (int n = 0; n < 150; ++n)
                    step();
                compare();
            }
        }
        for (int pad = 0; pad < 16; ++pad)
            if (pads_[static_cast<size_t>(pad)].down)
                lift(pad);
        while (!notes_.empty())
            stop(0);
        repair();
        for (int i = 0; i < 1500; ++i)
            step();
        int hanging = 0;
        for (const auto &[key, value] : rig_.synth)
            hanging += value != 0;
        CHECK(coming_.empty());
        CHECK(raised_ > 500);
        CHECK(misplaced_ == 0);
        CHECK(withoutZero_ == 0);
        CHECK(wrong_ == 0);
        CHECK(hanging == 0);
        CHECK(rig_.engine.raisedPorts().empty());
        CHECK(mostInOneSecond(rig_.all, 1) <= 400 && mostInOneSecond(rig_.all, 2) <= 400);
        if (orderly_)
            CHECK(exact_ > 50);
        if (misplaced_ || withoutZero_ || wrong_ || hanging)
            printf("  %d raised, %d misplaced, %d retriggers without 0, %d wrong of %d, %d hanging\n", raised_, misplaced_,
                   withoutZero_, wrong_, exact_, hanging);
    }
    int exact() const { return exact_; }
    int retriggers() const { return retriggers_; }

private:
    struct Sound {
        Place place;       // as set on the CHANNEL page, at any time
        Place learned{-1}; // where two notes in a row went: the notes there get pressure
        Place proposed{-1};  // where the last note went, if that is somewhere else
        int proposedPitch = 0;
        Settings settings;
        bool output = true, there = true, playing = false;
        std::map<int, int> hostPressure;  // by pitch
        std::map<int, int> hostNotes;     // how many sound, by pitch
    };
    struct Note {
        int instance, pitch, velocity, pad;  // pad: -1 if it is a pattern's
        bool unsure;                         // which pad it follows, if any, is the matcher's affair
        Place place;
        bool out;
        bool found = false;  // its place was the learned one while it sounded
        bool cut = false;  // another Sound has ended the same note of the same synth: it may count as over
    };
    struct Pad {
        bool down = false, lost = false;  // lost: the Engine was told that reports are missing
        int value = 0;
    };

    int upTo(int n) { return static_cast<int>(random_() % static_cast<unsigned>(n)); }
    Place placeOf(int port, int channel) { return {port, static_cast<uint8_t>(channel), 12 * upTo(3)}; }
    Sound &soundOf(const Note &n) { return sounds_[static_cast<size_t>(n.instance)]; }

    // Events of one stream arrive up to 8 ms late, but never overtake each other.
    void sendHost(std::function<void()> event)
    {
        hostUntil_ = std::max(hostUntil_, rig_.ms + upTo(8));
        coming_.emplace(hostUntil_, std::move(event));
    }
    void hostNote(const Note &n, bool on)
    {
        const HostNote note{ns(rig_.ms), n.instance, on, static_cast<uint8_t>(n.pitch),
                            static_cast<uint8_t>(on ? n.velocity : 0), soundOf(n).playing};
        sendHost([this, note] {
            Sound &s = sounds_[static_cast<size_t>(note.instance)];
            int &count = s.hostNotes[note.pitch];
            if (note.on && count == 0)
                s.hostPressure[note.pitch] = 0;
            count = std::max(0, count + (note.on ? 1 : -1));
            rig_.engine.onHostNote(note);
        });
    }
    void outNote(const Note &n, bool on)
    {
        if (!n.out)
            return;
        const OutNote note{ns(rig_.ms), n.place.port, n.place.channel, on,
                           static_cast<uint8_t>(n.pitch + n.place.transpose), static_cast<uint8_t>(on ? n.velocity : 0)};
        outUntil_ = std::max(outUntil_, rig_.ms + upTo(8));
        coming_.emplace(outUntil_, [this, note] {
            rig_.engine.onOutNote(note);
            const Key key(note.port, 0xA0 | note.channel, note.pitch);
            sounding_[key] += note.on ? 1 : -1;
            sounding_[Key(note.port, 0xD0 | note.channel, 0)] += note.on ? 1 : -1;
            if (sounding_[key] == 0 && rig_.synth[key] != 0)  // whatever comes next, 0 must come first
                owesZero_.insert(key);
            if (note.on)
                retriggers_ += static_cast<int>(owesZero_.count(key));
        });
    }
    void end(size_t index)
    {
        const Note n = notes_[index];
        notes_.erase(notes_.begin() + static_cast<std::ptrdiff_t>(index));
        outNote(n, false);
        for (Note &other : notes_)
            other.cut |= n.out && other.place.port == n.place.port && other.place.channel == n.place.channel
                         && other.pitch + other.place.transpose == n.pitch + n.place.transpose;
    }
    void begin(const Note &n)
    {
        notes_.push_back(n);
        learn(n);
        hostNote(n, true);
        outNote(n, true);
    }
    /// The rule in this test's own words: two notes in a row agree, and with a transpose they differ in pitch.
    void learn(const Note &n)
    {
        Sound &s = soundOf(n);
        if (!n.out)
            s.proposed = {-1};
        else if (n.place == s.learned || (n.place == s.proposed && (n.place.transpose == 0 || n.pitch != s.proposedPitch))) {
            s.learned = n.place;
            s.proposed = {-1};
        } else if (!(n.place == s.proposed)) {
            s.proposed = n.place;
            s.proposedPitch = n.pitch;
        }
        for (Note &each : notes_)
            each.found |= each.instance == n.instance && each.out && each.place == s.learned;
    }
    void stop(size_t index)
    {
        hostNote(notes_[index], false);
        end(index);
    }
    bool padsHeld() const
    {
        return std::any_of(pads_.begin(), pads_.end(), [](const Pad &p) { return p.down && !p.lost; });
    }

    void press(int pad)
    {
        // Presses and their velocities, as in the velocity map.
        static constexpr std::array<std::pair<int, int>, 5> kPresses{{{214, 47}, {455, 67}, {651, 78}, {959, 91}, {1498, 106}}};
        const int instance = upTo(kInstances);
        const Sound &s = sounds_[static_cast<size_t>(instance)];
        if (orderly_ && !s.there)
            return;
        const auto [value, velocity] = kPresses[static_cast<size_t>(orderly_ ? upTo(5) : 2)];
        pads_[static_cast<size_t>(pad)] = {true, false, 0};
        rig_.press(pad, value);
        if (s.there)
            begin({instance, 40 + pad + (orderly_ ? 0 : upTo(2)), velocity, pad, false, s.place, s.output});
    }
    void lift(int pad)
    {
        pads_[static_cast<size_t>(pad)] = {};
        rig_.lift(pad);
        for (size_t n = notes_.size(); n-- > 0;)
            if (notes_[n].pad == pad)
                stop(n);
    }
    void pattern()
    {
        const int instance = upTo(kInstances);
        const Sound &s = sounds_[static_cast<size_t>(instance)];
        // Orderly: below the pads' notes, so that it is not taken for one, and each pitch once.
        const int pitch = orderly_ ? 10 + upTo(20) : 40 + upTo(20);
        const bool sounds = std::any_of(notes_.begin(), notes_.end(),
                                        [&](const Note &n) { return n.instance == instance && n.pitch == pitch; });
        if (s.there && !(orderly_ && sounds))
            begin({instance, pitch, 1 + upTo(127), -1, padsHeld(), s.place, s.output});
    }
    /// As an arp does.
    void retrigger()
    {
        if (notes_.empty())
            return;
        const auto index = static_cast<size_t>(upTo(static_cast<int>(notes_.size())));
        Note n = notes_[index];
        if (n.pad < 0)
            return;
        stop(index);
        n.unsure = pads_[static_cast<size_t>(n.pad)].lost && padsHeld();
        n.place = soundOf(n).place;
        n.out = soundOf(n).output;
        n.cut = n.found = false;
        begin(n);
    }
    void comeOrGo(int instance)
    {
        Sound &s = sounds_[static_cast<size_t>(instance)];
        for (size_t n = notes_.size(); n-- > 0;)
            if (notes_[n].instance == instance)  // Maschine ends its notes, but the plug-in does not hear that
                end(n);
        if (s.there)
            rig_.remove(instance);
        else
            rig_.engine.add(instance);
        s.there = !s.there;
        s.settings = {};
        s.learned = s.proposed = {-1};
        s.hostPressure.clear();
        s.hostNotes.clear();
        s.playing = false;
    }

    void anything()
    {
        const int pad = upTo(16), any = upTo(kInstances);
        Pad &p = pads_[static_cast<size_t>(pad)];
        Sound &s = sounds_[static_cast<size_t>(any)];
        const int what = upTo(400);
        const bool notesMayChange = !orderly_ || rig_.ms >= quietUntil_;
        if (what == 0)
            s.place = placeOf(1 + upTo(2), upTo(16));
        else if (what == 1)
            s.output = !s.output;
        else if (what <= 3 && s.there) {
            s.settings = {static_cast<Mode>(upTo(3)), upTo(7), upTo(51) / 100.0, upTo(2) * upTo(101), 74};
            rig_.engine.set(any, s.settings);
        } else if (what == 5) {
            if (!rig_.broken.erase(1))
                rig_.broken.insert(1);
        } else if (what == 6)
            rig_.engine.retryNow();
        else if (what == 7 && s.there) {
            s.playing = !s.playing;
            rig_.engine.setPlaying(any, s.playing);
        } else if (what == 8 && upTo(3) == 0) {
            rig_.engine.releaseAll(ns(rig_.ms));
            for (Pad &each : pads_)
                each.lost = each.down;
        } else if (what >= 110 && what < 120 && s.there) {
            const int pitch = orderly_ ? (upTo(2) ? 40 + upTo(16) : 10 + upTo(20)) : 40 + upTo(20), value = upTo(128);
            sendHost([this, any, pitch, value] {
                if (!sounds_[static_cast<size_t>(any)].there)
                    return;
                sounds_[static_cast<size_t>(any)].hostPressure[pitch] = value;
                rig_.engine.onHostPressure(any, pitch, value);
            });
        } else if (what >= 120 && p.down) {
            p.value = upTo(4096);
            rig_.pressure(pad, p.value);
        } else if (notesMayChange && (what == 4 || (what > 8 && what < 110))) {
            quietUntil_ = rig_.ms + 50;
            if (what == 4)
                comeOrGo(any);
            else if (what < 60)
                p.down ? lift(pad) : press(pad);
            else if (what < 75)
                pattern();
            else if (what < 95)
                retrigger();
            else if (!notes_.empty())
                stop(static_cast<size_t>(upTo(static_cast<int>(notes_.size()))));
        }
    }

    void repair()
    {
        rig_.broken.clear();
        rig_.engine.retryNow();
    }
    void step()
    {
        rig_.ms += 2;
        while (!coming_.empty() && coming_.begin()->first <= rig_.ms) {
            const std::function<void()> event = coming_.begin()->second;
            coming_.erase(coming_.begin());
            event();
        }
        rig_.tick();
        for (; checked_ < rig_.all.size(); ++checked_) {
            const MidiMsg &m = rig_.all[checked_].second;
            if (valueOf(m) == 0) {
                owesZero_.erase(keyOf(m));
                continue;
            }
            ++raised_;
            const bool poly = (m.status & 0xF0) == 0xA0;
            withoutZero_ += static_cast<int>(owesZero_.count(keyOf(m)));
            misplaced_ += sounding_[poly ? keyOf(m) : Key(m.port, 0xD0 | (m.status & 15), 0)] <= 0;
        }
    }

    /// Nothing has moved for a while. What should every synth have?
    void compare()
    {
        struct Expected {
            int value = 0, atMost = 0;
        };
        std::map<Key, Expected> expected;
        for (const auto &[key, value] : rig_.synth)
            expected[key];
        for (const Note &n : notes_) {
            const Sound &s = soundOf(n);
            if (!n.found || s.learned.port != n.place.port || s.learned.channel != n.place.channel)
                continue;
            const auto byPad = [&](const Pad &p) {
                return p.down && !p.lost ? curved(s.settings.curve, s.settings.start, p.value) : 0;
            };
            const auto host = s.hostPressure.find(n.pitch);
            int value = host == s.hostPressure.end() ? 0 : host->second, atMost = value;
            if (n.unsure)
                for (const Pad &p : pads_)
                    atMost = std::max(atMost, byPad(p));
            else if (n.pad >= 0)
                atMost = value = std::max(value, byPad(pads_[static_cast<size_t>(n.pad)]));
            const Mode mode = s.settings.mode;
            Expected &e = expected[Key(n.place.port, (mode == Mode::Poly ? 0xA0 : mode == Mode::Channel ? 0xD0 : 0xB0) | n.place.channel,
                                       mode == Mode::Poly ? n.pitch + n.place.transpose : mode == Mode::Channel ? 0 : 74)];
            e.value = std::max(e.value, n.cut ? 0 : value);
            e.atMost = std::max(e.atMost, atMost);
        }
        for (const auto &[key, e] : expected) {
            const int is = rig_.synth[key];
            exact_ += e.value > 0 && e.value == e.atMost;
            wrong_ += is < e.value || is > e.atMost;
        }
    }

    std::mt19937 random_;
    const bool orderly_;
    Rig rig_;
    std::array<Sound, kInstances> sounds_;
    std::array<Pad, 16> pads_;
    std::vector<Note> notes_;
    std::multimap<double, std::function<void()>> coming_;  // events on their way to the Engine
    double hostUntil_ = 0, outUntil_ = 0, quietUntil_ = 0;
    std::map<Key, int> sounding_;  // started minus ended, as the Engine was told
    std::set<Key> owesZero_;       // all notes there have ended, and the synth still has their pressure
    size_t checked_ = 0;
    int raised_ = 0, misplaced_ = 0, withoutZero_ = 0, retriggers_ = 0, exact_ = 0, wrong_ = 0;
};

} // namespace

int main(int argc, char **argv)
{
    // build.sh passes the plug-in's path; a number instead means that many seeds.
    const int asked = argc > 1 ? std::atoi(argv[1]) : 0;
    const unsigned seeds = asked > 0 ? static_cast<unsigned>(asked) : 20;
    int exact = 0, retriggers = 0;
    for (unsigned seed = 1; seed <= seeds; ++seed)
        for (const bool orderly : {false, true}) {
            const int before = checkFailures;
            Soak soak(seed, orderly);
            soak.run();
            exact += soak.exact();
            retriggers += soak.retriggers();
            if (checkFailures != before)
                printf("  seed %u, %s\n", seed, orderly ? "orderly" : "wild");
        }
    CHECK(exact > 100 * static_cast<int>(seeds) && retriggers > 10 * static_cast<int>(seeds));
    printf("soak_test: %d values compared, %d retriggers that needed a 0 first\n", exact, retriggers);
    printf("soak_test: %d failed\n", checkFailures);
    return checkExit();
}
