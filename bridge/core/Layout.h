// The shared-memory segment's layout, shared by bridged and the plug-ins. Built in place in mapped memory:
// standard-layout, no pointers, lock-free atomics only. Never copy these by value.
#pragma once

#include "core/Ring.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace bridge {

constexpr uint32_t kMagic = 0x42524447;  // "BRDG"
constexpr uint32_t kLayoutVersion = 1;

struct SourceInfo {
    char name[48];
    uint8_t channels;
    uint8_t needs_trig;
    uint16_t ring;  // index of its RingHeader
};

struct SegmentHeader {
    uint32_t magic, version, size, rate;   // rate = Maschine rate the rings run at
    std::atomic<uint64_t> heartbeat_ns;    // written by bridged every 10 ms
    std::atomic<uint32_t> state;           // 0 stopped, 1 starting, 2 running, 3 not connected, 4 rate not supported
    std::atomic<int32_t> delay_frames;     // fixed per stream start
    char device_name[48];
    uint16_t source_count, destination_count;
    SourceInfo sources[64], destinations[16];
    uint32_t ring_frames;                  // capacity of every ring (added in Task 4; layout version stays 1)
};

static_assert(std::atomic<uint64_t>::is_always_lock_free && std::atomic<uint32_t>::is_always_lock_free &&
              std::atomic<int32_t>::is_always_lock_free, "segment atomics must be lock-free in shared memory");
static_assert(std::is_standard_layout_v<SourceInfo> && std::is_standard_layout_v<SegmentHeader>,
              "the segment is shared between processes");

// ABI of the header: a change here must fail the build, not the device.
static_assert(sizeof(SourceInfo) == 52 && alignof(SourceInfo) == 2, "SourceInfo layout changed");
static_assert(offsetof(SegmentHeader, heartbeat_ns) == 16 && offsetof(SegmentHeader, state) == 24 &&
              offsetof(SegmentHeader, delay_frames) == 28 && offsetof(SegmentHeader, device_name) == 32 &&
              offsetof(SegmentHeader, source_count) == 80 && offsetof(SegmentHeader, sources) == 84 &&
              offsetof(SegmentHeader, destinations) == 3412 && offsetof(SegmentHeader, ring_frames) == 4244 &&
              sizeof(SegmentHeader) == 4248, "SegmentHeader layout changed");

constexpr int kMaxSources = 64, kMaxDestinations = 16, kMaxRings = kMaxSources + kMaxDestinations;
constexpr int kMaxChannels = 2;          // per source or destination
constexpr uint64_t kSegmentAlign = 64;   // every part of the segment starts on a 64-byte boundary
constexpr uint64_t alignUp(uint64_t n) { return (n + kSegmentAlign - 1) & ~(kSegmentAlign - 1); }

// The whole segment, in this order, each part aligned to 64 bytes:
//    0                        SegmentHeader
//    ringHeaderOffset(r)      one RingHeader per ring, in its own 64-byte slot: rings 0 .. source_count-1 are the
//                             sources in order, then the destinations (SourceInfo.ring says which, and each ring
//                             belongs to exactly one source or destination)
//    sampleOffset[r]          ring r's samples: ring_frames * channels floats, interleaved, in ring order
//    size                     = end of the last sample array, aligned up to 64
// Ring r's channels are those of the source or destination that names it; its capacity is ring_frames.
static_assert(sizeof(RingHeader) <= kSegmentAlign && alignof(RingHeader) <= kSegmentAlign, "RingHeader slot");
constexpr uint64_t ringHeaderOffset(int ring) { return alignUp(sizeof(SegmentHeader)) + uint64_t(ring) * kSegmentAlign; }

// Offsets of each ring's samples and the total size, from the ring count, ring_frames and each ring's channels.
// 64-bit arithmetic: with at most kMaxRings rings of at most kMaxChannels channels it cannot overflow.
inline uint64_t segmentOffsets(int ring_count, uint32_t ring_frames, const uint8_t* ring_channels,
                               uint64_t* sample_offset) {
    uint64_t at = ringHeaderOffset(ring_count);
    for (int r = 0; r < ring_count; ++r) {
        sample_offset[r] = at;
        at = alignUp(at + uint64_t(ring_frames) * ring_channels[r] * sizeof(float));
    }
    return at;
}

} // namespace bridge
