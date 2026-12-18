// Maschine's block clock, shared from the plug-ins to bridged through /dev/shm/bridge-clock.
//
// In-process (plug-in side): every plug-in instance calls ClockShare::instance().blockStart() at the start of its
// process(). The first caller of a block advances the frame counter by the block's length; later callers of the
// same block get the same index. Block identity: Maschine's continuousTimeSamples when it supplies one (>= 0), else a
// 1 ms window on CLOCK_MONOTONIC from the block's first caller. The counter only moves forward for the life of the
// process and keeps counting across a rate change.
//
// Cross-process: bridged creates the clock segment (createSegment(), at start); the plug-in maps it writable in
// attach(), outside process(); the first caller of each block publishes one sample {now, frame, rate, block frames,
// pid} under a seqlock; bridged's workers read it with ClockReader. The first published sample carrying a new rate
// describes a block at that rate (rate and frame are one snapshot). See ClockSegment for the protocol.
#pragma once

#include "core/Frames.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace bridge {

constexpr uint32_t kClockMagic = 0x4252434B;  // "BRCK"
constexpr uint32_t kClockVersion = 1;

// The clock segment, built in place. Seqlock with relaxed-atomic fields:
//  writer: CAS seq even -> odd (if seq is odd or the CAS fails, another writer is busy: this block's sample is
//          skipped, never waited for); release fence; store the fields; store seq odd + 1 (release).
//  reader: load seq (acquire), must be even; load the fields; acquire fence; load seq again; equal = consistent.
// A writer killed mid-sample leaves seq odd: the next attach() of a plug-in process repairs it.
struct alignas(64) ClockSegment {
    uint32_t magic, version, size, reserved;
    std::atomic<uint64_t> seq;
    std::atomic<uint64_t> now_ns;         // CLOCK_MONOTONIC when the block's first caller arrived
    std::atomic<int64_t> frame;           // FrameIndex of the block's first frame
    std::atomic<uint64_t> rate_bits;      // the block's sample rate, the bits of a double
    std::atomic<uint32_t> block_frames;
    std::atomic<uint32_t> pid;            // of the publishing Maschine process (a new pid = Maschine restarted)
};
static_assert(sizeof(ClockSegment) == 64, "ClockSegment layout changed");
static_assert(std::atomic<uint64_t>::is_always_lock_free, "clock atomics must be lock-free in shared memory");

struct ClockReading {
    uint64_t seq;              // changes with every published sample
    uint64_t now_ns;
    FrameIndex frame;
    double rate;
    uint32_t block_frames;
    uint32_t pid;
};

// bridged side: maps the clock segment read-only.
class ClockReader {
public:
    ClockReader() = default;
    ~ClockReader();
    ClockReader(const ClockReader&) = delete;
    ClockReader& operator=(const ClockReader&) = delete;
    bool open(const std::string& shm_dir, std::string& why);
    // One consistent sample; false if none was ever published or a writer is busy (try again on the next poll).
    bool read(ClockReading& out) const;

private:
    const ClockSegment* seg_ = nullptr;
};

class ClockShare {
public:
    // One per Maschine process, shared by all plug-in instances. Constant-initialised: no guard, no lock.
    static ClockShare& instance();
    ClockShare() = default;    // tests make their own
    ~ClockShare();
    ClockShare(const ClockShare&) = delete;
    ClockShare& operator=(const ClockShare&) = delete;

    // bridged, at start: creates <shm_dir>/bridge-clock (fixed size, group audio, 0660). An existing valid one is
    // kept, so plug-ins keep their mapping across bridged restarts; an invalid one is replaced.
    static bool createSegment(const std::string& shm_dir, std::string& why);

    // Outside process(). Maps <shm_dir>/bridge-clock writable; false with `why` if it is missing or invalid (then
    // blockStart() keeps counting in-process, unpublished). Calling it again is cheap while the file is the same.
    // If the segment's last sample is from another process (Maschine restarted), the counter is moved forward to
    // where that clock would be now, so bridged's rings (forward-only) stay reachable.
    bool attach(const std::string& shm_dir, std::string& why);
    bool attached() const { return seg_.load(std::memory_order_acquire) != nullptr; }

    // Who publishes a block's sample (while attached):
    //  FirstCaller: the first caller of each block (any instance).
    //  Always / Never: the plug-ins' choice (ruling 32): exactly one instance per process, the publisher, passes
    //  Always and publishes its block's sample whether or not it was the block's first caller; every other instance
    //  passes Never and only counts. A block whose publisher does not call is not published.
    enum class Publish { FirstCaller, Always, Never };

    // At the start of every process(): the FrameIndex of this block's first frame. No allocation, no lock, no wait;
    // the only system call is clock_gettime. block_frames is clamped to [0, kMaxBlock]; a block of 0 frames is never
    // published.
    FrameIndex blockStart(int block_frames, double rate, int64_t continuous_time_samples_or_minus1,
                          Publish publish = Publish::FirstCaller);
    // The same with the time given (tests).
    FrameIndex blockStartAt(int block_frames, double rate, int64_t continuous_time_samples_or_minus1, uint64_t now_ns,
                            Publish publish = Publish::FirstCaller);

private:
    void publish(FrameIndex frame, int block_frames, double rate, uint64_t now_ns);

    // The counter, one word so that one CAS moves it: bit 63 valid, bit 62 mode (1 = continuousTimeSamples),
    // bits 61..48 the block's tag (14 low bits of continuousTimeSamples, or of now_ns >> 17 in time mode),
    // bits 47..0 the first frame of the NEXT block. A caller whose tag matches gets next - block_frames.
    std::atomic<uint64_t> word_{0};
    std::atomic<ClockSegment*> seg_{nullptr};
    std::atomic<uint32_t> pid_{0};
    std::mutex attachMutex_;
    // Mappings replaced by a later attach stay mapped (a block may still be publishing into one); at most this many.
    static constexpr int kMaxMaps = 8;
    void* maps_[kMaxMaps] = {};
    int mapCount_ = 0;
    uint64_t dev_ = 0, ino_ = 0;
};

} // namespace bridge
