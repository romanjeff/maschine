// The Hub's instances, and what the plug-in calls: from the UI thread and from the audio thread.
#include "io/Hub.h"

#include "io/PinLibrary.h"

#include <algorithm>
#include <exception>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#ifndef TP_VERSION  // CMakeLists.txt sets both
#define TP_VERSION "?"
#define TP_GIT "?"
#endif

namespace touchingpads {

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
        slot->loaded = slot->published = {};
        slot->loads = 0;
        slot->publishedLoads = 0;
        slot->preset.reset();
        slot->presets = 0;
    }
    for (int i = 0; i < kNumParams; ++i) {  // until the plug-in loads its own
        const Spec spec = specOf(static_cast<uint32_t>(i));
        slot->knobs[i].store(KnobPosition{static_cast<float>(normalizedOf(spec.def, spec.steps)), 1});
    }
    slot->playing = false;
    if (users_ == 0) {
        running_ = true;
        noMidi_ = false;
        try {  // an exception must not reach Maschine
            log_.start();
            // Before the thread, so that it is the first line, whatever happens next.
            log_.urgent("TouchingPads %s (%s) started from %s", TP_VERSION, TP_GIT, pathOfThisLibrary().c_str());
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
    {
        const std::lock_guard textLock(textMutex_);
        slots_[instance].preset.reset();
    }
    if (--users_ > 0)
        return;
    running_ = false;
    thread_.join();
    log_.stop();
}

void Hub::turnPreset(int instance, PresetPtr preset)
{
    if (!valid(instance))
        return;
    Slot &slot = slots_[instance];
    const std::lock_guard lock(textMutex_);
    slot.preset = std::move(preset);
    slot.presetTurned = true;
    slot.presets = slot.presets + 1;
}

void Hub::log(const std::string &line)
{
    const std::lock_guard lock(control_);  // the log neither starts nor stops meanwhile
    if (users_ > 0)
        log_.line("%s", line.c_str());
}

void Hub::loadKnob(int instance, int param, double value)
{
    if (valid(instance, param))
        slots_[instance].knobs[param].store(KnobPosition{static_cast<float>(value), 1});
}

void Hub::setKnob(int instance, int param, double value)
{
    if (!valid(instance, param))
        return;
    // A host may repeat a loaded value. That is no change, and the mark "loaded" must stay.
    std::atomic<KnobPosition> &knob = slots_[instance].knobs[param];
    KnobPosition old = knob.load();
    if (old.value != static_cast<float>(value))
        knob.compare_exchange_strong(old, KnobPosition{static_cast<float>(value), 0});  // fails only if a project loads right now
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
    const Slot &slot = slots_[instance];
    if (unseen(slot))  // what was loaded is the latest, whatever the Hub thread last published
        return slot.loaded.empty() ? "play two notes" : placeText(slot.loaded, true);  // not looked for yet: no "(not connected)"
    return slot.text.empty() ? "play two notes" : slot.text;
}

} // namespace touchingpads
