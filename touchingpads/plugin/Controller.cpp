// The controller side: knobs, what the screen shows for them, presets and the state. See Plugin.h for the mutex.
#include "plugin/Plugin.h"

#include "core/Events.h"
#include "io/Hub.h"
#include "plugin/Guarded.h"
#include "plugin/KnobText.h"

#include "vst/State.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ustring.h"

#include <algorithm>
#include <unistd.h>
#include <utility>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace touchingpads {

namespace {

constexpr uint32_t kStateMagic = lab::vst::stateMagic('T', 'P', 'A', 'D');
constexpr uint32_t kStateVersion = 1;

// A preset moves the knobs Pressure mode and Program send. Still to be seen on the device: does Maschine show that
// when it happens within setParamNormalized?
constexpr bool kPresetMovesKnobs = true;

constexpr int64_t kRepeatNs = 2'000'000'000;  // after loading a project, how long its host may repeat the values

/// What follows the knobs: as much as there can be, then judged by decodeTail.
bool readTail(IBStream *state, SavedTail &tail)
{
    std::vector<uint8_t> bytes(kMaxTailBytes);
    size_t have = 0;
    for (int32 got = 1; got > 0 && have < bytes.size();) {
        got = 0;
        state->read(bytes.data() + have, static_cast<int32>(bytes.size() - have), &got);  // a short read is the end
        have += static_cast<size_t>(std::max<int32>(0, got));
    }
    return decodeTail({bytes.data(), have}, tail);
}

} // namespace

tresult PLUGIN_API Plugin::getParameterInfo(int32 index, ParameterInfo &info)
{
    return guarded([&] {
        const std::lock_guard lock(mutex_);  // for the titles
        entered(Entry::GetInfo);
        return SingleComponentEffect::getParameterInfo(index, info);
    });
}

ParamValue PLUGIN_API Plugin::getParamNormalized(ParamID id)
{
    return guarded<ParamValue>(0.0, [&] {
        const std::lock_guard lock(mutex_);
        entered(Entry::GetParam);
        return valueOf(id);
    });
}

tresult PLUGIN_API Plugin::setParamNormalized(ParamID id, ParamValue value)
{
    return guarded([&] {
        HostCalls calls;
        tresult result;
        {
            const std::lock_guard lock(mutex_);
            entered(Entry::SetParam);
            result = setParam(id, value, calls);
        }
        tell(calls);
        return result;
    });
}

tresult Plugin::setParam(ParamID id, ParamValue value, HostCalls &calls)
{
    if (id == kPreset) {
        const int position = stepOf(value, specOf(kPreset).steps);
        // What the project said, right after loading it: the host repeats it, but the preset has another place on
        // this list. Any other turn of the knob ends that, and so does a little time.
        if (position != stepOf(valueOf(kPreset), specOf(kPreset).steps) && position != repeated_)
            repeated_ = -1;
        if (position == repeated_ && nowNs() < repeatedUntilNs_) {
            // The host shows a value that was not taken: it has to ask for the real one. It may set values again
            // while it does so.
            if (!showingValues_)
                calls.changed = kParamValuesChanged;
            return kResultTrue;
        }
        // Only a real change of preset moves other knobs: a host may repeat the current value after setState,
        // and that must not overwrite the saved Pressure mode.
        if (const PresetPtr &preset = presets_.at(position); preset != preset_) {
            SingleComponentEffect::setParamNormalized(id, value);
            turnTo(preset, calls);
            return kResultTrue;
        }
    }
    return SingleComponentEffect::setParamNormalized(id, value);
}

tresult PLUGIN_API Plugin::getParamStringByValue(ParamID id, ParamValue value, String128 string)
{
    return guarded([&]() -> tresult {
        if (id >= kNumParams)
            return kResultFalse;
        std::string text;
        {
            const std::lock_guard lock(mutex_);
            entered(Entry::GetText);
            text = id == kPreset   ? presets_.at(stepOf(value, specOf(kPreset).steps))->name
                   : id == kOutput ? shownOutput()
                                   : knobTextOf(id, value, *preset_);
        }
        UString(string, 128).fromAscii(text.c_str());
        return kResultOk;
    });
}

/// The knobs, then where the notes go and the preset text (core/SavedPlace.h). An invalid state changes nothing.
tresult PLUGIN_API Plugin::setState(IBStream *state)
{
    return guarded([&]() -> tresult {
        std::array<double, kNumParams> loaded{};
        for (ParamID i = 0; i < kNumParams; ++i)
            loaded[i] = normalizedOf(specOf(i).def, specOf(i).steps);
        uint32_t version = 0;
        SavedTail tail;
        if (!state || !lab::vst::readState(state, kStateMagic, version, loaded) || version != kStateVersion
            || !readTail(state, tail))
            return kResultFalse;
        HostCalls calls;
        {
            const std::lock_guard lock(mutex_);
            entered(Entry::SetState);
            loaded_ = std::move(tail.place);
            const PresetPtr before = preset_;
            usePreset(loadPreset(tail.preset, loaded[kPreset]));
            if (joined_)  // before the knobs: a Hub wake between them must not send a new value to the old place
                Hub::get().load(instance_, loaded_, preset_);
            for (ParamID i = 0; i < kNumParams; ++i) {
                loaded[i] = clampUnit(loaded[i]);
                values_[i] = loaded[i];
                if (joined_)
                    Hub::get().loadKnob(instance_, static_cast<int>(i), loaded[i]);
                SingleComponentEffect::setParamNormalized(i, loaded[i]);  // not ours: it would move other knobs
            }
            if (preset_ != before || repeated_ >= 0)
                calls.changed = kParamTitlesChanged | kParamValuesChanged;
        }
        tell(calls);
        return kResultOk;
    });
}

tresult PLUGIN_API Plugin::getState(IBStream *state)
{
    return guarded([&]() -> tresult {
        std::array<double, kNumParams> values{};
        std::vector<uint8_t> tail;
        {
            const std::lock_guard lock(mutex_);
            entered(Entry::GetState);
            // From the controller side: a knob turned before the host's next process() is not in values_ yet.
            // After terminate() there is none, and values_ has what the controller had.
            for (ParamID i = 0; i < kNumParams; ++i)
                values[i] = parameters.getParameter(i) ? valueOf(i) : values_[i].load();
            tail = encodeTail({joined_ ? Hub::get().savedPlace(instance_) : loaded_, unread_.empty() ? preset_->text : unread_});
        }
        if (!state || !lab::vst::writeState(state, kStateMagic, kStateVersion, values))
            return kResultFalse;
        int32 written = 0;
        return state->write(tail.data(), static_cast<int32>(tail.size()), &written) == kResultOk
                       && written == static_cast<int32>(tail.size())
                   ? kResultOk
                   : kResultFalse;
    });
}

/// Without the mutex. Sets the knobs as a user would, and lets the host look again at what has changed.
void Plugin::tell(const HostCalls &calls)
{
    const IPtr<IComponentHandler> handler = componentHandler;
    if (!handler)
        return;
    for (const ParamID id : calls.edits) {
        ParamValue value;  // as it is now: another thread may have moved it since
        {
            const std::lock_guard lock(mutex_);
            value = valueOf(id);
        }
        handler->beginEdit(id);
        handler->performEdit(id, value);
        handler->endEdit(id);
    }
    if (!calls.changed)
        return;
    const bool onlyValues = calls.changed == kParamValuesChanged;
    const auto showing = [&](bool now) {
        const std::lock_guard lock(mutex_);
        showingValues_ = now;
    };
    if (onlyValues)
        showing(true);
    handler->restartComponent(calls.changed);
    if (onlyValues)
        showing(false);
}

void Plugin::entered(Entry entry)
{
    const auto tellThread = [this](Entry of, int thread) {
        if (const std::string line = threads_.called(of, thread); !line.empty())
            log((joined_ ? "instance " + std::to_string(instance_) + ": " : "") + line);
    };
    tellThread(entry, gettid());
    if (const int audio = audioThread_.load(std::memory_order_relaxed))
        tellThread(Entry::Process, audio);
}

ParamValue Plugin::valueOf(ParamID id) { return SingleComponentEffect::getParamNormalized(id); }

std::string Plugin::shownOutput() const
{
    if (joined_)
        return Hub::get().outputText(instance_);
    if (refused_)
        return "no MIDI";
    // A project's place. Nobody has looked for its port yet, so nothing is said about that.
    return loaded_.empty() ? "play two notes" : placeText(loaded_, true);
}

/// The preset that a project means: the one whose text it has, or without a usable text the one at the position of
/// its Preset knob. Moves that position to where the preset is on this list.
const PresetPtr &Plugin::loadPreset(const std::string &text, double &knob)
{
    const int saved = stepOf(knob, specOf(kPreset).steps);
    repeated_ = -1;
    unread_.clear();
    std::string error;
    const int position = presets_.load(text, error);
    if (position < 0) {
        unread_ = text;
        if (!error.empty())
            log("project's preset not used: " + error);
        return presets_.at(saved);
    }
    const PresetPtr &preset = presets_.at(position);
    if (presets_.at(saved) != preset) {
        repeated_ = saved;
        repeatedUntilNs_ = nowNs() + kRepeatNs;
        knob = normalizedOf(position, specOf(kPreset).steps);
    }
    return preset;
}

/// From now on the knobs have this preset's names and texts. The host does not know yet: see tell.
void Plugin::usePreset(PresetPtr preset)
{
    preset_ = std::move(preset);
    for (ParamID i = 0; i < kMaxKnobs; ++i)
        if (Parameter *knob = parameters.getParameter(kFirstCc + i))
            UString(knob->getInfo().title, 128).fromAscii(i < preset_->knobs.size() ? preset_->knobs[i].name.c_str() : "-");
}

/// The user has turned the Preset knob. The screen changes at once, the Hub waits until the knob has come to rest.
void Plugin::turnTo(const PresetPtr &preset, HostCalls &calls)
{
    unread_.clear();
    usePreset(preset);
    if (joined_)
        Hub::get().turnPreset(instance_, preset_);
    moveKnobs(calls);
    calls.changed = kParamTitlesChanged | kParamValuesChanged;
}

void Plugin::moveKnobs(HostCalls &calls)
{
    if (!kPresetMovesKnobs)
        return;
    moveKnob(kPressureMode, static_cast<int>(preset_->pressure), calls);
    moveKnob(kProgramSend, preset_->programSend, calls);
}

/// The Hub knows that it was not the user: switching Program send to Yes by hand sends the program, a preset does not.
void Plugin::moveKnob(ParamID id, int step, HostCalls &calls)
{
    const double value = normalizedOf(step, specOf(id).steps);
    if (valueOf(id) != value)
        calls.edits.push_back(id);
    values_[id] = value;
    if (joined_)
        Hub::get().loadKnob(instance_, static_cast<int>(id), value);
    SingleComponentEffect::setParamNormalized(id, value);
}

void Plugin::log(const std::string &message)
{
    if (joined_)
        Hub::get().log(message);
    else
        messages_.push_back(message);  // there is no log before the instance joins the Hub
}

} // namespace touchingpads
