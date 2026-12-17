// The Hub's thread: takes the pads, the notes and the knobs, and runs the Engine with them.
#include "io/Hub.h"

#include "core/Engine.h"
#include "io/PadSource.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace touchingpads {

namespace {

constexpr int kPriority = 5;  // modest real-time priority, far below audio
constexpr int kMaxNotesPerWake = 1024;  // the whole queue, as for pressures
constexpr int kMaxPadEventsPerWake = 4096;
constexpr char kLeftWritable[] = "could not make libusb's table read-only again; the pads work all the same";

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

/// Logs which pad each note got, for checks on the device: at most 4 lines a second.
class PadLog {
public:
    void write(const std::vector<PadMatcher::Decided> &decided, Log &log, int64_t now, bool last)
    {
        for (const PadMatcher::Decided &d : decided)
            add(d.note, d.pad);
        if (text_.empty() || (now < next_ && !last))
            return;
        if (left_ > 0)
            log.line("notes to pads:%s and %d more", text_.c_str(), left_);
        else
            log.line("notes to pads:%s", text_.c_str());
        text_.clear();
        left_ = 0;
        next_ = now + 250'000'000;
    }

private:
    /// instance:pitch velocity>pad
    void add(const HostNote &n, int pad)
    {
        if (text_.size() > 140) {  // a log line holds 199
            ++left_;
            return;
        }
        const std::string name = pad == PadMatcher::kNoPad ? "none" : pad == PadMatcher::kHardest ? "hardest" : std::to_string(pad);
        text_ += (text_.empty() ? " " : ", ") + std::to_string(n.instance) + ":" + std::to_string(n.pitch) + " v"
                 + std::to_string(n.velocity) + ">" + name;
    }

    std::string text_;
    int left_ = 0;  // notes that did not fit
    int64_t next_ = 0;
};

} // namespace

void Hub::main()
{
    sched_param priority{};
    priority.sched_priority = kPriority;
    const int refused = pthread_setschedparam(pthread_self(), SCHED_FIFO, &priority);
    log_.line("TouchingPads started, real-time priority: %s", refused ? strerror(refused) : "granted");
    noMidi_ = !link_.open();

    PadSource pads;
    std::string why;
    const bool padsOn = pads.start(why);
    if (padsOn)
        log_.line("pad pressure: on");
    else
        log_.line("no pad pressure: %s", why.c_str());
    const bool writableAtStart = pads.leftWritable();
    if (writableAtStart)
        log_.line(kLeftWritable);
    uint64_t padEvents = 0;

    Engine engine;
    PadLog padLog;
    std::array<Watched, kMaxInstances> watched{};
    std::array<int, kMaxInstances> states{};
    std::vector<Event> in;
    std::vector<OutNote> out;
    std::vector<MidiMsg> messages;
    uint32_t scansSeen = link_.scans();
    uint32_t droppedSeen = dropped_, padsDroppedSeen = 0;
    for (bool last = false; !last;) {
        last = !running_;
        if (!last)
            link_.wait(kWakeMs);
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
        }
        std::stable_sort(in.begin(), in.end(), before);
        for (const Event &event : in)
            feed(engine, event);
        for (int i = 0; i < kMaxInstances; ++i)  // read after the notes, so it is never older than what they say
            if (states[i] == kActive)
                engine.setPlaying(i, slots_[i].playing);
        if (const uint32_t dropped = pads.dropped(); padsOn && dropped != padsDroppedSeen) {
            log_.line("pad queue full, reports dropped: %u", dropped - padsDroppedSeen);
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
            padLog.write(decided, log_, now, last);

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
            log_.line("note queue full, notes dropped: %u", dropped - droppedSeen);
            droppedSeen = dropped;
        }
    }
    finish(engine);
    if (padsOn)
        log_.line("pad events: %llu, reports dropped: %u", static_cast<unsigned long long>(padEvents), pads.dropped());
    if (pads.leftWritable() && !writableAtStart)
        log_.line(kLeftWritable);
    if (pads.hooked())
        log_.line("could not unhook libusb; the hook stays and only passes calls on");
    link_.close();
    log_.line("TouchingPads stopped");
}

} // namespace touchingpads
