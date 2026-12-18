// THROWAWAY SPIKE: an "instrument" that makes no sound. It logs what Maschine+ delivers to a
// plug-in and forwards it to a MIDI port, to answer:
//
//   1. Do pads send poly pressure to a plug-in, how often, with which resolution?
//   2. Can a plug-in send to the DIN / USB MIDI ports while Maschine runs?
//   3. Does aftertouch from an external controller arrive?
//   4. Does the Smart Strip (PITCH / MOD) arrive? VST3 has no pitch-bend event: a host asks
//      IMidiMapping which parameter stands for a controller and then changes that parameter.
//   5. Does Maschine show new knob names while the plug-in runs (for named CCs per synth)?
//   6. Do tempo and song position arrive, and what happens to them when a pattern repeats?
//   7. Does a knob value stored on a step arrive before, with or after that step's note?
//   9. Does Maschine mark live notes (kIsLive), so that conditions can leave them alone?
//   8. Can a plug-in send notes back into Maschine, as plug-in output or through a virtual MIDI port?
// Parts of the VST3 plug-in boilerplate are adapted from Native Instruments' maschine-plus-sdk-examples
// (Zacken), MIT licence, Copyright (c) 2026 inMusic NI GmbH. See THIRD-PARTY-NOTICES.md.
#include "Worker.h"

#include "vst/State.h"

#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace probe {

const FUID kClassId(0x6C1D3B52, 0x0E7F4A19, 0x9B44D2A7, 0x51C8E603);
constexpr uint32_t kStateMagic = lab::vst::stateMagic('P', 'P', 'R', 'B');

// Parameter order is knob order on Maschine+, eight to a page. The read-only ones come last: if
// Maschine leaves them out, the others keep their places.
enum Param : ParamID { kPort, kChannel, kPreset, kCcA, kCcB, kCcC, kBend, kMod, kChanPress,
                     kCond, kBack, kLastPressure, kCount };
constexpr int kNumParams = kCount + 1;

struct Spec { const char *title; int steps; double def; int32 flags; };
constexpr int32 kEdit = ParameterInfo::kCanAutomate;
constexpr int32 kShow = ParameterInfo::kIsReadOnly;
constexpr std::array<Spec, kNumParams> kSpecs{{
    {"MIDI Port", 8, 0.0, kEdit},
    {"Channel", 15, 0.0, kEdit},
    {"Preset", 2, 0.0, kEdit},
    {"CC 20", 127, 0.0, kEdit},
    {"CC 21", 127, 0.0, kEdit},
    {"CC 22", 127, 0.0, kEdit},
    {"Pitch Bend", 0, 0.5, kEdit},
    {"Mod Wheel", 127, 0.0, kEdit},
    {"Chan Press", 127, 0.0, kEdit},
    {"Condition", 5, 0.0, kEdit},
    {"Notes Back", 2, 0.0, kEdit},
    {"Pad Press", 127, 0.0, kShow},
    {"Press Count", 9999, 0.0, kShow},
}};

constexpr std::array<const char *, 6> kConditions{{"Always", "1:2", "2:2", "1:4", "FILL", "PRE"}};
constexpr std::array<const char *, 3> kRoutes{{"Off", "Plug-in out", "MIDI port"}};
constexpr int64_t kEchoNs = 500'000'000;  // a copy arriving within this time is ours, not a new note

struct CcName { const char *name; uint8_t cc; };
struct Preset { const char *name; std::array<CcName, 3> cc; };
constexpr std::array<Preset, 3> kPresets{{
    {"Generic", {{{"CC 20", 20}, {"CC 21", 21}, {"CC 22", 22}}}},
    {"Synth A", {{{"Cutoff", 74}, {"Resonance", 71}, {"Attack", 73}}}},
    {"Synth B", {{{"Release", 72}, {"Reverb", 91}, {"Chorus", 93}}}},
}};

int step(double v, int steps) { return std::min(steps, static_cast<int>(v * (steps + 1))); }

class Plugin : public SingleComponentEffect, public IMidiMapping
{
public:
    Plugin()
    {
        for (int i = 0; i < kNumParams; ++i)
            values_[i] = kSpecs[i].def;
        // Hosts may leave out whatever a plug-in does not ask for.
        processContextRequirements.needTransportState().needTempo().needTimeSignature().needProjectTimeMusic()
            .needBarPositionMusic().needCycleMusic();
    }
    ~Plugin() override { worker_.stop(); }
    static FUnknown *createInstance(void *) { return static_cast<IAudioProcessor *>(new Plugin); }

    // Nothing here starts threads or opens devices: the plug-in scan also gets this far.
    tresult PLUGIN_API initialize(FUnknown *context) override
    {
        const tresult result = SingleComponentEffect::initialize(context);
        if (result != kResultOk)
            return result;
        addAudioOutput(STR16("Stereo Out"), SpeakerArr::kStereo);
        addEventInput(STR16("Event In"), 16);
        addEventOutput(STR16("Notes Back"), 16);
        for (int i = 0; i < kNumParams; ++i) {
            String128 title;
            UString(title, 128).fromAscii(kSpecs[i].title);
            parameters.addParameter(title, nullptr, kSpecs[i].steps, kSpecs[i].def, kSpecs[i].flags, i);
        }
        return kResultOk;
    }

    tresult PLUGIN_API terminate() override
    {
        worker_.stop();
        return SingleComponentEffect::terminate();
    }

    tresult PLUGIN_API setBusArrangements(SpeakerArrangement *, int32 numIns, SpeakerArrangement *outputs,
                                          int32 numOuts) override
    {
        if (numIns == 0 && numOuts == 1 && outputs[0] == SpeakerArr::kStereo)
            return SingleComponentEffect::setBusArrangements(nullptr, 0, outputs, 1);
        return kResultFalse;
    }

    tresult PLUGIN_API canProcessSampleSize(int32 size) override { return size == kSample32 ? kResultTrue : kResultFalse; }

    tresult PLUGIN_API setActive(TBool state) override
    {
        if (state) {
            char header[128];
            snprintf(header, sizeof(header), "rate=%.0f maxBlock=%d", processSetup.sampleRate,
                     static_cast<int>(processSetup.maxSamplesPerBlock));
            updateWorkerSettings();
            backHeld_.fill(false);
            backSentNs_.fill(0);
            mate_.fill(-1);
            route_ = 0;
            haveContext_ = -1;
            worker_.start(header);
        } else {
            worker_.stop();
        }
        return SingleComponentEffect::setActive(state);
    }

    tresult PLUGIN_API process(ProcessData &data) override
    {
        const int64_t now = nowNs();
        readTransport(data, now);
        readParameters(data.inputParameterChanges, now);
        updateWorkerSettings();
        const int route = step(values_[kBack], 2);
        if (route != route_) {
            for (int p = 0; p < 128; ++p)
                if (mate_[p] >= 0)
                    sendBack(data.outputEvents, false, p, 0.f, 0, now);
            route_ = route;
        }

        const uint32_t before = pressureCount_;
        if (IEventList *events = data.inputEvents) {
            const int32 n = events->getEventCount();
            for (int32 i = 0; i < n; ++i) {
                Event e{};
                if (events->getEvent(i, e) == kResultOk)
                    handleEvent(e, now, data.outputEvents);
            }
        }
        if (pressureCount_ != before && data.outputParameterChanges) {
            show(data.outputParameterChanges, kLastPressure, lastPressure_);
            show(data.outputParameterChanges, kCount, (pressureCount_ % 10000) / 9999.0);
        }

        for (int32 b = 0; b < data.numOutputs; ++b) {
            for (int32 c = 0; c < data.outputs[b].numChannels; ++c)
                if (data.outputs[b].channelBuffers32 && data.outputs[b].channelBuffers32[c])
                    std::fill_n(data.outputs[b].channelBuffers32[c], std::max<int32>(0, data.numSamples), 0.f);
            data.outputs[b].silenceFlags = (uint64{1} << data.outputs[b].numChannels) - 1;
        }
        return kResultOk;
    }

    // ------------------------------------------------------------------ controller side (UI thread)

    tresult PLUGIN_API getMidiControllerAssignment(int32 bus, int16 channel, CtrlNumber controller, ParamID &id) override
    {
        if (bus != 0)
            return kResultFalse;
        if (channel == 0)
            worker_.note("# host asks for the parameter of controller " + std::to_string(controller));
        switch (controller) {
        case kPitchBend: id = kBend; return kResultTrue;
        case kCtrlModWheel: id = kMod; return kResultTrue;
        case kAfterTouch: id = kChanPress; return kResultTrue;
        default: return kResultFalse;
        }
    }

    tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue value) override
    {
        const tresult result = SingleComponentEffect::setParamNormalized(id, value);
        if (id == kPreset && rename(step(value, 2)) && componentHandler) {
            const tresult answer = componentHandler->restartComponent(kParamTitlesChanged);
            worker_.note("# knob names changed, host answers " + std::to_string(answer));
        }
        if (id == kCond)  // does a stored step also move the knob on screen?
            worker_.note("# controller side: condition = " + std::to_string(step(value, 5)));
        return result;
    }

    tresult PLUGIN_API getParameterInfo(int32 index, ParameterInfo &info) override
    {
        const tresult result = SingleComponentEffect::getParameterInfo(index, info);
        if (index == kCcA && result == kResultOk) {
            char title[64];
            UString(info.title, 128).toAscii(title, sizeof(title));
            worker_.note(std::string("# host reads the name of knob 4: ") + title);
        }
        return result;
    }

    tresult PLUGIN_API getParamStringByValue(ParamID id, ParamValue value, String128 string) override
    {
        if (id >= kNumParams)
            return kResultFalse;
        const int n = step(value, kSpecs[id].steps);
        char text[96];
        switch (id) {
        case kPort: snprintf(text, sizeof(text), "%s", worker_.portName(n).c_str()); break;
        case kChannel: snprintf(text, sizeof(text), "%d", n + 1); break;
        case kCond: snprintf(text, sizeof(text), "%s", kConditions[n]); break;
        case kBack: snprintf(text, sizeof(text), "%s", kRoutes[n]); break;
        case kPreset: snprintf(text, sizeof(text), "%s", kPresets[n].name); break;
        // The fallback if Maschine does not show new titles: put the name into the value text.
        case kCcB: snprintf(text, sizeof(text), "%s %d", kPresets[uiPreset_].cc[1].name, n); break;
        case kBend: snprintf(text, sizeof(text), "%d", static_cast<int>(std::lround(value * 16384.0)) - 8192); break;
        default: snprintf(text, sizeof(text), "%d", n); break;
        }
        UString(string, 128).fromAscii(text);
        return kResultOk;
    }

    tresult PLUGIN_API setState(IBStream *state) override
    {
        std::array<double, kNumParams> loaded{};
        for (int i = 0; i < kNumParams; ++i)
            loaded[i] = kSpecs[i].def;
        uint32_t version = 0;
        if (!state || !lab::vst::readState(state, kStateMagic, version, loaded) || version != 2)
            return kResultFalse;
        for (int i = 0; i < static_cast<int>(kLastPressure); ++i) {
            values_[i] = loaded[i];
            SingleComponentEffect::setParamNormalized(i, loaded[i]);
        }
        rename(step(loaded[kPreset], 2));
        return kResultOk;
    }

    tresult PLUGIN_API getState(IBStream *state) override
    {
        std::array<double, kNumParams> values{};
        for (int i = 0; i < kNumParams; ++i)
            values[i] = values_[i];
        return state && lab::vst::writeState(state, kStateMagic, 2, values) ? kResultOk : kResultFalse;
    }

    OBJ_METHODS(Plugin, SingleComponentEffect)
    DEFINE_INTERFACES
        DEF_INTERFACE(IMidiMapping)
    END_DEFINE_INTERFACES(SingleComponentEffect)
    REFCOUNT_METHODS(SingleComponentEffect)

private:
    bool rename(int preset)
    {
        if (preset == uiPreset_)
            return false;
        uiPreset_ = preset;
        for (int i = 0; i < 3; ++i)
            if (Parameter *p = parameters.getParameter(kCcA + i))
                UString(p->getInfo().title, 128).fromAscii(kPresets[preset].cc[i].name);
        return true;
    }

    void updateWorkerSettings()
    {
        worker_.setPort(step(values_[kPort], kSpecs[kPort].steps));
        worker_.setChannel(step(values_[kChannel], kSpecs[kChannel].steps));
    }

    void readParameters(IParameterChanges *changes, int64_t now)
    {
        condAtStart_ = step(values_[kCond], 5);
        condPoints_ = 0;
        const int32 n = changes ? changes->getParameterCount() : 0;
        for (int32 i = 0; i < n; ++i) {
            IParamValueQueue *queue = changes->getParameterData(i);
            if (!queue || queue->getParameterId() >= kLastPressure)
                continue;
            const ParamID id = queue->getParameterId();
            // Every point, not only the last: the number of points shows how finely the strip is read.
            for (int32 k = 0; k < queue->getPointCount(); ++k) {
                int32 offset = 0;
                ParamValue v = 0.0;
                if (queue->getPoint(k, offset, v) != kResultOk)
                    continue;
                values_[id] = v;
                Record r{now, Kind::Other, 0, -1, -1, -1, offset, static_cast<float>(v)};
                if (id == kBend)
                    r.kind = Kind::Bend;
                else if (id == kMod)
                    r.kind = Kind::Mod;
                else if (id == kChanPress)
                    r.kind = Kind::ChannelPressure;
                else if (id >= kCcA && id <= kCcC) {
                    r.kind = Kind::Cc;
                    r.cc = kPresets[step(values_[kPreset], 2)].cc[id - kCcA].cc;
                } else if (id == kCond) {
                    r.kind = Kind::Condition;
                    r.condition = static_cast<int8_t>(step(v, 5));
                    if (condPoints_ < static_cast<int>(cond_.size()))
                        cond_[condPoints_++] = {offset, r.condition};
                } else
                    continue;
                r.ppq = ppqAt(offset);
                worker_.push(r);
            }
        }
    }

    /// The Condition knob at a sample position, the way a sequencer would need it for a note there.
    int8_t conditionAt(int32 offset) const
    {
        int8_t c = static_cast<int8_t>(condAtStart_);
        for (int i = 0; i < condPoints_; ++i)
            if (cond_[i].offset <= offset)
                c = cond_[i].value;
        return c;
    }

    double ppqAt(int32 offset) const { return blockPpq_ + offset * ppqPerSample_; }

    void readTransport(const ProcessData &data, int64_t now)
    {
        constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
        const ProcessContext *c = data.processContext;
        Record r{now, Kind::NoTransport, 0, -1, -1, -1, 0, 0.f};
        if (!c) {
            blockPpq_ = kNan;
            if (haveContext_ != 0)
                worker_.push(r);
            haveContext_ = 0;
            return;
        }
        const bool playing = c->state & ProcessContext::kPlaying;
        const double tempo = c->state & ProcessContext::kTempoValid ? c->tempo : 0.0;
        blockPpq_ = c->state & ProcessContext::kProjectTimeMusicValid ? c->projectTimeMusic : kNan;
        ppqPerSample_ = playing && c->sampleRate > 0 ? tempo / 60.0 / c->sampleRate : 0.0;

        // Reason: 1 first, 2 start/stop, 3 tempo, 4 the position jumped (a loop?), 5 a new beat
        int reason = 0;
        if (haveContext_ != 1)
            reason = 1;
        else if (playing != lastPlaying_)
            reason = 2;
        else if (tempo != lastTempo_)
            reason = 3;
        else if (playing && std::abs(blockPpq_ - expectedPpq_) > 0.001)
            reason = 4;
        else if (playing && std::floor(blockPpq_) != std::floor(lastPpq_))
            reason = 5;
        if (reason) {
            r.kind = Kind::Transport;
            r.cc = static_cast<uint8_t>(reason);
            r.pitch = playing;
            r.noteId = static_cast<int32>(c->state);
            r.value = static_cast<float>(tempo);
            r.ppq = blockPpq_;
            r.bar = c->state & ProcessContext::kBarPositionValid ? c->barPositionMusic : kNan;
            worker_.push(r);
            if (reason != 5 && (c->state & ProcessContext::kCycleValid)) {
                r.kind = Kind::Cycle;
                r.ppq = c->cycleStartMusic;
                r.bar = c->cycleEndMusic;
                worker_.push(r);
            }
        }
        haveContext_ = 1;
        lastPlaying_ = playing;
        lastTempo_ = tempo;
        lastPpq_ = blockPpq_;
        expectedPpq_ = ppqAt(data.numSamples);
    }

    /// Sends a copy one octave up, so that it can be told from the original.
    void sendBack(IEventList *out, bool on, int pitch, float velocity, int32 offset, int64_t now)
    {
        const int copy = on ? pitch + 12 : mate_[pitch];
        if (route_ == 0 || copy < 0 || copy > 127)
            return;
        mate_[pitch] = static_cast<int16_t>(on ? copy : -1);
        backHeld_[copy] = on;
        backSentNs_[copy] = now;
        Record r{now, on ? Kind::BackOn : Kind::BackOff, static_cast<uint8_t>(route_), 0, static_cast<int16_t>(copy),
                 -1, offset, velocity};
        r.ppq = ppqAt(offset);
        if (route_ == 1) {
            Event e{};
            e.sampleOffset = offset;
            if (on) {
                e.type = Event::kNoteOnEvent;
                e.noteOn.pitch = static_cast<int16>(copy);
                e.noteOn.velocity = velocity;
                e.noteOn.noteId = -1;
            } else {
                e.type = Event::kNoteOffEvent;
                e.noteOff.pitch = static_cast<int16>(copy);
                e.noteOff.noteId = -1;
            }
            if (!out || out->addEvent(e) != kResultOk)
                r.kind = Kind::BackFailed;
        }
        worker_.push(r);
    }

    /// Our own copy arriving here again: log it, but never forward it, or it would circle.
    bool isEcho(int pitch, int64_t now) const
    {
        return pitch >= 0 && pitch < 128 && (backHeld_[pitch] || (backSentNs_[pitch] && now - backSentNs_[pitch] < kEchoNs));
    }

    void handleEvent(const Event &e, int64_t now, IEventList *out)
    {
        Record r{now, Kind::Other, 0, -1, -1, -1, e.sampleOffset, 0.f};
        r.ppq = ppqAt(e.sampleOffset);
        r.flags = e.flags;
        switch (e.type) {
        case Event::kNoteOnEvent:
            r.kind = e.noteOn.velocity > 0.f ? Kind::NoteOn : Kind::NoteOff;
            r.channel = e.noteOn.channel;
            r.pitch = e.noteOn.pitch;
            r.noteId = e.noteOn.noteId;
            r.value = e.noteOn.velocity;
            break;
        case Event::kNoteOffEvent:
            r.kind = Kind::NoteOff;
            r.channel = e.noteOff.channel;
            r.pitch = e.noteOff.pitch;
            r.noteId = e.noteOff.noteId;
            r.value = e.noteOff.velocity;
            break;
        case Event::kPolyPressureEvent:
            r.kind = Kind::PolyPressure;
            r.channel = e.polyPressure.channel;
            r.pitch = e.polyPressure.pitch;
            r.noteId = e.polyPressure.noteId;
            r.value = e.polyPressure.pressure;
            lastPressure_ = std::clamp(e.polyPressure.pressure, 0.f, 1.f);
            ++pressureCount_;
            break;
        default:
            r.pitch = static_cast<int16_t>(e.type);  // note expression, SysEx, ...: log the type number
            break;
        }
        const bool note = r.kind == Kind::NoteOn || r.kind == Kind::NoteOff;
        if (note && isEcho(r.pitch, now)) {
            r.cc = r.kind == Kind::NoteOn ? 1 : 0;  // 1 = its note-on, 0 = its note-off
            r.kind = Kind::CameBack;
        } else if (note && r.pitch >= 0 && r.pitch < 128) {
            r.condition = conditionAt(e.sampleOffset);
            worker_.push(r);
            sendBack(out, r.kind == Kind::NoteOn, r.pitch, r.value, e.sampleOffset, now);
            return;
        }
        worker_.push(r);
    }

    static void show(IParameterChanges *out, ParamID id, double value)
    {
        int32 index = 0;
        if (IParamValueQueue *queue = out->addParameterData(id, index))
            queue->addPoint(0, value, index);
    }

    std::array<std::atomic<double>, kNumParams> values_{};
    std::atomic<int> uiPreset_{0};
    double lastPressure_ = 0.0;   // audio thread
    uint32_t pressureCount_ = 0;  // audio thread

    // Audio thread: transport, the Condition knob within this block, notes sent back
    struct CondPoint { int32 offset; int8_t value; };
    int haveContext_ = -1;
    bool lastPlaying_ = false;
    double lastTempo_ = 0.0, lastPpq_ = 0.0, expectedPpq_ = 0.0;
    double blockPpq_ = 0.0, ppqPerSample_ = 0.0;
    int condAtStart_ = 0, condPoints_ = 0;
    std::array<CondPoint, 64> cond_{};
    int route_ = 0;
    std::array<int16_t, 128> mate_{};
    std::array<bool, 128> backHeld_{};
    std::array<int64_t, 128> backSentNs_{};
    Worker worker_;
};

} // namespace probe

BEGIN_FACTORY_DEF("Maschine Lab Spikes", "", "")

DEF_CLASS2(INLINE_UID_FROM_FUID(probe::kClassId), PClassInfo::kManyInstances, kVstAudioEffectClass, "PadProbe", 0,
           "Instrument|Synth", LAB_PLUGIN_VERSION, kVstVersionString, probe::Plugin::createInstance)

END_FACTORY
