// Bridge Receiver: one source of one device, read from bridged's shared memory into a Maschine Sound.
//
// Threads
//  - process() (the audio thread) uses atomics only: the knob values, the source to play, the delay. It reads the
//    ring through its BridgeClient and never allocates, locks, waits, touches files or makes a system call other
//    than clock_gettime (receiver_test checks it under seccomp).
//  - A worker thread per instance does everything that touches files: the device list (every second), attaching the
//    client (when the device changes, and while its status says the mapping is missing or stale: Task 4 carry 4),
//    the source by name after each attach, the delay, and the clock segment if this instance publishes (ProcessClock).
//    The client swaps its mapping itself (two slots, BridgeClient.h); process() never frees anything.
//  - The host's controller calls (knobs, texts, state) take mutex_, which process() never takes. The host is never
//    called with mutex_ held, and never from the worker: what it must be told (latency, values the plug-in moved) is
//    told at the host's next setParamNormalized, setState or setActive (its main thread; never from
//    getParamStringByValue, which a host may call from any thread: TouchingPads' rule, restartComponent belongs to the
//    host's main thread).
//
// Device list: sticky. A device found is appended and keeps its place on the Device knob for the instance's life, so
// the knob never has to move when devices come and go; a project's device that is not there now is appended too and
// shows its serial. Source: kept by name (the state saves the name), the knob follows the name's place in the
// device's list after every attach. For 2 s after setState() the Device and Source values the host sets are taken as
// its repeat of the project's values (Maschine repeats them after loading: TouchingPads saw it on the device), which
// are places from another session and would name another device or source now: they are put back, and the host is
// told to read the values again. A turn later than that is a turn.
//
// Automation (Task 13): every knob is kCanAutomate, since Maschine shows no other. Device and Source values may so come
// from the host's automation or MCP's set_parameter, through setParamNormalized or through process()'s parameter
// changes: process() only stores them, the worker acts on them within a tick (attach, source by name), exactly as on
// a turn; the 2 s repeat rule above holds for both paths. A Device value is a place in this instance's sticky list,
// so automation recorded in one session may name another device in the next; Source places follow the device's own
// order. Status is only a text (the client's state, read when the host asks for it): a value the host sets is not
// taken (setParamNormalized puts it back and tells the host; process() ignores it), so nothing the host writes can
// hide or change what Status says.
//
// Latency: reported only with Report latency on (global constraint): the device's fixed delay (header.delay_frames)
// plus Offset, at least 0.
#pragma once

#include "plugin/DeviceList.h"
#include "plugin/ProcessClock.h"
#include "plugin/ReceiverParams.h"
#include "shm/BridgeClient.h"

#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bridge::receiver {

// Fixed for good (global constraints: new in Task 8).
inline const Steinberg::FUID kClassId(0x7C3E2A91, 0x5D4B4F12, 0xA8E6C3B7, 0x1F09D24E);

class Receiver : public Steinberg::Vst::SingleComponentEffect {
public:
    using tresult = Steinberg::tresult;
    using int32 = Steinberg::int32;
    using uint32 = Steinberg::uint32;
    using ParamID = Steinberg::Vst::ParamID;
    using ParamValue = Steinberg::Vst::ParamValue;

    Receiver();
    ~Receiver() override;
    static Steinberg::FUnknown* createInstance(void*);

    tresult PLUGIN_API initialize(Steinberg::FUnknown* context) override;
    tresult PLUGIN_API terminate() override;
    tresult PLUGIN_API setActive(Steinberg::TBool state) override;
    tresult PLUGIN_API setBusArrangements(Steinberg::Vst::SpeakerArrangement* inputs, int32 numIns,
                                          Steinberg::Vst::SpeakerArrangement* outputs, int32 numOuts) override;
    tresult PLUGIN_API canProcessSampleSize(int32 size) override;
    tresult PLUGIN_API setupProcessing(Steinberg::Vst::ProcessSetup& setup) override;
    uint32 PLUGIN_API getLatencySamples() override;
    tresult PLUGIN_API process(Steinberg::Vst::ProcessData& data) override;

    tresult PLUGIN_API getParameterInfo(int32 index, Steinberg::Vst::ParameterInfo& info) override;
    ParamValue PLUGIN_API getParamNormalized(ParamID id) override;
    tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue value) override;
    tresult PLUGIN_API getParamStringByValue(ParamID id, ParamValue value, Steinberg::Vst::String128 string) override;
    tresult PLUGIN_API setState(Steinberg::IBStream* state) override;
    tresult PLUGIN_API getState(Steinberg::IBStream* state) override;

    OBJ_METHODS(Receiver, SingleComponentEffect)
    REFCOUNT_METHODS(SingleComponentEffect)

private:
    struct HostCalls {
        int32 restart = 0;   // flags for restartComponent
    };

    // Audio thread.
    void readParameterChanges(Steinberg::Vst::IParameterChanges* changes);

    // Worker.
    void work();
    void stopWorker();

    // With mutex_.
    std::string wantedSerial() const;
    void mergeDevices(const std::vector<DeviceEntry>& found);
    void applyKnobs();
    void resolveSource();
    void moveKnob(ParamID id, double value);
    void keepKnob(ParamID id, double value);
    void updateLatency();
    HostCalls pending();

    void tell(const HostCalls& calls);   // without mutex_

    const uint64_t id_;
    std::string shmDir_, installDir_;     // from BRIDGE_SHM_DIR / BRIDGE_DIR (tests), set in initialize()
    std::unique_ptr<BridgeClient> client_;

    // Shared with process().
    std::array<std::atomic<double>, kNumParams> values_{};   // normalized
    std::atomic<int> selected_{-1};       // source index | channels << 8; -1: nothing to play
    std::atomic<int> delay_{0};           // the attached segment's delay_frames
    std::atomic<uint32_t> latency_{0};    // what getLatencySamples() says
    std::atomic<bool> active_{false};
    std::atomic<bool> resetAudio_{true};  // set by setActive(), taken by the next process()
    std::atomic<double> rate_{48000.0};

    // Audio thread only.
    ProcessClock::Track track_;
    float gain_ = 1.0f;

    // Guarded by mutex_.
    std::mutex mutex_;
    std::vector<DeviceEntry> devices_;    // sticky, at most kMaxDevices
    std::vector<SourceInfo> sources_;     // of the attached device, in its order
    std::string wantedSource_;            // by name; "" until chosen: then the knob's place counts
    std::string attachedSerial_;          // what client_ was last attached to
    bool attached_ = false;               // client_ was attached at least once
    bool attaching_ = false;              // the worker is in client_->attach() (unlocked): sources_ may be stale
    bool userChangedDevice_ = false;      // a source name missing on the new device then falls back to the first
    double appliedDevice_ = 0.0, appliedSource_ = 0.0;   // knob values already acted on
    uint32_t toldLatency_ = 0;            // what the host was told last
    bool valuesMoved_ = false;            // the plug-in moved a knob: the host should read the values again
    bool telling_ = false;                // restartComponent is running: values the host sets now are not news
    uint64_t restoredUntilNs_ = 0;        // until then, Device/Source values are the host's repeat of a project
    bool stop_ = false, attachNow_ = false;
    std::condition_variable wake_;
    std::thread worker_;
};

} // namespace bridge::receiver
