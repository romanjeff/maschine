// THROWAWAY SPIKE: a silent "instrument" that logs raw pad pressure (see Tap.h) next to the notes
// Maschine delivers, so that the two can be compared, with the arp off and on. It sends nothing.
// Parts of the VST3 plug-in boilerplate are adapted from Native Instruments' maschine-plus-sdk-examples
// (Zacken), MIT licence, Copyright (c) 2026 inMusic NI GmbH. See THIRD-PARTY-NOTICES.md.
#include "Tap.h"

#include "vst/State.h"

#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include <algorithm>
#include <array>
#include <atomic>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace padtap {

const FUID kClassId(0x2F7A61C4, 0x83D04B5E, 0xA1196E0B, 0x4DC7F235);
constexpr uint32_t kStateMagic = lab::vst::stateMagic('P', 'T', 'A', 'P');

class Plugin : public SingleComponentEffect
{
public:
    ~Plugin() override { deactivate(); }
    static FUnknown *createInstance(void *) { return static_cast<IAudioProcessor *>(new Plugin); }

    // Nothing here touches USB: the plug-in scan also gets this far.
    tresult PLUGIN_API initialize(FUnknown *context) override
    {
        const tresult result = SingleComponentEffect::initialize(context);
        if (result != kResultOk)
            return result;
        addAudioOutput(STR16("Stereo Out"), SpeakerArr::kStereo);
        addEventInput(STR16("Event In"), 16);
        parameters.addParameter(STR16("Tap"), nullptr, 1, 1.0, ParameterInfo::kCanAutomate, 0);
        return kResultOk;
    }
    tresult PLUGIN_API terminate() override
    {
        deactivate();
        return SingleComponentEffect::terminate();
    }
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement *, int32 numIns, SpeakerArrangement *outputs, int32 numOuts) override
    {
        if (numIns == 0 && numOuts == 1 && outputs[0] == SpeakerArr::kStereo)
            return SingleComponentEffect::setBusArrangements(nullptr, 0, outputs, 1);
        return kResultFalse;
    }
    tresult PLUGIN_API canProcessSampleSize(int32 size) override { return size == kSample32 ? kResultTrue : kResultFalse; }

    tresult PLUGIN_API setActive(TBool state) override
    {
        if (state && !active_.exchange(true)) {
            tap::Tap::get().setWanted(on_ >= 0.5);
            tap::Tap::get().retain();
        } else if (!state) {
            deactivate();
        }
        return SingleComponentEffect::setActive(state);
    }

    tresult PLUGIN_API process(ProcessData &data) override
    {
        if (IParameterChanges *changes = data.inputParameterChanges)
            for (int32 i = 0; i < changes->getParameterCount(); ++i) {
                IParamValueQueue *queue = changes->getParameterData(i);
                int32 offset = 0;
                ParamValue v = 0.0;
                if (queue && queue->getParameterId() == 0 && queue->getPointCount() > 0
                    && queue->getPoint(queue->getPointCount() - 1, offset, v) == kResultOk) {
                    on_ = v;
                    if (active_)
                        tap::Tap::get().setWanted(v >= 0.5);
                }
            }
        if (data.inputEvents && active_) {
            const int64_t now = tap::nowNs();
            for (int32 i = 0; i < data.inputEvents->getEventCount(); ++i) {
                Event e{};
                if (data.inputEvents->getEvent(i, e) != kResultOk)
                    continue;
                tap::Record r;
                r.ns = now;
                r.offset = e.sampleOffset;
                if (e.type == Event::kNoteOnEvent) {
                    r.kind = e.noteOn.velocity > 0.f ? tap::Record::NoteOn : tap::Record::NoteOff;
                    r.pitch = e.noteOn.pitch;
                    r.value = e.noteOn.velocity;
                } else if (e.type == Event::kNoteOffEvent) {
                    r.kind = tap::Record::NoteOff;
                    r.pitch = e.noteOff.pitch;
                    r.value = e.noteOff.velocity;
                } else if (e.type == Event::kPolyPressureEvent) {
                    r.kind = tap::Record::PolyPressure;
                    r.pitch = e.polyPressure.pitch;
                    r.value = e.polyPressure.pressure;
                } else
                    continue;
                tap::Tap::get().push(r);
            }
        }
        for (int32 b = 0; b < data.numOutputs; ++b) {
            for (int32 c = 0; c < data.outputs[b].numChannels; ++c)
                if (data.outputs[b].channelBuffers32 && data.outputs[b].channelBuffers32[c])
                    std::fill_n(data.outputs[b].channelBuffers32[c], std::max<int32>(0, data.numSamples), 0.f);
            data.outputs[b].silenceFlags = (uint64{1} << data.outputs[b].numChannels) - 1;
        }
        return kResultOk;
    }

    tresult PLUGIN_API setState(IBStream *state) override
    {
        std::array<double, 1> v{1.0};
        uint32_t version = 0;
        if (!state || !lab::vst::readState(state, kStateMagic, version, v) || version != 1)
            return kResultFalse;
        on_ = v[0];
        if (active_)
            tap::Tap::get().setWanted(v[0] >= 0.5);
        SingleComponentEffect::setParamNormalized(0, v[0]);
        return kResultOk;
    }
    tresult PLUGIN_API getState(IBStream *state) override
    {
        const std::array<double, 1> v{on_.load()};
        return state && lab::vst::writeState(state, kStateMagic, 1, v) ? kResultOk : kResultFalse;
    }

    OBJ_METHODS(Plugin, SingleComponentEffect)
    REFCOUNT_METHODS(SingleComponentEffect)

private:
    void deactivate()
    {
        if (active_.exchange(false))
            tap::Tap::get().release();
    }
    std::atomic<bool> active_{false};
    std::atomic<double> on_{1.0};
};

} // namespace padtap

BEGIN_FACTORY_DEF("Maschine Lab Spikes", "", "")

DEF_CLASS2(INLINE_UID_FROM_FUID(padtap::kClassId), PClassInfo::kManyInstances, kVstAudioEffectClass, "PadTap", 0,
           "Instrument|Synth", LAB_PLUGIN_VERSION, kVstVersionString, padtap::Plugin::createInstance)

END_FACTORY
