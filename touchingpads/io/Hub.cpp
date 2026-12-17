#include "io/Hub.h"

#include "core/DestinationLearner.h"
#include "core/PadMatcher.h"
#include "io/PadSource.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <pthread.h>
#include <sched.h>
#include <vector>

namespace touchingpads {

namespace {

constexpr int kWakeMs = 2;
constexpr int64_t kRetryNs = 1'000'000'000;
constexpr int kPriority = 5;  // modest real-time priority, far below audio
constexpr int kMaxNotesPerWake = 1024;  // the whole queue
constexpr int kMaxPadEventsPerWake = 4096;
constexpr char kLeftWritable[] = "could not make libusb's table read-only again; the pads work all the same";

// TEMPORARY, to try out the learned destination; Task 7 replaces it by the preset's knobs.
constexpr int kTestKnob = 8;  // knob "CC 1"
constexpr int kTestCc = 79;   // filter resonance on Peak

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
    for (std::atomic<Knob> &k : slot->knobs)
        k.store(Knob{0.f, 1});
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

    PadMatcher matcher;
    PadLog padLog;
    std::vector<PadEvent> padsIn;

    DestinationLearner learner;
    std::array<Watched, kMaxInstances> watched{};
    std::array<int, kMaxInstances> states{};
    std::vector<HostNote> in;
    std::vector<OutNote> out;
    uint32_t droppedSeen = dropped_, padsDroppedSeen = 0;
    for (bool last = false; !last;) {
        last = !running_;
        if (!last)
            link_.wait(kWakeMs);
        // Before the notes: whatever an instance pushed before its removal is then in the queue already.
        for (int i = 0; i < kMaxInstances; ++i)
            states[i] = slots_[i].state;

        in.clear();
        out.clear();
        HostNote note;
        for (int n = 0; n < kMaxNotesPerWake && notes_.pop(note); ++n)
            if (states[note.instance] == kActive)
                in.push_back(note);
        link_.poll(out, nowNs());
        std::stable_sort(in.begin(), in.end(), [](const HostNote &a, const HostNote &b) { return a.ns < b.ns; });
        auto o = out.begin();
        for (const HostNote &h : in) {
            for (; o != out.end() && o->ns < h.ns; ++o)
                learner.onOutNote(*o);
            learner.onHostNote(h);
        }
        for (; o != out.end(); ++o)
            learner.onOutNote(*o);

        // After the notes were taken: a press is then nearly always here before its note is matched.
        if (last)
            pads.stop();
        padsIn.clear();
        PadEvent padEvent;
        for (int n = 0; n < kMaxPadEventsPerWake && pads.pop(padEvent); ++n)
            padsIn.push_back(padEvent);
        padEvents += padsIn.size();
        auto p = padsIn.begin();
        for (const HostNote &h : in) {
            for (; p != padsIn.end() && p->ns <= h.ns; ++p)
                matcher.onPad(*p);
            matcher.onNote(h);
        }
        for (; p != padsIn.end(); ++p)
            matcher.onPad(*p);
        if (const uint32_t dropped = pads.dropped(); padsOn && dropped != padsDroppedSeen) {
            log_.line("pad queue full, reports dropped: %u", dropped - padsDroppedSeen);
            padsDroppedSeen = dropped;
            // Perhaps a release was among them, and the pad would stay held. The queue was full, so what was
            // read before the loss is in padsIn; a pad pressed since then is let go too, to be safe.
            matcher.releaseAll(padsIn.empty() ? nowNs() : padsIn.back().ns);
        }
        // A leaving instance's notes are forgotten below, so they are not waited for.
        const int64_t now = nowNs();
        const bool leaving = std::find(states.begin(), states.end(), kRemoving) != states.end();
        const std::vector<PadMatcher::Decided> decided = matcher.takeDecided(last || leaving ? INT64_MAX : now);
        if (padsOn)
            padLog.write(decided, log_, now, last);

        for (int i = 0; i < kMaxInstances; ++i) {
            if (states[i] == kActive) {
                report(i, learner, watched[i]);
                sendKnob(slots_[i], watched[i]);
            } else if (states[i] == kRemoving) {
                learner.remove(i);
                matcher.remove(i);
                watched[i] = {};
                slots_[i].state = kFree;
            }
        }
        if (const uint32_t dropped = dropped_; dropped != droppedSeen) {
            log_.line("note queue full, notes dropped: %u", dropped - droppedSeen);
            droppedSeen = dropped;
        }
    }
    if (padsOn)
        log_.line("pad events: %llu, reports dropped: %u", static_cast<unsigned long long>(padEvents), pads.dropped());
    if (pads.leftWritable() && !writableAtStart)
        log_.line(kLeftWritable);
    if (pads.hooked())
        log_.line("could not unhook libusb; the hook stays and only passes calls on");
    link_.close();
    log_.line("TouchingPads stopped");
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
    const float unit = knob.value >= 0.f ? std::min(knob.value, 1.f) : 0.f;  // NaN becomes 0
    const int value = std::min(127, static_cast<int>(unit * 128.f));         // the step the knob shows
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
