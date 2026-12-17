// TouchingPads: a silent VST3 instrument. It makes no sound: it sends pad pressure and CCs to hardware synths.
// This file holds the plug-in shell and its 33 knobs; the work happens in core/ and io/.
#include "io/Hub.h"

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
#include <cstdio>
#include <string>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace touchingpads {

const FUID kClassId(0x6A6E0EDD, 0x6A424C91, 0xB23A6CC0, 0x98EE8894);
constexpr uint32_t kStateMagic = lab::vst::stateMagic('T', 'P', 'A', 'D');
constexpr uint32_t kStateVersion = 1;

// Step 6 of Task 1 (device check): does Maschine move the Pressure mode knob on screen when the
// Preset knob sets it from setParamNormalized? Task 7 keeps this if so.
constexpr bool kPresetMovesKnobs = true;

// Parameter IDs never change once a build has been used in a project. Knobs appear in this order,
// eight to a page: page 1 is Preset to Program send, pages 2-4 the CC knobs, page 5 Output.
enum Param : ParamID {
    kPreset, kPressureMode, kPressureCurve, kPressureStart, kSmoothing, kBank, kProgram, kProgramSend,
    kFirstCc, kLastCc = kFirstCc + 23,
    kOutput,
    kNumParams
};
static_assert(kNumParams == Hub::kNumParams);

enum PressureMode { kPoly, kChannel, kCc };

struct Spec { const char *title; int steps; int def; };  // steps: 0 for a continuous knob; def: a step number

Spec specOf(ParamID id)
{
    switch (id) {
    case kPreset: return {"Preset", 1, 0};          // placeholder list of two, replaced in Task 7
    case kPressureMode: return {"Pressure mode", 2, kPoly};
    case kPressureCurve: return {"Pressure curve", 6, 3};   // Linear
    case kPressureStart: return {"Pressure start", 50, 5};  // percent
    case kSmoothing: return {"Smoothing", 100, 25};         // Off, then ms
    case kBank: return {"Bank", 15, 0};
    case kProgram: return {"Program", 127, 0};
    case kProgramSend: return {"Program send", 1, 0};
    case kOutput: return {"Output", 0, 0};
    default: return {"-", 127, 0};                  // CC knobs, unused until a preset names them
    }
}

struct PresetEntry { const char *name; PressureMode mode; };
constexpr std::array<PresetEntry, 2> kPlaceholderPresets{{{"Poly synth", kPoly}, {"Mono synth", kChannel}}};
constexpr std::array<const char *, 3> kModeNames{{"Poly", "Channel", "CC"}};
constexpr std::array<const char *, 7> kCurveNames{{"Soft 3", "Soft 2", "Soft 1", "Linear", "Hard 1", "Hard 2", "Hard 3"}};

/// Limits a value to 0..1; NaN becomes 0.
double clampUnit(double v) { return v >= 0.0 ? std::min(v, 1.0) : 0.0; }
int to7bit(float v) { return static_cast<int>(std::lround(clampUnit(v) * 127.0)); }
/// A normalized value as a step number, the way VST3 maps discrete parameters.
int stepOf(double normalized, int steps) { return std::min(steps, static_cast<int>(clampUnit(normalized) * (steps + 1))); }
double normalizedOf(int step, int steps) { return steps > 0 ? static_cast<double>(step) / steps : 0.0; }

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
        return kResultOk;
    }

    tresult PLUGIN_API terminate() override
    {
        leaveHub();
        return SingleComponentEffect::terminate();
    }

    /// Joins the Hub at the first activation, not in initialize: a plug-in scan gets that far too.
    /// Stays in it when switched off, so that the learned destination is kept.
    tresult PLUGIN_API setActive(TBool state) override
    {
        if (const int instance = state && !joined_ ? Hub::get().add() : -1; instance >= 0) {
            joined_ = true;
            for (ParamID i = 0; i < kNumParams; ++i)
                Hub::get().loadKnob(instance, static_cast<int>(i), values_[i]);
            instance_ = instance;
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
        const tresult result = SingleComponentEffect::setParamNormalized(id, value);
        if (kPresetMovesKnobs && id == kPreset && !loadingState_) {
            // Only a real change of preset moves other knobs: a host may repeat the current value
            // after setState, and that must not overwrite the saved Pressure mode.
            const int preset = stepOf(value, specOf(kPreset).steps);
            if (preset != appliedPreset_) {
                appliedPreset_ = preset;
                setModeFromPreset(preset);
            }
        }
        return result;
    }

    tresult PLUGIN_API getParamStringByValue(ParamID id, ParamValue value, String128 string) override
    {
        if (id >= kNumParams)
            return kResultFalse;
        const int n = stepOf(value, specOf(id).steps);
        char text[128];
        switch (id) {
        case kPreset: snprintf(text, sizeof(text), "%s", kPlaceholderPresets[n].name); break;
        case kPressureMode: snprintf(text, sizeof(text), "%s", kModeNames[n]); break;
        case kPressureCurve: snprintf(text, sizeof(text), "%s", kCurveNames[n]); break;
        case kPressureStart: snprintf(text, sizeof(text), "%d %%", n); break;
        case kSmoothing:
            if (n == 0)
                snprintf(text, sizeof(text), "Off");
            else
                snprintf(text, sizeof(text), "%d ms", n);
            break;
        case kBank: snprintf(text, sizeof(text), "%d", n + 1); break;
        case kProgram: snprintf(text, sizeof(text), "%d", n + 1); break;
        case kProgramSend: snprintf(text, sizeof(text), "%s", n ? "Yes" : "No"); break;
        case kOutput:
            snprintf(text, sizeof(text), "%s", joined_    ? Hub::get().outputText(instance_).c_str()
                                             : refused_ ? "no MIDI"
                                                        : "play a note");
            break;
        default:
            if (specOf(id).title[0] == '-')
                snprintf(text, sizeof(text), "-");
            else
                snprintf(text, sizeof(text), "%d", n);
            break;
        }
        UString(string, 128).fromAscii(text);
        return kResultOk;
    }

    // Task 6 adds the rest of the state; for now the 33 values.
    tresult PLUGIN_API setState(IBStream *state) override
    {
        std::array<double, kNumParams> loaded{};
        for (ParamID i = 0; i < kNumParams; ++i)
            loaded[i] = normalizedOf(specOf(i).def, specOf(i).steps);
        uint32_t version = 0;
        if (!state || !lab::vst::readState(state, kStateMagic, version, loaded) || version != kStateVersion)
            return kResultFalse;
        loadingState_ = true;  // loading a project must not make the Preset knob move other knobs
        appliedPreset_ = stepOf(loaded[kPreset], specOf(kPreset).steps);
        for (ParamID i = 0; i < kNumParams; ++i) {
            loaded[i] = clampUnit(loaded[i]);
            values_[i] = loaded[i];
            if (joined_)
                Hub::get().loadKnob(instance_, static_cast<int>(i), loaded[i]);
            SingleComponentEffect::setParamNormalized(i, loaded[i]);
        }
        loadingState_ = false;
        return kResultOk;
    }

    tresult PLUGIN_API getState(IBStream *state) override
    {
        std::array<double, kNumParams> values{};
        // From the controller side: a knob turned before the host's next process() is not in values_ yet.
        for (ParamID i = 0; i < kNumParams; ++i)
            values[i] = parameters.getParameter(i)->getNormalized();
        return state && lab::vst::writeState(state, kStateMagic, kStateVersion, values) ? kResultOk : kResultFalse;
    }

    OBJ_METHODS(Plugin, SingleComponentEffect)
    REFCOUNT_METHODS(SingleComponentEffect)

private:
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
        const int32 n = data.inputEvents ? data.inputEvents->getEventCount() : 0;
        if (n == 0 || instance_ < 0)
            return;
        HostNote note{};
        note.ns = nowNs();  // one time for the whole block
        note.instance = instance_;
        note.playing = data.processContext && (data.processContext->state & ProcessContext::kPlaying);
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
            } else
                continue;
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
        Hub::get().remove(instance_.exchange(-1));
        joined_ = false;
    }

    /// Sets the Pressure mode knob the way a user turning it would.
    void setModeFromPreset(int preset)
    {
        const PressureMode mode = kPlaceholderPresets[std::min<int>(preset, kPlaceholderPresets.size() - 1)].mode;
        const double value = normalizedOf(mode, specOf(kPressureMode).steps);
        SingleComponentEffect::setParamNormalized(kPressureMode, value);
        if (componentHandler) {
            beginEdit(kPressureMode);
            performEdit(kPressureMode, value);
            endEdit(kPressureMode);
        }
    }

    std::array<std::atomic<double>, kNumParams> values_{};
    std::atomic<int> instance_{-1};  // the Hub's number for this instance
    bool joined_ = false;            // UI thread: the Hub has given this instance a number
    bool refused_ = false;           // UI thread: it had none left
    bool loadingState_ = false;  // UI thread
    int appliedPreset_ = 0;      // UI thread: the preset whose Pressure mode was last set
};

} // namespace touchingpads

BEGIN_FACTORY_DEF("Maschine Lab", "", "")

DEF_CLASS2(INLINE_UID_FROM_FUID(touchingpads::kClassId), PClassInfo::kManyInstances, kVstAudioEffectClass, "TouchingPads",
           0, "Instrument|Synth", LAB_PLUGIN_VERSION, kVstVersionString, touchingpads::Plugin::createInstance)

END_FACTORY
