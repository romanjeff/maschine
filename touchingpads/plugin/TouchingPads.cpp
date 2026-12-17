// TouchingPads: a silent VST3 instrument. It makes no sound: it sends pad pressure and CCs to hardware synths.
// This file holds the plug-in shell and its 33 knobs; the work happens in core/ and io/.
#include "core/Events.h"
#include "core/SavedPlace.h"
#include "core/Settings.h"
#include "io/Hub.h"
#include "io/PresetList.h"
#include "plugin/KnobText.h"

#include "vst/State.h"

#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace touchingpads {

const FUID kClassId(0x6A6E0EDD, 0x6A424C91, 0xB23A6CC0, 0x98EE8894);
constexpr uint32_t kStateMagic = lab::vst::stateMagic('T', 'P', 'A', 'D');
constexpr uint32_t kStateVersion = 1;

// A preset moves the knobs Pressure mode and Program send. Still to be seen on the device: does Maschine show that
// when it happens within setParamNormalized?
constexpr bool kPresetMovesKnobs = true;

constexpr int64_t kRepeatNs = 2'000'000'000;  // after loading a project, how long its host may repeat the values

static_assert(std::is_same_v<std::underlying_type_t<Param>, ParamID>);

int to7bit(float v) { return static_cast<int>(std::lround(clampUnit(v) * 127.0)); }

class Plugin : public SingleComponentEffect
{
public:
    Plugin()
    {
        for (ParamID i = 0; i < kNumParams; ++i)
            values_[i] = normalizedOf(specOf(i).def, specOf(i).steps);
    }
    ~Plugin() override { leaveHub(); }
    static FUnknown *createInstance(void *) { return static_cast<IAudioProcessor *>(new Plugin); }

    tresult PLUGIN_API initialize(FUnknown *context) override
    {
        const tresult result = SingleComponentEffect::initialize(context);
        if (result != kResultOk)
            return result;
        addAudioOutput(STR16("Stereo Out"), SpeakerArr::kStereo);
        addEventInput(STR16("Event In"), 16);
        for (ParamID i = 0; i < kNumParams; ++i) {
            const Spec spec = specOf(i);
            String128 title;
            UString(title, 128).fromAscii(spec.title);
            // Output must be an ordinary editable parameter: Maschine hides read-only ones.
            parameters.addParameter(title, nullptr, spec.steps, normalizedOf(spec.def, spec.steps),
                                    ParameterInfo::kCanAutomate, i);
        }
        presets_ = {};
        presets_.readCard(messages_);
        usePreset(presets_.at(0));
        moveKnobs();  // a file on the card may have taken the place of the first preset
        return kResultOk;
    }

    tresult PLUGIN_API terminate() override
    {
        for (ParamID i = 0; i < kNumParams; ++i)  // the controller side goes with the base class; getState may still come
            if (const Parameter *parameter = parameters.getParameter(i))
                values_[i] = parameter->getNormalized();
        leaveHub();
        return SingleComponentEffect::terminate();
    }

    /// Joins the Hub at the first activation, not in initialize: a plug-in scan gets that far too.
    /// Stays in it when switched off, so that the learned destination is kept.
    tresult PLUGIN_API setActive(TBool state) override
    {
        if (const int instance = state && !joined_ ? Hub::get().add() : -1; instance >= 0) {
            joined_ = true;
            // The place and the preset first: a mode that the knobs bring must not meet the old ones for a moment.
            // The place is that of a project that was loaded before the instance could join, if there was one.
            Hub::get().load(instance, loaded_, preset_);
            for (ParamID i = 0; i < kNumParams; ++i)
                Hub::get().loadKnob(instance, static_cast<int>(i), values_[i]);
            instance_ = instance;
            for (const std::string &message : messages_)
                Hub::get().log(message);
            messages_.clear();
        }
        refused_ = state && !joined_;  // no room; the next activation tries again
        return SingleComponentEffect::setActive(state);
    }

    tresult PLUGIN_API setBusArrangements(SpeakerArrangement *, int32 numIns, SpeakerArrangement *outputs,
                                          int32 numOuts) override
    {
        if (numIns == 0 && numOuts == 1 && outputs[0] == SpeakerArr::kStereo)
            return SingleComponentEffect::setBusArrangements(nullptr, 0, outputs, 1);
        return kResultFalse;
    }

    tresult PLUGIN_API canProcessSampleSize(int32 size) override { return size == kSample32 ? kResultTrue : kResultFalse; }

    tresult PLUGIN_API process(ProcessData &data) override
    {
        readParameters(data.inputParameterChanges);
        readNotes(data);
        for (int32 b = 0; b < data.numOutputs; ++b) {
            AudioBusBuffers &bus = data.outputs[b];
            for (int32 c = 0; c < bus.numChannels; ++c)
                if (bus.channelBuffers32 && bus.channelBuffers32[c])
                    std::fill_n(bus.channelBuffers32[c], std::max<int32>(0, data.numSamples), 0.f);
            bus.silenceFlags = (uint64{1} << bus.numChannels) - 1;
        }
        return kResultOk;
    }

    // ------------------------------------------------------------------ controller side (UI thread)

    tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue value) override
    {
        if (id == kPreset) {
            const int position = stepOf(value, specOf(kPreset).steps);
            // What the project said, right after loading it: the host repeats it, but the preset has another place on
            // this list. Any other turn of the knob ends that, and so does a little time.
            if (position != stepOf(getParamNormalized(kPreset), specOf(kPreset).steps) && position != repeated_)
                repeated_ = -1;
            if (position == repeated_ && nowNs() < repeatedUntilNs_) {
                showValues();
                return kResultTrue;
            }
            // Only a real change of preset moves other knobs: a host may repeat the current value after setState,
            // and that must not overwrite the saved Pressure mode.
            if (const PresetPtr &preset = presets_.at(position); preset != preset_) {
                SingleComponentEffect::setParamNormalized(id, value);
                turnTo(preset);
                return kResultTrue;
            }
        }
        return SingleComponentEffect::setParamNormalized(id, value);
    }

    tresult PLUGIN_API getParamStringByValue(ParamID id, ParamValue value, String128 string) override
    {
        if (id >= kNumParams)
            return kResultFalse;
        const std::string text = id == kPreset   ? presets_.at(stepOf(value, specOf(kPreset).steps))->name
                                 : id == kOutput ? shownOutput()
                                                 : knobTextOf(id, value, *preset_);
        UString(string, 128).fromAscii(text.c_str());
        return kResultOk;
    }

    /// The knobs, then where the notes go and the preset text (core/SavedPlace.h). An invalid state changes nothing.
    tresult PLUGIN_API setState(IBStream *state) override
    {
        std::array<double, kNumParams> loaded{};
        for (ParamID i = 0; i < kNumParams; ++i)
            loaded[i] = normalizedOf(specOf(i).def, specOf(i).steps);
        uint32_t version = 0;
        SavedTail tail;
        if (!state || !lab::vst::readState(state, kStateMagic, version, loaded) || version != kStateVersion
            || !readTail(state, tail))
            return kResultFalse;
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
            tellNames();
        return kResultOk;
    }

    tresult PLUGIN_API getState(IBStream *state) override
    {
        std::array<double, kNumParams> values{};
        // From the controller side: a knob turned before the host's next process() is not in values_ yet.
        // After terminate() there is none, and values_ has what the controller had.
        for (ParamID i = 0; i < kNumParams; ++i)
            values[i] = parameters.getParameter(i) ? parameters.getParameter(i)->getNormalized() : values_[i].load();
        if (!state || !lab::vst::writeState(state, kStateMagic, kStateVersion, values))
            return kResultFalse;
        const std::vector<uint8_t> tail = encodeTail({joined_ ? Hub::get().savedPlace(instance_) : loaded_,
                                                      unread_.empty() ? preset_->text : unread_});
        int32 written = 0;
        return state->write(const_cast<uint8_t *>(tail.data()), static_cast<int32>(tail.size()), &written) == kResultOk
                       && written == static_cast<int32>(tail.size())
                   ? kResultOk
                   : kResultFalse;
    }

    OBJ_METHODS(Plugin, SingleComponentEffect)
    REFCOUNT_METHODS(SingleComponentEffect)

private:
    std::string shownOutput() const
    {
        if (joined_)
            return Hub::get().outputText(instance_);
        if (refused_)
            return "no MIDI";
        // A project's place. Nobody has looked for its port yet, so nothing is said about that.
        return loaded_.empty() ? "play a note" : placeText(loaded_, true);
    }

    /// What follows the knobs: as much as there can be, then judged by decodeTail.
    static bool readTail(IBStream *state, SavedTail &tail)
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

    void readParameters(IParameterChanges *changes)
    {
        const int32 n = changes ? changes->getParameterCount() : 0;
        for (int32 i = 0; i < n; ++i) {
            IParamValueQueue *queue = changes->getParameterData(i);
            const int32 points = queue ? queue->getPointCount() : 0;
            if (!queue || queue->getParameterId() >= kNumParams || points == 0)
                continue;
            int32 offset = 0;
            ParamValue value = 0.0;
            if (queue->getPoint(points - 1, offset, value) == kResultOk) {
                values_[queue->getParameterId()] = value;
                if (instance_ >= 0)  // the Hub exists then: the audio thread must not be the one to create it
                    Hub::get().setKnob(instance_, static_cast<int>(queue->getParameterId()), value);
            }
        }
    }

    void readNotes(const ProcessData &data)
    {
        const int instance = instance_;
        if (instance < 0)
            return;
        const bool playing = data.processContext && (data.processContext->state & ProcessContext::kPlaying);
        Hub::get().setPlaying(instance, playing);
        const int32 n = data.inputEvents ? data.inputEvents->getEventCount() : 0;
        HostNote note{};
        note.ns = nowNs();  // one time for the whole block
        note.instance = instance;
        note.playing = playing;
        for (int32 i = 0; i < n; ++i) {
            Event e{};
            if (data.inputEvents->getEvent(i, e) != kResultOk)
                continue;
            int pitch = 0;
            if (e.type == Event::kNoteOnEvent) {
                pitch = e.noteOn.pitch;
                note.velocity = static_cast<uint8_t>(to7bit(e.noteOn.velocity));
                note.on = note.velocity > 0;
            } else if (e.type == Event::kNoteOffEvent) {
                pitch = e.noteOff.pitch;
                note.velocity = static_cast<uint8_t>(to7bit(e.noteOff.velocity));
                note.on = false;
            } else {
                if (Hub::kForwardHostPressure && e.type == Event::kPolyPressureEvent && e.polyPressure.pitch >= 0
                    && e.polyPressure.pitch <= 127)
                    Hub::get().pushPressure({note.ns, instance, static_cast<uint8_t>(e.polyPressure.pitch),
                                             static_cast<uint8_t>(to7bit(e.polyPressure.pressure))});
                continue;
            }
            if (pitch < 0 || pitch > 127)
                continue;
            note.pitch = static_cast<uint8_t>(pitch);
            Hub::get().pushNote(note);
        }
    }

    void leaveHub()
    {
        if (!joined_)
            return;
        const int instance = instance_.exchange(-1);
        loaded_ = Hub::get().savedPlace(instance);  // what getState saves from now on
        Hub::get().remove(instance);
        joined_ = false;
    }

    /// The preset that a project means: the one whose text it has, or without a usable text the one at the position of
    /// its Preset knob. Moves that position to where the preset is on this list.
    const PresetPtr &loadPreset(const std::string &text, double &knob)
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

    /// From now on the knobs have this preset's names and texts. The host does not know yet: see tellNames.
    void usePreset(PresetPtr preset)
    {
        preset_ = std::move(preset);
        for (ParamID i = 0; i < kMaxKnobs; ++i)
            if (Parameter *knob = parameters.getParameter(kFirstCc + i))
                UString(knob->getInfo().title, 128).fromAscii(i < preset_->knobs.size() ? preset_->knobs[i].name.c_str() : "-");
    }

    void tellNames()
    {
        if (componentHandler)
            componentHandler->restartComponent(kParamTitlesChanged | kParamValuesChanged);
    }

    /// The host shows a value that was not taken: it has to ask for the real one.
    void showValues()
    {
        if (!componentHandler || showingValues_)  // it may set values again while it does so
            return;
        showingValues_ = true;
        componentHandler->restartComponent(kParamValuesChanged);
        showingValues_ = false;
    }

    /// The user has turned the Preset knob. The screen changes at once, the Hub waits until the knob has come to rest.
    void turnTo(const PresetPtr &preset)
    {
        unread_.clear();
        usePreset(preset);
        if (joined_)
            Hub::get().turnPreset(instance_, preset_);
        moveKnobs();
        tellNames();
    }

    void moveKnobs()
    {
        if (!kPresetMovesKnobs)
            return;
        moveKnob(kPressureMode, static_cast<int>(preset_->pressure));
        moveKnob(kProgramSend, preset_->programSend);
    }

    /// Sets a knob as a user would, except that the Hub knows that it was not one: switching Program send to Yes by
    /// hand sends the program, a preset does not.
    void moveKnob(ParamID id, int step)
    {
        const double value = normalizedOf(step, specOf(id).steps);
        const bool moves = getParamNormalized(id) != value;
        values_[id] = value;
        if (joined_)
            Hub::get().loadKnob(instance_, static_cast<int>(id), value);
        SingleComponentEffect::setParamNormalized(id, value);
        if (moves && componentHandler) {
            beginEdit(id);
            performEdit(id, value);
            endEdit(id);
        }
    }

    void log(const std::string &message)
    {
        if (joined_)
            Hub::get().log(message);
        else
            messages_.push_back(message);  // there is no log before the instance joins the Hub
    }

    std::array<std::atomic<double>, kNumParams> values_{};
    std::atomic<int> instance_{-1};  // the Hub's number for this instance
    SavedPlace loaded_;     // UI thread: the place of the project, until the Hub has a better one; then the last one it had
    PresetList presets_;                  // UI thread
    PresetPtr preset_ = presets_.at(0);   // UI thread: the one in use, never null
    std::string unread_;  // UI thread: the project's preset text if it cannot be read, kept for a version that can
    int repeated_ = -1;   // UI thread: the position in the project, if its preset has another one here
    int64_t repeatedUntilNs_ = 0;  // UI thread: until then it counts as the host's repeat of it, not as a turn
    bool showingValues_ = false;   // UI thread
    std::vector<std::string> messages_;   // UI thread: for the log, until there is one
    bool joined_ = false;            // UI thread: the Hub has given this instance a number
    bool refused_ = false;           // UI thread: it had none left
};

} // namespace touchingpads

BEGIN_FACTORY_DEF("Maschine Lab", "", "")

DEF_CLASS2(INLINE_UID_FROM_FUID(touchingpads::kClassId), PClassInfo::kManyInstances, kVstAudioEffectClass, "TouchingPads",
           0, "Instrument|Synth", LAB_PLUGIN_VERSION, kVstVersionString, touchingpads::Plugin::createInstance)

END_FACTORY
