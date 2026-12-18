#include "shm/ClockShare.h"

#include "shm/Segment.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <fcntl.h>
#include <grp.h>
#include <new>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

// ThreadSanitizer does not model fences and warns; the seqlock's fields are relaxed atomics, so it has no race to
// report (see core/Ring.cpp for the same choice).
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wtsan"
#endif

namespace bridge {

namespace {

constexpr uint64_t kValid = 1ull << 63, kModeCts = 1ull << 62;
constexpr int kTagShift = 48;
constexpr uint64_t kTagMask = 0x3FFF, kFrameMask = (1ull << kTagShift) - 1;
// Time mode: the tag counts units of 2^17 ns (131 us); a block is +-8 units (1.05 ms) around its first caller.
// +-, not +: a later caller may have read the clock before the first one won the CAS.
constexpr int kUnitShift = 17;
constexpr uint64_t kWindowUnits = 8;
constexpr FrameIndex kMaxSeed = FrameIndex(1) << 47;

uint64_t tagFor(int64_t cts, uint64_t now_ns) {
    if (cts >= 0) return kValid | kModeCts | ((uint64_t(cts) & kTagMask) << kTagShift);
    return kValid | (((now_ns >> kUnitShift) & kTagMask) << kTagShift);
}

bool sameBlock(uint64_t word, int64_t cts, uint64_t now_ns) {
    if (!(word & kValid)) return false;
    const uint64_t tag = (word >> kTagShift) & kTagMask;
    if (cts >= 0) return (word & kModeCts) && tag == (uint64_t(cts) & kTagMask);
    if (word & kModeCts) return false;
    const uint64_t d = ((now_ns >> kUnitShift) - tag) & kTagMask;
    return d < kWindowUnits || d > kTagMask + 1 - kWindowUnits;
}

bool validClock(const ClockSegment* c) {
    return c->magic == kClockMagic && c->version == kClockVersion && c->size == sizeof(ClockSegment);
}

// Opens and maps <dir>/bridge-clock if it is a regular file of the right size; nullptr otherwise.
void* mapClock(const std::string& path, bool writable, uint64_t* dev, uint64_t* ino, std::string& why) {
    const int fd = open(path.c_str(), (writable ? O_RDWR : O_RDONLY) | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) { why = "no clock segment " + path; return nullptr; }
    struct stat st{};
    void* p = MAP_FAILED;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == off_t(sizeof(ClockSegment)))
        p = mmap(nullptr, sizeof(ClockSegment), writable ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) { why = "clock segment " + path + " has the wrong size or cannot be mapped"; return nullptr; }
    if (!validClock(static_cast<const ClockSegment*>(p))) {
        munmap(p, sizeof(ClockSegment));
        why = "clock segment " + path + " is not valid";
        return nullptr;
    }
    if (dev) *dev = uint64_t(st.st_dev);
    if (ino) *ino = uint64_t(st.st_ino);
    return p;
}

// The seqlock read: true with a consistent sample; false if none was published or a writer is busy.
bool readSample(const ClockSegment* c, ClockReading& out) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint64_t q1 = c->seq.load(std::memory_order_acquire);
        if (q1 & 1) continue;
        if (q1 == 0) return false;
        ClockReading r;
        r.seq = q1;
        r.now_ns = c->now_ns.load(std::memory_order_relaxed);
        r.frame = c->frame.load(std::memory_order_relaxed);
        r.rate = std::bit_cast<double>(c->rate_bits.load(std::memory_order_relaxed));
        r.block_frames = c->block_frames.load(std::memory_order_relaxed);
        r.pid = c->pid.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (c->seq.load(std::memory_order_relaxed) != q1) continue;
        if (r.block_frames == 0) return false;   // "no sample": left by a repair, see ClockShare::attach
        out = r;
        return true;
    }
    return false;
}

} // namespace

ClockReader::~ClockReader() {
    if (seg_) munmap(const_cast<ClockSegment*>(seg_), sizeof(ClockSegment));
}

bool ClockReader::open(const std::string& shm_dir, std::string& why) {
    void* p = mapClock(shm_dir + "/bridge-clock", false, nullptr, nullptr, why);
    if (!p) return false;
    if (seg_) munmap(const_cast<ClockSegment*>(seg_), sizeof(ClockSegment));
    seg_ = static_cast<const ClockSegment*>(p);
    return true;
}

bool ClockReader::read(ClockReading& out) const { return seg_ && readSample(seg_, out); }

// Not a function-local static: constant-initialised at load time, so there is no guard variable and no lock on
// the first call, which may come from process().
static constinit ClockShare gClockShare;

ClockShare& ClockShare::instance() { return gClockShare; }

ClockShare::~ClockShare() {
    for (int i = 0; i < mapCount_; ++i) munmap(maps_[i], sizeof(ClockSegment));
}

bool ClockShare::createSegment(const std::string& shm_dir, std::string& why) {
    const std::string path = shm_dir + "/bridge-clock";
    // Keep a valid one: plug-ins that mapped it keep publishing into it across bridged restarts.
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0) {
        std::string ignored;
        void* p = mapClock(path, false, nullptr, nullptr, ignored);
        if (p) {
            munmap(p, sizeof(ClockSegment));
            group* found = nullptr;
            group g{};
            char buf[4096];
            const bool ok = getgrnam_r("audio", &g, buf, sizeof buf, &found) == 0 && found &&
                            fchown(fd, uid_t(-1), found->gr_gid) == 0 && fchmod(fd, 0660) == 0;
            close(fd);
            if (!ok) why = "cannot set group audio, mode 0660 on " + path;
            return ok;
        }
        close(fd);
    }
    void* base = nullptr;
    uint64_t dev, ino;
    if (!shm_detail::createFile(path, sizeof(ClockSegment), &base, &dev, &ino, why)) return false;
    auto* c = new (base) ClockSegment;
    c->magic = kClockMagic;
    c->version = kClockVersion;
    c->size = sizeof(ClockSegment);
    c->reserved = 0;
    munmap(base, sizeof(ClockSegment));
    return shm_detail::publishFile(path, why);
}

bool ClockShare::attach(const std::string& shm_dir, std::string& why) {
    std::lock_guard<std::mutex> lock(attachMutex_);
    const std::string path = shm_dir + "/bridge-clock";
    struct stat st{};
    if (seg_.load(std::memory_order_relaxed) && stat(path.c_str(), &st) == 0 && uint64_t(st.st_dev) == dev_ &&
        uint64_t(st.st_ino) == ino_)
        return true;   // still the same file
    if (mapCount_ == kMaxMaps) { why = "clock segment replaced too often"; return false; }
    uint64_t dev = 0, ino = 0;
    void* p = mapClock(path, true, &dev, &ino, why);
    if (!p) return false;
    auto* c = static_cast<ClockSegment*>(p);
    pid_.store(uint32_t(getpid()), std::memory_order_relaxed);

    // The last sample, possibly from a Maschine process that died mid-sample (seq odd): then its fields are each
    // whole but from up to two adjacent blocks, good enough to continue the counter; and the odd seq is repaired
    // into "no sample" (block_frames 0) so that bridged never takes the torn one. This process has not published
    // into this mapping yet, so an odd seq here is not one of its own writers.
    ClockReading last{};
    bool have = false;
    const uint64_t q = c->seq.load(std::memory_order_acquire);
    if (q & 1) {
        last.now_ns = c->now_ns.load(std::memory_order_relaxed);
        last.frame = c->frame.load(std::memory_order_relaxed);
        last.rate = std::bit_cast<double>(c->rate_bits.load(std::memory_order_relaxed));
        last.block_frames = c->block_frames.load(std::memory_order_relaxed);
        last.pid = c->pid.load(std::memory_order_relaxed);
        have = last.block_frames > 0;
        c->block_frames.store(0, std::memory_order_relaxed);
        c->seq.store(q + 1, std::memory_order_release);
    } else {
        have = readSample(c, last);
    }
    // Maschine restarted, or this library was unloaded and loaded again in the same process (a sample of this pid,
    // but this ClockShare has never attached: an older copy wrote it): continue where the old counter would be now,
    // never below it (bridged's rings only move forward, so a counter starting again at 0 would read silence for
    // good). A ClockShare that attached before is the one counting: a later attach (the file replaced) leaves it be.
    if (have && (last.pid != uint32_t(getpid()) || mapCount_ == 0) && last.rate > 0 && last.rate < 1e6 &&
        last.frame >= 0 && last.frame < kMaxSeed) {
        const uint64_t now = shm_detail::monotonicNs();
        const double elapsed = now > last.now_ns ? double(now - last.now_ns) * 1e-9 : 0.0;
        const double seed = double(last.frame) + last.block_frames + std::floor(elapsed * last.rate);
        if (seed < double(kMaxSeed)) {
            const uint64_t s = uint64_t(seed);
            uint64_t w = word_.load(std::memory_order_acquire);
            // Below the seed: jump there, and make the next caller start a new block (valid bit cleared).
            while ((w & kFrameMask) < s && !word_.compare_exchange_weak(w, s, std::memory_order_acq_rel)) {}
        }
    }
    maps_[mapCount_++] = p;
    dev_ = dev;
    ino_ = ino;
    seg_.store(c, std::memory_order_release);
    return true;
}

FrameIndex ClockShare::blockStart(int block_frames, double rate, int64_t continuous_time_samples_or_minus1,
                                  Publish publish) {
    return blockStartAt(block_frames, rate, continuous_time_samples_or_minus1, shm_detail::monotonicNs(), publish);
}

FrameIndex ClockShare::blockStartAt(int block_frames, double rate, int64_t cts, uint64_t now_ns, Publish mode) {
    const int n = std::clamp(block_frames, 0, kMaxBlock);
    uint64_t w = word_.load(std::memory_order_acquire);
    for (;;) {
        if (sameBlock(w, cts, now_ns)) {
            const FrameIndex start = FrameIndex(w & kFrameMask) - n;   // all callers of a block pass one n
            if (mode == Publish::Always && n > 0) publish(start, n, rate, now_ns);
            return start;
        }
        const uint64_t start = w & kFrameMask;
        const uint64_t next = tagFor(cts, now_ns) | ((start + uint64_t(n)) & kFrameMask);
        if (word_.compare_exchange_weak(w, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
            if (mode != Publish::Never && n > 0) publish(FrameIndex(start), n, rate, now_ns);
            return FrameIndex(start);
        }
    }
}

void ClockShare::publish(FrameIndex frame, int block_frames, double rate, uint64_t now_ns) {
    ClockSegment* c = seg_.load(std::memory_order_acquire);
    if (!c) return;
    uint64_t q = c->seq.load(std::memory_order_relaxed);
    if ((q & 1) || !c->seq.compare_exchange_strong(q, q + 1, std::memory_order_acquire, std::memory_order_relaxed))
        return;   // another writer is busy: skip this block's sample rather than wait
    std::atomic_thread_fence(std::memory_order_release);
    c->now_ns.store(now_ns, std::memory_order_relaxed);
    c->frame.store(frame, std::memory_order_relaxed);
    c->rate_bits.store(std::bit_cast<uint64_t>(rate), std::memory_order_relaxed);
    c->block_frames.store(uint32_t(block_frames), std::memory_order_relaxed);
    c->pid.store(pid_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    c->seq.store(q + 2, std::memory_order_release);
}

} // namespace bridge
