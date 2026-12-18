// Plug-in side of a device segment: maps it read-only, validates all of it once, then reads rings from process().
//
// Threads: read() from one audio thread at a time per client (it keeps the fade state); status() from any thread;
// attach() and sources() from any non-audio thread (attach() may wait, briefly, for a read() in progress to leave
// the mapping it replaces). attach() and read() may run at the same time: the client keeps two mapping slots and a
// reader count per slot, so a mapping is unmapped only after every reader has left it.
//
// bridged restarting makes a new segment file: a client still mapping the old one sees a stale heartbeat
// (NotRunning) until the host calls attach() again (Task 8 re-attaches from a non-audio thread).
//
// Safety: attach() checks everything read() and sources() rely on (see attach()); a segment that fails any check is
// BadSegment and is never read. The checks hold for the values at attach(): bridged (root) never changes the header's
// counts, ring headers' capacity/channels or the file size while the segment exists.
#pragma once

#include "core/Frames.h"
#include "core/Layout.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace bridge {

class BridgeClient {
public:
    enum class Status { Ok, NotInstalled, NotRunning, NotConnected, RateNotSupported, BadSegment };
    static const char* statusText(Status);   // "Ok", "not installed", "bridge not running", ...

    explicit BridgeClient(std::string shm_dir = "/dev/shm", std::string install_dir = "/ni/bridge");
    ~BridgeClient();   // no read() may be running
    BridgeClient(const BridgeClient&) = delete;
    BridgeClient& operator=(const BridgeClient&) = delete;

    // Outside process(): maps <shm_dir>/bridge-<serial> and validates magic, version, header.size == file size,
    // source_count <= 64, destination_count <= 16, ring_frames >= 4, names NUL-terminated, channels 1..2, every
    // SourceInfo.ring < ring count and each ring named exactly once, every ring header's capacity == ring_frames and
    // channels == its source's, and the layout's size == header.size (so every sample array lies in the mapping).
    void attach(const std::string& device_serial);

    // No segment: NotInstalled without <install_dir>; NotConnected if bridged runs (its clock segment is there and
    // another device segment beats: the device is not plugged in); else NotRunning (all as of attach()). Heartbeat
    // older than 200 ms: NotRunning. Else by header.state: 2 Ok, 3 NotConnected, 4 RateNotSupported, 0/1 NotRunning,
    // other values BadSegment. No system call.
    Status status(uint64_t now_ns) const;

    // Reads frames [block_start - offset_frames, + frames) of source `source` into out[0 .. out_channels-1]
    // (planar). Source channels beyond out_channels are dropped; out channels beyond the source's are zeroed.
    // Gain, per frame: fades over kFadeFrames to 1 while the status is Ok and the frame is in the ring, to 0
    // otherwise (and starts at 0 after a change of source or of mapping). A fade out, once begun, goes all the way to
    // 0 before the gain rises again, so a short gap never splices two signals at full level. Frames that are missing
    // (not written yet, or overwritten) have nothing to fade: from the first one on, the fade plays a mirror of what
    // this client just played (frame g + k sounds frame g - 1 - k), so silence never begins with a jump to zero, a
    // click (Task 11 bug 2). Returns `frames` if the status was Ok and the read complete, else 0. No allocation, no
    // lock, no wait, no system call (now_ns comes from the caller).
    int read(int source, FrameIndex block_start, int offset_frames, float* const* out, int out_channels, int frames,
             uint64_t now_ns);

    std::vector<SourceInfo> sources() const;   // outside process(); empty unless a valid segment is attached

    // The header's delay_frames (the stream's fixed delay, in Maschine frames), 0 unless a valid segment is
    // attached. Any thread; no allocation, no lock, no system call.
    int delayFrames() const;
    // A valid segment is mapped (whatever its status). Any thread; no allocation, no lock, no system call.
    bool mapped() const;

private:
    struct Slot {
        mutable std::atomic<int> readers{0};
        uint64_t generation = 0;         // a new value for every attach()
        void* base = nullptr;            // nullptr: no valid mapping, see `why`
        uint64_t size = 0;
        Status why = Status::NotInstalled;
        const SegmentHeader* header = nullptr;
        int sourceCount = 0;
        RingHeader* ring[kMaxSources] = {};
        float* samples[kMaxSources] = {};
        uint8_t channels[kMaxSources] = {};
    };

    const Slot* enter() const;           // the current slot, with its reader count held
    static void leave(const Slot* s) { s->readers.fetch_sub(1, std::memory_order_seq_cst); }
    static Status statusOf(const Slot& s, uint64_t now_ns);
    void fill(Slot& s, const std::string& serial);
    static void unmap(Slot& s);

    const std::string shmDir_, installDir_;
    Slot slots_[2];
    std::atomic<Slot*> current_;
    std::mutex attachMutex_;
    uint64_t generation_ = 0;            // attach() only, under attachMutex_

    // read() state, audio thread only. Gain = fadePos_ / kFadeFrames, exact in float.
    static constexpr int kHistory = 2 * kFadeFrames;   // the mirror reaches back 2k + 1 frames at fade frame k < 64
    int fadePos_ = 0;
    bool fadingOut_ = false;             // a fade out runs until the gain is 0
    int mirror_ = -1;                    // >= 0: frames of the mirror played so far in this fade out
    int lastSource_ = -1;
    uint64_t lastGeneration_ = 0;
    std::array<float, size_t(kMaxBlock) * kMaxChannels> scratch_{};
    std::array<float, size_t(kHistory) * kMaxChannels> history_{};   // the source frames last played, before gain
    int historyAt_ = 0;                  // where the next frame goes
};

} // namespace bridge
