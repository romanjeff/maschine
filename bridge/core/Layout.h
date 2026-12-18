// The shared-memory segment's layout, shared by bridged and the plug-ins. Built in place in mapped memory:
// standard-layout, no pointers, lock-free atomics only. Never copy these by value.
#pragma once

#include <atomic>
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
};

static_assert(std::atomic<uint64_t>::is_always_lock_free && std::atomic<uint32_t>::is_always_lock_free &&
              std::atomic<int32_t>::is_always_lock_free, "segment atomics must be lock-free in shared memory");
static_assert(std::is_standard_layout_v<SourceInfo> && std::is_standard_layout_v<SegmentHeader>,
              "the segment is shared between processes");

} // namespace bridge
