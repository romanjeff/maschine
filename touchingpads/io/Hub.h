// The one place where everything meets: notes and knobs from all plug-in instances, the pads,
// and Maschine's MIDI output.
//
//   audio threads --(lock-free queue, atomics)--> Hub thread --> ALSA
//   Maschine's USB thread --(lock-free queue)--> Hub thread
//                                                 Hub thread --(lock-free queue)--> log thread --> SD card
//
// The Hub never holds a pointer to a plug-in instance, only numbers, so an instance can go at any time.
#pragma once

#include "core/Events.h"
#include "core/SavedPlace.h"
#include "core/Settings.h"
#include "io/Log.h"
#include "io/MidiLink.h"
#include "io/Queue.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace touchingpads {

class DestinationLearner;
class Engine;

/// One per process, never destroyed. Its threads and ALSA client exist only while there are instances.
class Hub {
public:
    static constexpr int kMaxInstances = 128;
    static constexpr int kNumParams = touchingpads::kNumParams;
    /// Whether pressure that Maschine hands to the plug-in is sent on. Off as long as it is not known whether
    /// Maschine already sends it to the synth itself: twice would be worse than not at all.
    static constexpr bool kForwardHostPressure = false;

    static Hub &get();

    // Not from the audio thread. add returns the instance's number, or -1 if there is no room; every
    // other call accepts -1 and does nothing. The last remove waits for the threads to end.
    int add();
    void remove(int instance);

    /// Not from the audio thread: a value that came with a project, so nothing is sent for it.
    void loadKnob(int instance, int param, double value);

    /// Not from the audio thread: what the Output knob shows.
    std::string outputText(int instance);

    /// Not from the audio thread. A place from a project: it applies when a port of that name exists, and a note that
    /// is learned first replaces it. Nothing is sent for it. An empty place makes the place unknown.
    void loadPlace(int instance, const SavedPlace &place);
    /// Not from the audio thread: the latest place there is, for the project to keep. The learned one, else the loaded
    /// one that waits for its port, else none.
    SavedPlace savedPlace(int instance);

    // Audio thread; lock-free.
    bool pushNote(const HostNote &note);  // false if the queue is full; the note is then counted as dropped
    bool pushPressure(const HostPressure &pressure);  // only of use with kForwardHostPressure
    void setPlaying(int instance, bool playing);      // whether the transport runs; before the notes of the same block
    void setKnob(int instance, int param, double value);

private:
    static constexpr int kWakeMs = 2;
    enum SlotState { kFree, kActive, kRemoving };
    struct Knob {
        float value;
        uint32_t loaded;  // 1: from a project, so not to be sent
    };
    struct Slot {
        std::atomic<int> state{kFree};
        std::array<std::atomic<Knob>, kNumParams> knobs{};
        std::atomic<bool> playing{false};
        std::string text;  // guarded by textMutex_; empty until a destination is known
        SavedPlace loaded;     // guarded by textMutex_: what loadPlace gave last, as number loads
        SavedPlace published;  // guarded by textMutex_: the Hub thread's answer to the load number publishedLoads
        std::atomic<uint32_t> loads{0};
        uint32_t publishedLoads = 0;
    };
    struct Watched {  // the Hub thread's own notes about an instance
        Destination destination;
        int transpose = 0;
        int64_t largestDelayNs = 0;
        bool textPending = false;
        uint32_t loadsSeen = 0;   // of Slot::loads
        SavedPlace pending;       // the loaded place, as long as its port has not been found
        bool applyLoaded = false;
        bool there = true;        // the port of the destination exists
        bool waiting = false;     // pending is not empty and its port was not there
        uint32_t placeScan = 0;   // MidiLink::scans() when the port was last looked for
        int lastCcValue = -1;
        bool unsent = false;      // lastCcValue still has to go out
        bool sendFailed = false;  // the last try; then the next one waits for one of these two:
        int64_t retryNs = 0;
        uint32_t failedScan = 0;  // ... MidiLink::scans() to change
    };
    static_assert(std::atomic<Knob>::is_always_lock_free);

    Hub() = default;
    static bool valid(int instance, int param = 0);
    /// The Hub thread has not looked at the latest loadPlace yet. With textMutex_.
    static bool unseen(const Slot &slot) { return slot.loads != slot.publishedLoads; }
    void main();
    void deliver(std::vector<MidiMsg> &messages, Engine &engine);
    void finish(Engine &engine);
    void sendKnob(Slot &slot, Watched &watched);
    void report(int instance, const DestinationLearner &learner, Watched &watched);
    void takePlace(int instance, Engine &engine, Watched &watched);
    void publish(int instance, Watched &watched);

    std::mutex control_;  // add and remove
    int users_ = 0;       // guarded by control_
    std::thread thread_;  // guarded by control_
    std::atomic<bool> running_{false}, noMidi_{false};
    std::array<Slot, kMaxInstances> slots_;
    Queue<HostNote, 1024> notes_;
    Queue<HostPressure, 1024> pressures_;
    std::atomic<uint32_t> dropped_{0};
    std::mutex textMutex_;  // the Hub thread only tries to take it, so the UI cannot hold it up

    Log log_;
    MidiLink link_{log_};  // Hub thread only
};

} // namespace touchingpads
