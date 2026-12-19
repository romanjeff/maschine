// THROWAWAY SPIKE: an instrument that reports a latency and plays a one-sample click on every note-on.
// Question (USB bridge plan, Task 12 step 3): does Maschine+ compensate a plug-in's getLatencySamples()? Put
// LatencyProbe at Latency 1000 on Sound 1 and at 0 (or any plain click) on Sound 2, trigger both on the same step,
// export, and measure: compensated means Sound 2 comes 1000 samples late too, so both clicks line up in the export.
// The click is +0.9 on both channels at the exact sampleOffset of the note-on; silence otherwise.
// Parts of the VST3 plug-in boilerplate are adapted from NI's maschine-plus-sdk-examples (Zacken), MIT,
// Copyright (c) 2026 inMusic NI GmbH. See THIRD-PARTY-NOTICES.md.
#include "vst/State.h"

#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include <algorithm>
#include <array>
#include <atomic>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace latencyprobe {

const FUID kClassId(0xF26582A6, 0xDF4E467C, 0xA48B711D, 0x61BE43B1);
constexpr uint32_t kStateMagic = lab::vst::stateMagic('L', 'P', 'R', 'B');
enum Param : ParamID { kLatency, kNumParams };
constexpr double kDefaultLatency = 1.0;   // normalized: 1 = 1000 samples, 0 = none
constexpr float kClick = 0.9f;
int32 samplesFor(ParamValue v) { return v >= 0.5 ? 1000 : 0; }

class Plugin : public SingleComponentEffect
{
public:
    static FUnknown *createInstance(void *) { return static_cast<IAudioProcessor *>(new Plugin); }

    tresult PLUGIN_API initialize(FUnknown *context) override
    {
        const tresult result = SingleComponentEffect::initialize(context);
        if (result != kResultOk)
            return result;
        addAudioOutput(STR16("Out"), SpeakerArr::kStereo);
        addEventInput(STR16("Event In"), 1);
        // A list of two choices, 0 and 1000; not automatable: a latency change restarts the component.
        parameters.addParameter(STR16("Latency"), STR16("smp"), 1, kDefaultLatency, ParameterInfo::kIsList, kLatency);
        return kResultOk;
    }

    tresult PLUGIN_API setBusArrangements(SpeakerArrangement *inputs, int32 numIns, SpeakerArrangement *outputs, int32 numOuts) override
    {
        if (numIns != 0 || numOuts != 1 || outputs[0] != SpeakerArr::kStereo)
            return kResultFalse;
        return SingleComponentEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
    }
    tresult PLUGIN_API canProcessSampleSize(int32 size) override { return size == kSample32 ? kResultTrue : kResultFalse; }

    uint32 PLUGIN_API getLatencySamples() override { return static_cast<uint32>(latency_.load()); }

    // The controller side (not the audio thread): the only place the latency changes, so restartComponent is legal.
    tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue v) override
    {
        const tresult result = SingleComponentEffect::setParamNormalized(id, v);
        if (id == kLatency && result == kResultOk)
            setLatency(samplesFor(v));
        return result;
    }

    tresult PLUGIN_API process(ProcessData &data) override
    {
        // Parameter changes need no handling here: the latency is not audio, and setParamNormalized sets it.
        for (int32 b = 0; b < data.numOutputs; ++b) {
            AudioBusBuffers &bus = data.outputs[b];
            for (int32 c = 0; bus.channelBuffers32 && c < bus.numChannels; ++c)
                if (bus.channelBuffers32[c])
                    std::fill_n(bus.channelBuffers32[c], std::max<int32>(data.numSamples, 0), 0.f);
            bus.silenceFlags = (uint64{1} << bus.numChannels) - 1;
        }
        if (!data.inputEvents || data.numSamples <= 0 || data.numOutputs < 1)
            return kResultOk;
        AudioBusBuffers &out = data.outputs[0];
        for (int32 i = 0; i < data.inputEvents->getEventCount(); ++i) {
            Event e{};
            if (data.inputEvents->getEvent(i, e) != kResultOk || e.type != Event::kNoteOnEvent || e.noteOn.velocity <= 0.f)
                continue;
            const int32 at = std::clamp<int32>(e.sampleOffset, 0, data.numSamples - 1);
            for (int32 c = 0; out.channelBuffers32 && c < out.numChannels && c < 2; ++c)
                if (out.channelBuffers32[c]) {
                    out.channelBuffers32[c][at] = kClick;
                    out.silenceFlags &= ~(uint64{1} << c);
                }
        }
        return kResultOk;
    }

    tresult PLUGIN_API getParamStringByValue(ParamID id, ParamValue v, String128 string) override
    {
        if (id != kLatency)
            return kResultFalse;
        UString(string, 128).fromAscii(samplesFor(v) ? "1000" : "0");
        return kResultOk;
    }
    tresult PLUGIN_API setState(IBStream *state) override
    {
        std::array<double, kNumParams> v{kDefaultLatency};
        uint32_t version = 0;
        if (!state || !lab::vst::readState(state, kStateMagic, version, v) || version != 1)
            return kResultFalse;
        SingleComponentEffect::setParamNormalized(kLatency, v[0]);
        setLatency(samplesFor(v[0]));
        return kResultOk;
    }
    tresult PLUGIN_API getState(IBStream *state) override
    {
        const std::array<double, kNumParams> v{latency_.load() ? 1.0 : 0.0};
        return state && lab::vst::writeState(state, kStateMagic, 1, v) ? kResultOk : kResultFalse;
    }

    OBJ_METHODS(Plugin, SingleComponentEffect)
    REFCOUNT_METHODS(SingleComponentEffect)

private:
    void setLatency(int32 samples)
    {
        if (latency_.exchange(samples) != samples && componentHandler)
            componentHandler->restartComponent(kLatencyChanged);
    }

    std::atomic<int32> latency_{samplesFor(kDefaultLatency)};
};

} // namespace latencyprobe

BEGIN_FACTORY_DEF("Maschine Lab Spikes", "", "")

DEF_CLASS2(INLINE_UID_FROM_FUID(latencyprobe::kClassId), PClassInfo::kManyInstances, kVstAudioEffectClass, "LatencyProbe", 0,
           "Instrument|Synth", LAB_PLUGIN_VERSION, kVstVersionString, latencyprobe::Plugin::createInstance)

END_FACTORY
