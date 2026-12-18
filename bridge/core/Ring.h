// Single-writer, many-reader ring of interleaved float frames, addressed by absolute frame index.
// Lock-free; the reader side never allocates, locks, waits or makes a system call.
#pragma once

#include "core/Frames.h"

#include <atomic>
#include <cstdint>
#include <type_traits>

namespace bridge {

// Lives inside shared memory: standard-layout, no pointers, lock-free atomic only. Never copy it by value;
// whoever owns the memory sets it up in place (written_to = 0).
struct RingHeader {
    std::atomic<FrameIndex> written_to;   // frames [0, written_to) have been written; the writer publishes it
    uint32_t capacity;                    // frames
    uint32_t channels;
};
static_assert(std::atomic<FrameIndex>::is_always_lock_free, "ring position must be lock-free in shared memory");
static_assert(std::is_standard_layout_v<RingHeader>, "RingHeader is shared between processes");

// A view onto memory the caller owns (header and capacity * channels floats, 4-byte aligned).
//
// How readers stay correct without a lock (a seqlock, with the frame counter as the sequence):
//  - The writer works in chunks of at most guardFrames(). It stores a chunk's samples, then publishes written_to
//    (release). A chunk in flight may overwrite frames [W, W + guard - capacity) where W is the published value.
//  - A reader loads written_to (acquire), copies, then loads it again (W2). Frame f of the copy is good only if
//    f < W1 and f >= W2 + guard - capacity; anything else is zeroed and reported incomplete.
//  So the usable history is capacity - guardFrames() frames behind written_to.
//  Samples are accessed as relaxed atomics (std::atomic_ref<float>): a reader may copy a sample while the writer
//  stores it, which would be a data race otherwise; the value is then discarded by the check above.
class RingView {
public:
    RingView(RingHeader* h, float* samples) : h_(h), samples_(samples) {}

    // Writer only. Requires at >= written_to - capacity and |at| < 2^62 (no clamping of larger values).
    //  - Frames below index 0 do not exist: write() drops them and read() reports them as silence, incomplete.
    //  - Frames between written_to and at read as silence at every moment. A gap costs at most one ring of zeros,
    //    not time in proportion to the gap: the writer zero-fills forward from written_to for at most capacity
    //    frames, then, if `at` is still further, publishes written_to = at without storing samples (every slot is
    //    zero by then), and only then writes the data.
    //  - Rewriting frames below written_to is allowed but not reader-safe: readers may see them torn.
    void write(FrameIndex at, const float* frames, int count);

    // Copies [at, at+count) into out; frames never written or already overwritten read as 0 and set *complete=false.
    // The frames that are good always form one run: [at + *good_from, at + *good_to) if those are given (an empty
    // run is good_from == good_to).
    void read(FrameIndex at, float* out, int count, bool* complete, int* good_from = nullptr,
              int* good_to = nullptr) const;

    // Largest chunk the writer has in flight, the same for writer and readers: min(kMaxBlock, capacity / 4).
    static uint32_t guardFrames(uint32_t capacity) { return capacity / 4 < uint32_t(kMaxBlock) ? capacity / 4 : uint32_t(kMaxBlock); }

private:
    void storeChunk(FrameIndex at, const float* frames, int count);  // frames == nullptr: silence

    RingHeader* h_;
    float* samples_;
};

} // namespace bridge
