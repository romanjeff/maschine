// One device's receive path inside a bridged worker: back end -> drift loop -> one resampler -> the segment's rings.
//
// Threads (ruling 16)
//  - The back end's processing thread calls captured() after every transfer: the Overbridge back end's processing
//    thread (ruling 60; the USB thread only decodes and queues), the ALSA back end's I/O thread. All DriftLoop,
//    Resampler and ring work runs there, and nothing on that path locks, allocates or waits. `now` is the transfer's
//    completion time as the back end's I/O side saw it, so the drift loop never sees the processing thread's own
//    scheduling jitter. lost() (frames the back end dropped before they reached the engine) comes on that thread too.
//  - One clock thread calls onMaschineClock() (or pollClock()) with each Maschine block's clock sample. It filters
//    the sample (pid, forward jump), then hands it over through a lock-free single-producer single-consumer queue.
//    The processing thread applies queued samples at the start of the next transfer. Every sample carries its rate, so
//    a sample dropped on a full queue never loses a rate change; a restart flag on a dropped sample is carried to the
//    next one.
//
// Order per transfer [F_prev, F) (ruling 17)
//  1. apply the queued Maschine samples: setMaschineRate() then onMaschine() for each;
//  2. loop.onDevice({now, F});
//  3. recovery (ruling 18): delay error < -margin: resyncToTarget() (underrun, forward only); locked and error >
//     +margin, until it is <= 8 frames: skipDeviceFrames() drops device frames (a Maschine stall);
//  4. ratio(), and the write position S = writePosition(first frame fed);
//  5. one Resampler call over the channels of the sources in use only;
//  6. every source in use written at the same Maschine frame index; the segment's heartbeat.
//
// Where output lands. The resampler's output is one contiguous stream, and output frame j is input position
// j / ratio (zero-phase, see Resampler.h). Written contiguously from the write position of the first frame ever fed,
// each output frame lands exactly where the drift loop puts its input. So the engine keeps one output position and
// advances it by the frames produced. When the loop's write position jumps (re-sync, restart, rate change, frames
// not fed), the output position jumps by the same amount, so the two never drift apart. At a step of the ratio
// (a rate change) the input still inside the resampler comes out at the new ratio; the output position is corrected
// for it there (place()). The
// resampler's lookahead (Resampler::delayFrames(): the input frames it must see before it can produce an output
// frame) therefore does not move where frames land; it makes them arrive later. Each Resampler call converts at its
// own ratio with no ramp from the last one (Resampler.h), so the output follows the loop's n * ratio per transfer
// exactly, at any transfer size. The output position is kept exact (a double, written at the nearest whole frame),
// so the fractional jumps of restarts never add up.
// After a jump or dropped device frames the resampler still holds input from before: 2 * lookahead output frames
// are muted, then faded in over kFadeFrames. What was written before such a break cannot be faded out (frames are
// never rewritten), so the stream goes on past it with a fade-out tail (Task 11 bug 2): kFadeFrames frames that
// mirror the last ones written (frame W + k is frame W - 1 - k, at gain (63 - k) / 64), from W = what was written.
// The tail is added to whatever lands there: the muted and fading-in new frames, or the zeros of a gap (re-sync,
// restart). Readers then find a fade at every break, the same for all of them, and never a jump to zero (a click).
// Every write is forward only: a frame below what is already written is dropped, never rewritten
// (stats().overlapFrames).
//
// The fixed delay (header.delay_frames, the drift loop's target, never changed while the engine runs):
//      delay = target_delay_frames + lookahead + margin           (Maschine frames)
//  - target_delay_frames, from the caller: what the readers and the transfer size need. A Maschine block is read
//    whole at its start, and a device frame is there only when its transfer completes, so the minimum is one
//    Maschine block + one transfer (in Maschine frames).
//  - lookahead = ceil(Resampler::delayFrames() * maschine_rate / device_rate): the resampler's lookahead in output
//    frames (20 * 44100 / 48000 -> 19 for a 48 kHz device and Maschine at 44.1 kHz).
//  - margin = 2 ms of Maschine frames (88 at 44.1 kHz, 96 at 48 kHz): room for the delay error. A re-sync anchors on
//    one jittered timestamp and can leave the delay 30-70 frames short for a few seconds (driftloop_test); jitter in
//    when transfers actually arrive needs room too. Without the margin either would be an underrun.
//    Under-run test: delay error < -margin. Too much delay (frames dropped): delay error > 2 ms.
//  The rates are those of the segment at start(). A later change of Maschine's rate keeps the same number of frames
//  (the drift loop's target is fixed): 280 frames are 6.35 ms at 44.1 kHz and 5.83 ms at 48 kHz. The margin is then
//  recomputed as what is left at the new rate (delay - target scaled to the new rate - lookahead at the new rate), so
//  the underrun test still fires before a reader finds a block incomplete: 280 frames at 48 kHz leave 71.
//
// Header state (ruling 19, ruling 20):
//  1 starting, until the drift loop first locks after start();
//  2 running, from then on, also while the loop tunes again after a restart (rate change, Maschine restart,
//    unsupported rate gone), which keeps writing audio, and over the one transfer a fresh loop needs to anchor;
//  3 not connected, from connection(false) until the first transfer after connection(true); a transfer arriving in
//    between does not change it; the clock thread keeps the heartbeat fresh meanwhile;
//  4 rate not supported: a published Maschine rate other than 44100 or 48000; nothing is written; back at a
//    supported rate the loop restarts;
//  0 after stop().
#pragma once

#include "core/Backend.h"
#include "core/DriftLoop.h"
#include "shm/ClockShare.h"
#include "shm/Segment.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bridge {

class Resampler;

class DeviceEngine {
public:
    // sources_in_use: indices into the device's sources (Backend::describe()). Only those are resampled and written;
    // the other rings stay silent. The segment's sources must be the device's. quality: libsamplerate's converter
    // (SRC_SINC_FASTEST = 2). Nothing is checked until start().
    DeviceEngine(Backend&, Segment&, int target_delay_frames, std::vector<int> sources_in_use, int quality = 2);
    ~DeviceEngine();   // stop()
    DeviceEngine(const DeviceEngine&) = delete;
    DeviceEngine& operator=(const DeviceEngine&) = delete;

    // Checks the sources, allocates everything, writes the fixed delay and state 1, starts the back end.
    bool start(std::string& why);
    void stop();   // idempotent; the back end is stopped and state is 0 when it returns

    // Clock thread only (one thread), and only between start() and stop(): never before start() has returned, never
    // after stop() was called (start() resets this thread's state). A Maschine block's clock sample, with the rate
    // and the pid published with it
    // (ClockShare). pid 0: unknown, no pid filtering. Samples from a pid other than the one in use are ignored until
    // that one has been silent for more than 500 ms; a new pid or a forward jump of the counter (more than 50 ms
    // beyond the time elapsed) restarts the drift loop, forward only. Never blocks.
    void onMaschineClock(ClockSample s, double rate, uint32_t pid = 0);
    // The worker's clock thread, every millisecond or so: passes a new sample of `reader` on, and keeps the
    // heartbeat fresh while the device is disconnected. Returns whether there was a new sample.
    bool pollClock(const ClockReader& reader, uint64_t now_ns);   // the same rule as onMaschineClock()

    int fixedDelayFrames() const { return delay_; }   // valid after start()

    // Counters for tests and the log; any thread. lostFrames: what the back end reported lost (lost()).
    struct Stats {
        uint64_t transfers, resyncs, skips, skippedFrames, restarts, overlapFrames, ignoredSamples, droppedSamples;
        uint64_t lostFrames;
        FrameIndex writtenTo;    // every source in use is written up to here (exclusive)
        double delayError;       // the drift loop's, after the newest transfer's recovery step
        bool locked;
    };
    Stats stats() const;

private:
    struct ClockItem { double now; FrameIndex frame; double rate; bool restart; };
    static constexpr uint32_t kQueue = 256;   // about 0.75 s of 128-frame blocks at 44.1 kHz

    void onCaptured(const float* frames, int count, double now);
    void onConnection(bool connected);
    void onLost(int count, double now);
    void applyClockSamples();
    void restartLoop(double rate);
    void place(const float* frames, int count, FrameIndex first);
    void emit(float* out, int frames);
    void writeFrames(const float* frames, int count, FrameIndex at);   // every ring in use, and the history
    void startTail();                                                  // a break: the fade-out tail from written_
    bool push(const ClockItem&);
    bool pop(ClockItem&);
    void beat(double now);

    Backend& backend_;
    Segment& seg_;
    const int target_;
    const std::vector<int> inUse_;
    const int quality_;

    // Set by start().
    double devRate_ = 0;
    int devChannels_ = 0, inChannels_ = 0, outCapacity_ = 0;
    int lookahead_ = 0, margin_ = 0, delay_ = 0;
    std::vector<int> channelMap_;            // device channel of each resampled channel
    std::vector<int> sourceChannels_, sourceOffset_;   // per source in use: channels, first resampled channel
    std::vector<RingView> rings_;
    std::vector<float> in_, out_, tmp_;
    std::unique_ptr<Resampler> resampler_;
    bool started_ = false;

    // Processing thread only (the thread that calls captured()).
    DriftLoop loop_;
    FrameIndex devFrames_ = 0;               // device frames delivered so far
    double nextStart_ = 0.0;                 // the loop's write position for the next frame fed
    double outExact_ = 0.0;                  // where the resampler's next output frame belongs (written at round())
    double lastRatio_ = 0.0;                 // the ratio of the last transfer fed
    FrameIndex written_ = 0;                 // rings written up to here
    bool streaming_ = false;                 // nextStart_ and outExact_ are set
    bool skipping_ = false;                  // dropping device frames until the delay error is <= 8 frames
    bool unsupported_ = false;               // the newest published rate is not 44100 or 48000
    bool everLocked_ = false;                // the loop locked once since start(): state 2 from then on (ruling 20)
    double rate_ = 0;                        // the newest supported Maschine rate
    double startRate_ = 0;                   // the rate the fixed delay was computed at
    int muteLeft_ = 0, rampPos_ = 0;         // after a discontinuity: output frames still muted, then ramped
    std::vector<float> history_;             // the last kFadeFrames frames written, at frame % kFadeFrames
    std::vector<float> fadeTail_;            // the fade-out tail for frames [tailFrom_, tailFrom_ + kFadeFrames)
    FrameIndex tailFrom_ = 0;
    bool tailPending_ = false;               // some of the tail is still to be written

    // Clock thread only.
    uint32_t pid_ = 0;
    double pidSeen_ = 0;
    bool haveLast_ = false, restartPending_ = false;
    double lastNow_ = 0;
    FrameIndex lastFrame_ = 0;
    uint64_t lastSeq_ = 0;

    // Shared.
    ClockItem queue_[kQueue];
    std::atomic<uint32_t> head_{0}, tail_{0};   // the consumer reads at head_, the producer writes at tail_
    std::atomic<bool> connected_{true};
    std::atomic<uint64_t> transfers_{0}, resyncs_{0}, skips_{0}, skippedFrames_{0}, restarts_{0}, overlapFrames_{0},
        ignored_{0}, dropped_{0}, lostFrames_{0};
    std::atomic<FrameIndex> writtenTo_{0};
    std::atomic<double> delayError_{0.0};
    std::atomic<bool> locked_{false};
};

} // namespace bridge
