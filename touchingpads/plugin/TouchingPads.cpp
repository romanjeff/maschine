// TouchingPads: a silent VST3 instrument. It makes no sound: it sends pad pressure and CCs to hardware synths.
// This file holds the plug-in's life and its audio side; the work happens in core/ and io/.
// Parts of the VST3 plug-in boilerplate are adapted from Native Instruments' maschine-plus-sdk-examples
// (Zacken), MIT licence, Copyright (c) 2026 inMusic NI GmbH. See THIRD-PARTY-NOTICES.md.
#include "plugin/Plugin.h"

#include "core/Events.h"
#include "io/Hub.h"
#include "plugin/Guarded.h"

#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/main/pluginfactory.h"

#include <algorithm>
#include <cmath>
#include <pthread.h>
#include <unistd.h>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace touchingpads {

namespace {

const FUID kClassId(0x6A6E0EDD, 0x6A424C91, 0xB23A6CC0, 0x98EE8894);

int to7bit(float v) { return static_cast<int>(std::lround(clampUnit(v) * 127.0)); }

} // namespace

Plugin::Plugin()
{
    for (ParamID i = 0; i < kNumParams; ++i)
        values_[i] = normalizedOf(specOf(i).def, specOf(i).steps);
}

Plugin::~Plugin()
{
    guarded([&] {
        leaveHub();
        return kResultOk;
    });
}

FUnknown *Plugin::createInstance(void *)
{
    return guarded<FUnknown *>(nullptr, [] { return static_cast<IAudioProcessor *>(new Plugin); });
}

tresult PLUGIN_API Plugin::initialize(FUnknown *context)
{
    return guarded([&]() -> tresult {
        const tresult result = SingleComponentEffect::initialize(context);
        if (result != kResultOk)
            return result;
        addAudioOutput(STR16("Stereo Out"), SpeakerArr::kStereo);
        addEventInput(STR16("Event In"), 16);
        HostCalls calls;
        {
            const std::lock_guard lock(mutex_);
            entered(Entry::Initialize);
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
            moveKnobs(calls);  // a file on the card may have taken the place of the first preset
        }
        tell(calls);
        return kResultOk;
    });
}

tresult PLUGIN_API Plugin::terminate()
{
    guarded([&] {
        {
            const std::lock_guard lock(mutex_);
            entered(Entry::Terminate);
            for (ParamID i = 0; i < kNumParams; ++i)  // the controller side goes with the base class; getState may still come
                if (const Parameter *parameter = parameters.getParameter(i))
                    values_[i] = parameter->getNormalized();
        }
        leaveHub();
        return kResultOk;
    });
    return guarded([&] { return SingleComponentEffect::terminate(); });  // whatever happened before
}

/// Joins the Hub at the first activation, not in initialize: a plug-in scan gets that far too.
/// Stays in it when switched off, so that the learned destination is kept.
tresult PLUGIN_API Plugin::setActive(TBool state)
{
    return guarded([&] {
        {
            const std::lock_guard lock(mutex_);
            entered(Entry::SetActive);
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
        }
        return SingleComponentEffect::setActive(state);
    });
}

tresult PLUGIN_API Plugin::setBusArrangements(SpeakerArrangement *, int32 numIns, SpeakerArrangement *outputs, int32 numOuts)
{
    return guarded([&]() -> tresult {
        if (numIns == 0 && numOuts == 1 && outputs[0] == SpeakerArr::kStereo)
            return SingleComponentEffect::setBusArrangements(nullptr, 0, outputs, 1);
        return kResultFalse;
    });
}

tresult PLUGIN_API Plugin::canProcessSampleSize(int32 size) { return size == kSample32 ? kResultTrue : kResultFalse; }

/// Not guarded, because nothing of ours in here can throw: it reads and writes atomics, the host's buffers, and the
/// Hub's queues, which are part of the Hub and have a fixed size. It never allocates and takes no lock.
tresult PLUGIN_API Plugin::process(ProcessData &data)
{
    if (const unsigned long self = pthread_self(); self != audioSelf_.load(std::memory_order_relaxed)) {
        audioSelf_.store(self, std::memory_order_relaxed);
        audioThread_.store(gettid(), std::memory_order_relaxed);  // for the log: see entered()
    }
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

void Plugin::readParameters(IParameterChanges *changes)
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

void Plugin::readNotes(const ProcessData &data)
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

/// The Hub waits for its thread when the last instance goes, perhaps for 0.7 s: nobody else must wait for that too.
void Plugin::leaveHub()
{
    int instance = -1;
    {
        const std::lock_guard lock(mutex_);
        if (!joined_)
            return;
        instance = instance_.exchange(-1);
        joined_ = false;
        loaded_ = Hub::get().savedPlace(instance);  // what getState saves from now on
    }
    Hub::get().remove(instance);
}

} // namespace touchingpads

BEGIN_FACTORY_DEF("Maschine Lab", "", "")

DEF_CLASS2(INLINE_UID_FROM_FUID(touchingpads::kClassId), PClassInfo::kManyInstances, kVstAudioEffectClass, "TouchingPads",
           0, "Instrument|Synth", LAB_PLUGIN_VERSION, kVstVersionString, touchingpads::Plugin::createInstance)

END_FACTORY
