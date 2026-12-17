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
#include "io/Log.h"
#include "io/MidiLink.h"
#include "io/Queue.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace touchingpads {

class DestinationLearner;

/// One per process, never destroyed. Its threads and ALSA client exist only while there are instances.
class Hub {
public:
    static constexpr int kMaxInstances = 128;
    static constexpr int kNumParams = 33;

    static Hub &get();

    // Not from the audio thread. add returns the instance's number, or -1 if there is no room; every
    // other call accepts -1 and does nothing. The last remove waits for the threads to end.
    int add();
    void remove(int instance);

    /// Not from the audio thread: a value that came with a project, so nothing is sent for it.
    void loadKnob(int instance, int param, double value);

    /// Not from the audio thread: what the Output knob shows.
    std::string outputText(int instance);

    // Audio thread; lock-free.
    bool pushNote(const HostNote &note);  // false if the queue is full; the note is then counted as dropped
    void setKnob(int instance, int param, double value);

private:
    enum SlotState { kFree, kActive, kRemoving };
    struct Knob {
        float value;
        uint32_t loaded;  // 1: from a project, so not to be sent
    };
    struct Slot {
        std::atomic<int> state{kFree};
        std::array<std::atomic<Knob>, kNumParams> knobs{};
        std::string text;  // guarded by textMutex_; empty until a destination is known
    };
    struct Watched {  // the Hub thread's own notes about an instance
        Destination destination;
        int transpose = 0;
        int64_t largestDelayNs = 0;
        bool textPending = false;
        int lastCcValue = -1;
        bool unsent = false;      // lastCcValue still has to go out
        bool sendFailed = false;  // the last try; then the next one waits for one of these two:
        int64_t retryNs = 0;
        uint32_t failedScan = 0;  // ... MidiLink::scans() to change
    };
    static_assert(std::atomic<Knob>::is_always_lock_free);

    Hub() = default;
    static bool valid(int instance, int param = 0);
    void main();
    void sendKnob(Slot &slot, Watched &watched);
    void report(int instance, const DestinationLearner &learner, Watched &watched);

    std::mutex control_;  // add and remove
    int users_ = 0;       // guarded by control_
    std::thread thread_;  // guarded by control_
    std::atomic<bool> running_{false}, noMidi_{false};
    std::array<Slot, kMaxInstances> slots_;
    Queue<HostNote, 1024> notes_;
    std::atomic<uint32_t> dropped_{0};
    std::mutex textMutex_;  // the Hub thread only tries to take it, so the UI cannot hold it up

    Log log_;
    MidiLink link_{log_};  // Hub thread only
};

} // namespace touchingpads
