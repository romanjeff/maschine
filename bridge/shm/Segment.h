// One shared-memory segment per device, written by bridged: the header of core/Layout.h, one ring per source and
// per destination, and their samples (layout in core/Layout.h). bridged side only; plug-ins use BridgeClient.
#pragma once

#include "core/Layout.h"
#include "core/Ring.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bridge {

// What bridged knows about a device when it creates its segment (ruling 2: plain values, the header is built in
// place in the mapping). SourceInfo.ring is ignored: create() numbers the rings itself (sources, then destinations).
struct SegmentLayout {
    double rate = 0;               // Maschine rate the rings run at, in Hz (stored rounded)
    std::string device_name, serial;
    std::vector<SourceInfo> sources, destinations;
    uint32_t ring_frames = 0;      // capacity of every ring, in frames (bridged: 1 s at 48000 = 48000)
};

class Segment {
public:
    // Creates <shm_dir>/bridge-<serial>: fixed size, group audio, mode 0660. The file is built completely under a
    // temporary name and renamed into place, so a reader never sees half a header; an existing segment of that
    // serial is replaced, never resized (clients still mapping the old one see its heartbeat go stale until they
    // attach again). Returns nullptr with `why` on any failure, including a missing group "audio".
    static std::unique_ptr<Segment> create(const SegmentLayout& layout, std::string& why,
                                           const std::string& shm_dir = "/dev/shm");
    ~Segment();   // state = stopped, unmaps, removes the file if it is still this segment's
    Segment(const Segment&) = delete;
    Segment& operator=(const Segment&) = delete;

    SegmentHeader& header() { return *header_; }
    RingView source(int i);        // 0 <= i < source_count
    RingView destination(int i);   // 0 <= i < destination_count
    void beat(uint64_t now_ns) { header_->heartbeat_ns.store(now_ns, std::memory_order_release); }  // every 10 ms
    const std::string& path() const { return path_; }

private:
    Segment() = default;
    RingView ring(int r);

    std::string path_;
    void* base_ = nullptr;
    uint64_t size_ = 0;
    SegmentHeader* header_ = nullptr;
    uint64_t sampleOffset_[kMaxRings] = {};
    uint64_t dev_ = 0, ino_ = 0;   // of the file this created, so that ~Segment never removes a successor's
};

namespace shm_detail {
// Shared by Segment and the clock segment. Creates `path`'s content as <path>.tmp-<pid> (0660, group audio,
// `size` bytes of zeros) and maps it read-write; the caller fills it and then calls publishFile().
bool createFile(const std::string& path, uint64_t size, void** base, uint64_t* dev, uint64_t* ino, std::string& why);
bool publishFile(const std::string& path, std::string& why);   // renames <path>.tmp-<pid> to path
bool validSerial(const std::string& serial);                    // [A-Za-z0-9._-], 1..64 chars, not starting with '.'
uint64_t monotonicNs();                                         // CLOCK_MONOTONIC in ns
} // namespace shm_detail

} // namespace bridge
