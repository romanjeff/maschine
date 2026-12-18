// The Hub's thread: takes the pads, the notes and the knobs, and runs the Engine with them.
#include "io/Hub.h"

#include "core/Engine.h"
#include "io/Card.h"
#include "io/NoteLog.h"
#include "io/PadSource.h"
#include "io/SpinGuard.h"
#include "io/ThreadSetup.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <exception>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <variant>
#include <vector>

namespace touchingpads {

namespace {

constexpr int kPriority = 5;  // modest real-time priority, far below audio
constexpr int kMaxNotesPerWake = 1024;  // the whole queue, as for pressures
constexpr int kMaxPadEventsPerWake = 4096;
constexpr char kLeftWritable[] = "could not make libusb's table read-only again; the pads work all the same";
constexpr char kStaysHooked[] = "could not unhook libusb; the hook stays and only passes calls on";

/// At equal times in this order: a pad causes a note, and the host's note is the cause of the one that leaves.
using Event = std::variant<PadEvent, HostNote, HostPressure, OutNote>;

int64_t nsOf(const Event &event)
{
    return std::visit([](const auto &e) { return e.ns; }, event);
}

bool before(const Event &a, const Event &b)
{
    return std::pair(nsOf(a), a.index()) < std::pair(nsOf(b), b.index());
}

void feed(Engine &engine, const Event &event)
{
    if (const auto *pad = std::get_if<PadEvent>(&event))
        engine.onPad(*pad);
    else if (const auto *note = std::get_if<HostNote>(&event))
        engine.onHostNote(*note);
    else if (const auto *pressure = std::get_if<HostPressure>(&event))
        engine.onHostPressure(pressure->instance, pressure->pitch, pressure->value);
    else if (const auto *out = std::get_if<OutNote>(&event))
        engine.onOutNote(*out);
}

void look(NoteLog &log, const Event &event)
{
    if (const auto *pad = std::get_if<PadEvent>(&event))
        log.onPad(*pad);
    else if (const auto *note = std::get_if<HostNote>(&event))
        log.onHostNote(*note);
    else if (const auto *out = std::get_if<OutNote>(&event))
        log.onOutNote(*out);
}

} // namespace

/// An exception that leaves a thread ends Maschine. So whatever happens: libusb gets its pointer back, the log says
/// why, and the instances stay as they are, without pressure and MIDI.
void Hub::main()
{
    prepareThread("tp-hub");
    PadSource pads;
    try {
        run(pads);
        return;
    } catch (const std::exception &e) {
        log_.urgent("the MIDI thread has failed: %s", e.what());
    } catch (...) {
        log_.urgent("the MIDI thread has failed: unknown exception");
    }
    noMidi_ = true;
    pads.stop();
    link_.close();
    log_.urgent("no pressure, knobs or program changes until all TouchingPads are removed and loaded again; %s",
                pads.hooked() ? kStaysHooked : "libusb is as it was");
    waitForTheEnd();
}

/// After a failure. Instances still come and go, and the last one to go waits for this thread.
void Hub::waitForTheEnd()
{
    for (bool last = false; !last;) {
        last = !running_;
        for (Slot &slot : slots_)
            if (slot.state == kRemoving)
                slot.state = kFree;
        HostNote note;
        while (notes_.pop(note)) {}
        HostPressure pressure;
        while (pressures_.pop(pressure)) {}
        if (!last)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

/// True if the pads are being read.
bool Hub::startPads(PadSource &pads)
{
    const std::string off = ourFolder() + "/pads-off.txt";
    if (access(off.c_str(), F_OK) == 0) {
        log_.urgent("no pad pressure: switched off by pads-off.txt");
        return false;
    }
    log_.urgent("looking for the pads in libusb");  // the last line if that should end Maschine
    std::string why;
    const bool on = pads.start(why);
    if (on)
        log_.urgent("pad pressure: on");
    else
        log_.urgent("no pad pressure: %s", why.c_str());
    if (pads.leftWritable())
        log_.urgent(kLeftWritable);
    return on;
}

void Hub::run(PadSource &pads)
{
    sched_param priority{};
    priority.sched_priority = kPriority;
    const int refused = pthread_setschedparam(pthread_self(), SCHED_FIFO, &priority);
    if (refused)
        useNormalPriority();  // else it would keep that of the thread that started it, perhaps above audio
    log_.urgent("MIDI thread: %s; real-time priority: %s", schedulingOfThisThread().c_str(),
                refused ? strerror(refused) : "granted");
    noMidi_ = !link_.open();
    const bool padsOn = startPads(pads);
    const bool writableAtStart = pads.leftWritable();
    uint64_t padEvents = 0;

    Engine engine;
    NoteLog noteLog(log_);
    SpinGuard spin;
    bool toldSpin = false;
    std::array<Watched, kMaxInstances> watched{};
    std::array<int, kMaxInstances> states{};
    std::vector<Event> in;
    std::vector<OutNote> out;
    std::vector<MidiMsg> messages;
    uint32_t scansSeen = link_.scans();
    uint32_t droppedSeen = dropped_, padsDroppedSeen = 0;
    stats_ = {};
    stats_.write(log_, nowNs(), engine.destinations().counts(), link_.noteOns(), false);
    for (bool last = false; !last;) {
        last = !running_;
        const int64_t start = nowNs();
        if (!last)
            link_.wait(kWakeMs);
        const int64_t woke = nowNs();
        // Before the notes: whatever an instance pushed before its removal is then in the queue already.
        for (int i = 0; i < kMaxInstances; ++i)
            states[i] = slots_[i].state;

        for (int i = 0; i < kMaxInstances; ++i)
            if (states[i] == kActive) {
                engine.add(i);  // does nothing if it is there
                take(i, engine, watched[i]);
                engine.set(i, settingsFrom([&](Param id) { return slots_[i].knobs[id].load().value; },
                                           watched[i].out.pressureCc()));
            }

        in.clear();
        out.clear();
        // Pressure first: the note it belongs to is then in the queue of notes by now.
        HostPressure pressure;
        for (int n = 0; n < kMaxNotesPerWake && pressures_.pop(pressure); ++n)
            if (states[pressure.instance] == kActive)
                in.push_back(pressure);
        HostNote note;
        for (int n = 0; n < kMaxNotesPerWake && notes_.pop(note); ++n)
            if (states[note.instance] == kActive)
                in.push_back(note);
        link_.poll(out, nowNs());
        in.insert(in.end(), out.begin(), out.end());
        // After the notes were taken: a press is then nearly always here before its note is matched.
        if (last)
            pads.stop();
        int64_t lastPadNs = 0;
        PadEvent padEvent;
        for (int n = 0; n < kMaxPadEventsPerWake && pads.pop(padEvent); ++n) {
            in.push_back(padEvent);
            lastPadNs = padEvent.ns;
            ++padEvents;
            stats_.presses += padEvent.type <= 1;
        }
        stats_.padReports = pads.taken();
        std::stable_sort(in.begin(), in.end(), before);
        for (const Event &event : in) {
            feed(engine, event);
            look(noteLog, event);
            if (const auto *its = std::get_if<HostNote>(&event); its && its->on)
                ++stats_.hostNotes[static_cast<size_t>(its->instance)];
        }
        for (int i = 0; i < kMaxInstances; ++i)  // read after the notes, so it is never older than what they say
            if (states[i] == kActive)
                engine.setPlaying(i, slots_[i].playing);
        if (const uint32_t dropped = pads.dropped(); padsOn && dropped != padsDroppedSeen) {
            log_.urgent("pad queue full, reports dropped: %u", dropped - padsDroppedSeen);
            padsDroppedSeen = dropped;
            // Perhaps a release was among them, and the pad would stay held. The queue was full, so what was
            // read before the loss is in the Engine; a pad pressed since then is let go too, to be safe.
            engine.releaseAll(lastPadNs ? lastPadNs : nowNs());
        }
        // A leaving instance's notes are forgotten below, so they are not waited for.
        const int64_t now = nowNs();
        const bool leaving = std::find(states.begin(), states.end(), kRemoving) != states.end();
        const std::vector<PadMatcher::Decided> decided = engine.takeDecided(last || leaving ? INT64_MAX : now);
        if (padsOn)
            noteLog.decided(decided, [&](int pressValue) { return engine.expectedVelocity(pressValue); }, now, last);
        engine.settleNotes(now - NoteLog::kSearchNs);
        noteLog.unmatched(engine.takeHostAlone(), engine.takeOutAlone(), now, last);

        if (const uint32_t scans = link_.scans(); scans != scansSeen) {
            scansSeen = scans;
            engine.retryNow();
            for (Watched &w : watched)
                w.out.retryNow();
        }
        for (int i = 0; i < kMaxInstances; ++i) {
            if (states[i] == kActive) {
                report(i, engine.destinations(), watched[i]);
                PresetOut::Positions positions;
                std::transform(slots_[i].knobs.begin(), slots_[i].knobs.end(), positions.begin(), [](const auto &k) { return k.load(); });
                watched[i].out.setPlace(watched[i].destination, watched[i].there && watched[i].destination.known(), now);
                watched[i].out.read(positions, now);
            } else if (states[i] == kRemoving) {
                engine.remove(i, messages);
                deliver(messages, engine);
                watched[i] = {};
                slots_[i].state = kFree;
            }
        }
        // To one synth: the zeros of ended notes, what the presets and knobs send, then the moving pressure.
        const auto zeros = static_cast<std::ptrdiff_t>(engine.tick(now, messages));
        std::vector<MidiMsg> pressures(messages.begin() + zeros, messages.end());
        messages.erase(messages.begin() + zeros, messages.end());
        deliver(messages, engine);
        sendPresets(states, watched, now);
        deliver(pressures, engine);
        if (const uint32_t dropped = dropped_; dropped != droppedSeen) {
            log_.urgent("note queue full, notes dropped: %u", dropped - droppedSeen);
            droppedSeen = dropped;
        }
        stats_.write(log_, now, engine.destinations().counts(), link_.noteOns(), last);
        const int64_t end = nowNs();
        stats_.turn(end - woke, woke - start - kWakeMs * 1'000'000LL);
        if (!last && spin.mustSleep(woke - start)) {
            if (!std::exchange(toldSpin, true))
                log_.urgent("the MIDI input does not wait any more: the thread sleeps by itself from now on");
            std::this_thread::sleep_for(std::chrono::milliseconds(kWakeMs));
        }
    }
    finish(engine);
    if (padsOn)
        log_.line("pad events: %llu, reports dropped: %u", static_cast<unsigned long long>(padEvents), pads.dropped());
    if (pads.leftWritable() && !writableAtStart)
        log_.urgent(kLeftWritable);
    if (pads.hooked())
        log_.urgent("%s", kStaysHooked);
    link_.close();
    log_.urgent("TouchingPads stopped");
}

} // namespace touchingpads
