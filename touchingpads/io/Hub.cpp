#include "io/Hub.h"

#include "core/Engine.h"
#include "io/PadSource.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <pthread.h>
#include <sched.h>
#include <utility>
#include <variant>
#include <vector>

namespace touchingpads {

namespace {

constexpr int kWakeMs = 2;
constexpr int64_t kRetryNs = 1'000'000'000;
constexpr int64_t kFinishNs = 500'000'000;  // enough for 200 zeros on one port
constexpr int64_t kFinishRetryNs = 30'000'000;
constexpr int kPriority = 5;  // modest real-time priority, far below audio
constexpr int kMaxNotesPerWake = 1024;  // the whole queue, as for pressures
constexpr int kMaxPadEventsPerWake = 4096;
constexpr char kLeftWritable[] = "could not make libusb's table read-only again; the pads work all the same";

// TEMPORARY, to try out the learned destination; Task 7 replaces it by the preset's knobs.
constexpr int kTestKnob = kFirstCc;
constexpr int kTestCc = 79;   // filter resonance on Peak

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

Hub &Hub::get()
{
    static Hub *const hub = new Hub;
    return *hub;
}

bool Hub::valid(int instance, int param)
{
    return instance >= 0 && instance < kMaxInstances && param >= 0 && param < kNumParams;
}

int Hub::add()
{
    const std::lock_guard lock(control_);
    const auto slot = std::find_if(slots_.begin(), slots_.end(), [](const Slot &s) { return s.state == kFree; });
    if (slot == slots_.end())
        return -1;
    {
        const std::lock_guard textLock(textMutex_);
        slot->text.clear();
    }
    for (int i = 0; i < kNumParams; ++i) {  // until the plug-in loads its own
        const Spec spec = specOf(static_cast<uint32_t>(i));
        slot->knobs[i].store(Knob{static_cast<float>(normalizedOf(spec.def, spec.steps)), 1});
    }
    slot->playing = false;
    if (users_ == 0) {
        running_ = true;
        noMidi_ = false;
        try {  // an exception must not reach Maschine
            log_.start();
            thread_ = std::thread([this] { main(); });
        } catch (const std::exception &) {
            running_ = false;
            log_.stop();
            return -1;
        }
    }
    ++users_;
    slot->state = kActive;
    return static_cast<int>(slot - slots_.begin());
}

void Hub::remove(int instance)
{
    const std::lock_guard lock(control_);
    if (!valid(instance) || slots_[instance].state != kActive)
        return;
    slots_[instance].state = kRemoving;  // the Hub thread frees it once it has forgotten the instance
    if (--users_ > 0)
        return;
    running_ = false;
    thread_.join();
    log_.stop();
}

void Hub::loadKnob(int instance, int param, double value)
{
    if (valid(instance, param))
        slots_[instance].knobs[param].store(Knob{static_cast<float>(value), 1});
}

void Hub::setKnob(int instance, int param, double value)
{
    if (!valid(instance, param))
        return;
    // A host may repeat a loaded value. That is no change, and the mark "loaded" must stay.
    std::atomic<Knob> &knob = slots_[instance].knobs[param];
    Knob old = knob.load();
    if (old.value != static_cast<float>(value))
        knob.compare_exchange_strong(old, Knob{static_cast<float>(value), 0});  // fails only if a project loads right now
}

bool Hub::pushNote(const HostNote &note)
{
    if (!valid(note.instance))
        return false;
    if (notes_.push(note))
        return true;
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return false;
}

bool Hub::pushPressure(const HostPressure &pressure)
{
    return kForwardHostPressure && valid(pressure.instance) && pressures_.push(pressure);
}

void Hub::setPlaying(int instance, bool playing)
{
    if (valid(instance))
        slots_[instance].playing = playing;
}

std::string Hub::outputText(int instance)
{
    if (!valid(instance) || noMidi_)
        return "no MIDI";
    const std::lock_guard lock(textMutex_);
    const std::string &text = slots_[instance].text;
    return text.empty() ? "play a note" : text;
}

// ------------------------------------------------------------------------------------ Hub thread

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
                engine.set(i, settingsFrom([&](Param id) { return slots_[i].knobs[id].load().value; }));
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
        }
        for (int i = 0; i < kMaxInstances; ++i) {
            if (states[i] == kActive) {
                report(i, engine.destinations(), watched[i]);
                sendKnob(slots_[i], watched[i]);
            } else if (states[i] == kRemoving) {
                engine.remove(i, messages);
                deliver(messages, engine);
                watched[i] = {};
                slots_[i].state = kFree;
            }
        }
        engine.tick(now, messages);
        deliver(messages, engine);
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

/// Sends and clears the messages. After a failure the rest for that port is not even tried.
void Hub::deliver(std::vector<MidiMsg> &messages, Engine &engine)
{
    std::vector<int> failed;
    for (const MidiMsg &m : messages)
        if (std::find(failed.begin(), failed.end(), m.port) != failed.end() || !link_.send(m)) {
            failed.push_back(m.port);
            engine.sendFailed(m, nowNs());
        }
    messages.clear();
}

/// All instances are gone: sends the zeros that still wait, so that no synth keeps its pressure.
void Hub::finish(Engine &engine)
{
    std::vector<MidiMsg> messages;
    std::vector<OutNote> ignored;
    std::vector<int> left;
    int64_t retryNs = 0;
    for (const int64_t end = nowNs() + kFinishNs;;) {
        const int64_t now = nowNs();
        if (now >= retryNs) {
            engine.retryNow();
            retryNs = now + kFinishRetryNs;
        }
        engine.tick(now, messages);
        deliver(messages, engine);
        left = engine.raisedPorts();
        const bool hope = std::any_of(left.begin(), left.end(), [this](int port) { return link_.isThere(port); });
        if (!hope || now >= end)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(kWakeMs));
        link_.poll(ignored, now);  // a port may go or return
        ignored.clear();
    }
    for (const int port : left)
        log_.line("pressure is left on '%s': it could not be set back to 0", link_.portName(port).c_str());
}

/// Publishes a changed destination for the Output knob, and logs it.
void Hub::report(int instance, const DestinationLearner &learner, Watched &w)
{
    const Destination d = learner.destination(instance);
    const int transpose = learner.transpose(instance);
    const int64_t delay = learner.delayNs(instance), distance = std::llabs(delay);
    const bool moved = d.port != w.destination.port || d.channel != w.destination.channel;
    if (moved || transpose != w.transpose || distance > w.largestDelayNs) {
        w.largestDelayNs = std::max(w.largestDelayNs, distance);
        if (d.known())
            log_.line("instance %d: '%s' ch %d, transpose %d; out note %.2f ms after the host's, at most %.2f ms apart so far",
                      instance, link_.portName(d.port).c_str(), d.channel + 1, transpose,
                      static_cast<double>(delay) / 1e6, static_cast<double>(w.largestDelayNs) / 1e6);
        else
            log_.line("instance %d: destination unclear", instance);
    }
    w.destination = d;
    w.transpose = transpose;
    w.textPending |= moved;
    if (moved)  // what the old synth missed is not meant for the new one
        w.unsent = w.sendFailed = false;
    if (!w.textPending)
        return;
    std::string text = d.known() ? link_.portName(d.port) + " ch " + std::to_string(d.channel + 1) : "";
    std::replace_if(text.begin(), text.end(), [](char c) { return c < 32 || c > 126; }, '?');
    if (const std::unique_lock lock(textMutex_, std::try_to_lock); lock) {  // else at the next wake
        slots_[instance].text = std::move(text);
        w.textPending = false;
    }
}

void Hub::sendKnob(Slot &slot, Watched &w)
{
    const Knob knob = slot.knobs[kTestKnob];
    const int value = stepOf(knob.value, specOf(kTestKnob).steps);
    if (value != w.lastCcValue)
        w.unsent = w.destination.known();
    if (knob.loaded)
        w.unsent = false;
    w.lastCcValue = value;
    if (!w.unsent)
        return;
    const int64_t now = nowNs();
    if (w.sendFailed && now < w.retryNs && link_.scans() == w.failedScan)
        return;
    w.sendFailed = !link_.send({w.destination.port, static_cast<uint8_t>(0xB0 | w.destination.channel), kTestCc,
                                static_cast<uint8_t>(value)});
    w.unsent = w.sendFailed;
    w.retryNs = now + kRetryNs;
    w.failedScan = link_.scans();
}

} // namespace touchingpads
