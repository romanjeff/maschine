// The plug-in as the host sees it. TouchingPads.cpp has its life and the audio side, Controller.cpp its knobs, texts
// and state.
//
// Maschine may call the controller side from more than one thread. So everything there is guarded by one mutex, which
// - process() never takes: it uses the atomics only;
// - is never held while the host is called (restartComponent, begin-, perform- and endEdit), because the host may call
//   back at once. What is to be told is collected in HostCalls, and told after the mutex has been let go.
#pragma once

#include "core/Preset.h"
#include "core/SavedPlace.h"
#include "core/Settings.h"
#include "io/PresetList.h"
#include "plugin/EntryThreads.h"

#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

namespace touchingpads {

static_assert(std::is_same_v<std::underlying_type_t<Param>, Steinberg::Vst::ParamID>);

class Plugin : public Steinberg::Vst::SingleComponentEffect
{
public:
    using tresult = Steinberg::tresult;
    using int32 = Steinberg::int32;
    using ParamID = Steinberg::Vst::ParamID;
    using ParamValue = Steinberg::Vst::ParamValue;

    Plugin();
    ~Plugin() override;
    static Steinberg::FUnknown *createInstance(void *);

    tresult PLUGIN_API initialize(Steinberg::FUnknown *context) override;
    tresult PLUGIN_API terminate() override;
    tresult PLUGIN_API setActive(Steinberg::TBool state) override;
    tresult PLUGIN_API setBusArrangements(Steinberg::Vst::SpeakerArrangement *, int32 numIns,
                                          Steinberg::Vst::SpeakerArrangement *outputs, int32 numOuts) override;
    tresult PLUGIN_API canProcessSampleSize(int32 size) override;
    tresult PLUGIN_API process(Steinberg::Vst::ProcessData &data) override;

    tresult PLUGIN_API getParameterInfo(int32 index, Steinberg::Vst::ParameterInfo &info) override;
    ParamValue PLUGIN_API getParamNormalized(ParamID id) override;
    tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue value) override;
    tresult PLUGIN_API getParamStringByValue(ParamID id, ParamValue value, Steinberg::Vst::String128 string) override;
    tresult PLUGIN_API setState(Steinberg::IBStream *state) override;
    tresult PLUGIN_API getState(Steinberg::IBStream *state) override;

    OBJ_METHODS(Plugin, SingleComponentEffect)
    REFCOUNT_METHODS(SingleComponentEffect)

private:
    struct HostCalls {
        std::vector<ParamID> edits;   // knobs that have moved by themselves
        int32 changed = 0;            // for restartComponent
    };

    // Audio thread.
    void readParameters(Steinberg::Vst::IParameterChanges *changes);
    void readNotes(const Steinberg::Vst::ProcessData &data);

    // Without the mutex.
    void leaveHub();
    void tell(const HostCalls &calls);

    // With the mutex.
    void entered(Entry entry);
    void log(const std::string &message);
    ParamValue valueOf(ParamID id);
    tresult setParam(ParamID id, ParamValue value, HostCalls &calls);
    std::string shownOutput() const;
    const PresetPtr &loadPreset(const std::string &text, double &knob);
    void usePreset(PresetPtr preset);
    void turnTo(const PresetPtr &preset, HostCalls &calls);
    void moveKnobs(HostCalls &calls);
    void moveKnob(ParamID id, int step, HostCalls &calls);

    std::array<std::atomic<double>, kNumParams> values_{};
    std::atomic<int> instance_{-1};  // the Hub's number for this instance
    std::atomic<unsigned long> audioSelf_{0};  // pthread_self() of the last process(), and its thread id
    std::atomic<int> audioThread_{0};

    std::mutex mutex_;  // guards the rest, and the parameters of the base class with their titles
    SavedPlace loaded_;     // the place of the project, until the Hub has a better one; then the last one it had
    PresetList presets_;
    PresetPtr preset_ = presets_.at(0);   // the one in use, never null
    std::string unread_;  // the project's preset text if it cannot be read, kept for a version that can
    int repeated_ = -1;   // the position in the project, if its preset has another one here
    int64_t repeatedUntilNs_ = 0;  // until then it counts as the host's repeat of it, not as a turn
    bool showingValues_ = false;   // the host is being told to look at the values
    std::vector<std::string> messages_;   // for the log, until there is one
    bool joined_ = false;            // the Hub has given this instance a number
    bool refused_ = false;           // it had none left
    EntryThreads threads_;
};

} // namespace touchingpads
