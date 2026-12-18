#include "shm/BridgeClient.h"

#include "core/Ring.h"
#include "shm/Segment.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace bridge {

namespace {

constexpr uint64_t kStaleNs = 200000000;   // heartbeat older than 200 ms: bridged is not running

bool terminated(const char* s, size_t n) { return memchr(s, '\0', n) != nullptr; }

// bridged runs: its clock segment is there and some device segment of it beats. (It has no beat of its own; with
// no device segment at all this says no.) Worker thread only: it lists the folder and reads headers.
bool bridgedAlive(const std::string& shm_dir) {
    struct stat st{};
    if (stat((shm_dir + "/bridge-clock").c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    DIR* dir = opendir(shm_dir.c_str());
    if (!dir) return false;
    const uint64_t now = shm_detail::monotonicNs();
    bool alive = false;
    for (const dirent* e = readdir(dir); e && !alive; e = readdir(dir)) {
        const std::string name = e->d_name;
        if (name.rfind("bridge-", 0) != 0 || name == "bridge-clock" || name.find(".tmp-") != std::string::npos)
            continue;
        const int fd = open((shm_dir + "/" + name).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0) continue;
        uint32_t magic = 0;
        uint64_t beat = 0;
        if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
            pread(fd, &magic, sizeof magic, offsetof(SegmentHeader, magic)) == ssize_t(sizeof magic) &&
            pread(fd, &beat, sizeof beat, offsetof(SegmentHeader, heartbeat_ns)) == ssize_t(sizeof beat))
            alive = magic == kMagic && int64_t(now - beat) <= int64_t(kStaleNs);
        close(fd);
    }
    closedir(dir);
    return alive;
}

bool isDir(const std::string& path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// Everything read() and sources() rely on, checked against the mapped length. Fills the ring channels on success.
bool validSegment(const char* base, uint64_t length, uint8_t* ring_channels) {
    if (length < sizeof(SegmentHeader)) return false;
    const auto* h = reinterpret_cast<const SegmentHeader*>(base);
    if (h->magic != kMagic || h->version != kLayoutVersion || h->size != length) return false;
    if (h->source_count > kMaxSources || h->destination_count > kMaxDestinations || h->ring_frames < 4) return false;
    if (!terminated(h->device_name, sizeof h->device_name)) return false;
    const int sources = h->source_count, rings = sources + h->destination_count;
    bool named[kMaxRings] = {};
    for (int i = 0; i < rings; ++i) {
        const SourceInfo& s = i < sources ? h->sources[i] : h->destinations[i - sources];
        if (!terminated(s.name, sizeof s.name) || s.channels < 1 || s.channels > kMaxChannels) return false;
        if (s.ring >= rings || named[s.ring]) return false;   // each ring belongs to exactly one source/destination
        named[s.ring] = true;
        ring_channels[s.ring] = s.channels;
    }
    uint64_t offsets[kMaxRings];
    if (segmentOffsets(rings, h->ring_frames, ring_channels, offsets) != length) return false;
    for (int r = 0; r < rings; ++r) {
        const auto* rh = reinterpret_cast<const RingHeader*>(base + ringHeaderOffset(r));
        if (rh->capacity != h->ring_frames || rh->channels != ring_channels[r]) return false;
    }
    return true;
}

} // namespace

const char* BridgeClient::statusText(Status s) {
    switch (s) {
        case Status::Ok: return "Ok";
        case Status::NotInstalled: return "not installed";
        case Status::NotRunning: return "bridge not running";
        case Status::NotConnected: return "not connected";
        case Status::RateNotSupported: return "rate not supported";
        case Status::BadSegment: return "bad segment";
    }
    return "bad segment";
}

BridgeClient::BridgeClient(std::string shm_dir, std::string install_dir)
    : shmDir_(std::move(shm_dir)), installDir_(std::move(install_dir)), current_(&slots_[0]) {
    slots_[0].why = isDir(installDir_) ? Status::NotRunning : Status::NotInstalled;
}

BridgeClient::~BridgeClient() {
    unmap(slots_[0]);
    unmap(slots_[1]);
}

void BridgeClient::unmap(Slot& s) {
    if (s.base) munmap(s.base, size_t(s.size));
    s.base = nullptr;
    s.size = 0;
    s.header = nullptr;
    s.sourceCount = 0;
}

void BridgeClient::fill(Slot& s, const std::string& serial) {
    unmap(s);
    const Status missing = isDir(installDir_) ? Status::NotRunning : Status::NotInstalled;
    s.why = missing;
    if (!shm_detail::validSerial(serial)) return;
    const std::string path = shmDir_ + "/bridge-" + serial;
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        if (errno != ENOENT) s.why = Status::BadSegment;
        else if (missing == Status::NotRunning && bridgedAlive(shmDir_)) s.why = Status::NotConnected;   // not plugged
        return;
    }
    s.why = Status::BadSegment;
    struct stat st{};
    void* p = MAP_FAILED;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= off_t(sizeof(SegmentHeader)) &&
        uint64_t(st.st_size) <= UINT32_MAX)
        p = mmap(nullptr, size_t(st.st_size), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return;
    const uint64_t length = uint64_t(st.st_size);
    uint8_t channels[kMaxRings] = {};
    if (!validSegment(static_cast<const char*>(p), length, channels)) {
        munmap(p, size_t(length));
        return;
    }
    char* base = static_cast<char*>(p);
    const auto* h = reinterpret_cast<const SegmentHeader*>(base);
    uint64_t offsets[kMaxRings];
    segmentOffsets(h->source_count + h->destination_count, h->ring_frames, channels, offsets);
    s.base = p;
    s.size = length;
    s.header = h;
    s.sourceCount = h->source_count;
    for (int i = 0; i < s.sourceCount; ++i) {
        const int r = h->sources[i].ring;
        // Read-only mapping: RingView::read() only loads (written_to and the samples).
        s.ring[i] = reinterpret_cast<RingHeader*>(base + ringHeaderOffset(r));
        s.samples[i] = reinterpret_cast<float*>(base + offsets[r]);
        s.channels[i] = channels[r];
    }
    s.why = Status::Ok;
}

void BridgeClient::attach(const std::string& device_serial) {
    std::lock_guard<std::mutex> lock(attachMutex_);
    Slot* old = current_.load(std::memory_order_seq_cst);
    Slot* next = old == &slots_[0] ? &slots_[1] : &slots_[0];
    // `next` is not current, so no reader uses it: one that still bumps its count sees that and backs off (enter()).
    fill(*next, device_serial);
    next->generation = ++generation_;
    current_.store(next, std::memory_order_seq_cst);
    // Every reader that entered `old` before the switch leaves it within one read(); then nobody can enter it.
    while (old->readers.load(std::memory_order_seq_cst) != 0) {
        const timespec pause{0, 50000};
        nanosleep(&pause, nullptr);
    }
    unmap(*old);
}

const BridgeClient::Slot* BridgeClient::enter() const {
    for (;;) {
        Slot* s = current_.load(std::memory_order_seq_cst);
        s->readers.fetch_add(1, std::memory_order_seq_cst);
        if (current_.load(std::memory_order_seq_cst) == s) return s;
        s->readers.fetch_sub(1, std::memory_order_seq_cst);   // attach() switched in between: try the new one
    }
}

BridgeClient::Status BridgeClient::statusOf(const Slot& s, uint64_t now_ns) {
    if (!s.header) return s.why;
    const uint64_t beat = s.header->heartbeat_ns.load(std::memory_order_acquire);
    if (int64_t(now_ns - beat) > int64_t(kStaleNs)) return Status::NotRunning;   // a beat newer than now is fresh
    switch (s.header->state.load(std::memory_order_acquire)) {
        case 0: case 1: return Status::NotRunning;
        case 2: return Status::Ok;
        case 3: return Status::NotConnected;
        case 4: return Status::RateNotSupported;
        default: return Status::BadSegment;
    }
}

BridgeClient::Status BridgeClient::status(uint64_t now_ns) const {
    const Slot* s = enter();
    const Status st = statusOf(*s, now_ns);
    leave(s);
    return st;
}

int BridgeClient::read(int source, FrameIndex block_start, int offset_frames, float* const* out, int out_channels,
                       int frames, uint64_t now_ns) {
    if (frames <= 0 || out_channels <= 0 || !out) return 0;
    const Slot* s = enter();
    const bool valid = s->header && source >= 0 && source < s->sourceCount;
    const bool ok = valid && statusOf(*s, now_ns) == Status::Ok;
    if (source != lastSource_ || s->generation != lastGeneration_) {   // another signal: start from silence
        fadePos_ = 0;
        fadingOut_ = false;
        mirror_ = -1;
        lastSource_ = source;
        lastGeneration_ = s->generation;
    }
    const int ch = valid ? s->channels[source] : 0;
    const FrameIndex first = block_start - offset_frames;
    bool allOn = true;
    for (int done = 0; done < frames;) {
        const int n = std::min(frames - done, kMaxBlock);
        int good0 = 0, good1 = 0;
        if (valid) {
            bool complete = false;
            RingView(s->ring[source], s->samples[source])
                .read(first + done, scratch_.data(), n, &complete, &good0, &good1);
        }
        for (int i = 0; i < n; ++i) {
            const bool there = i >= good0 && i < good1;
            if (fadingOut_ && fadePos_ == 0) { fadingOut_ = false; mirror_ = -1; }
            const bool on = ok && there && !fadingOut_;
            allOn = allOn && on;
            if (!on && fadePos_ > 0) fadingOut_ = true;
            if (fadingOut_ && !there && mirror_ < 0) mirror_ = 0;   // nothing left to fade: the mirror from here
            const float* in = scratch_.data() + size_t(i) * size_t(ch);
            if (mirror_ >= 0) {   // frame g + k: the one played 2k + 1 frames ago, g - 1 - k (k < 64 while gain > 0)
                in = history_.data() + size_t((historyAt_ + kHistory - 1 - 2 * mirror_) % kHistory) * kMaxChannels;
                ++mirror_;
            } else if (!there) {
                in = nullptr;   // silence (the gain is 0 here)
            }
            const float gain = float(fadePos_) * (1.0f / kFadeFrames);
            float* h = history_.data() + size_t(historyAt_) * kMaxChannels;
            for (int c = 0; c < kMaxChannels; ++c) h[c] = in && c < ch ? in[c] : 0.0f;   // in may be h itself
            historyAt_ = (historyAt_ + 1) % kHistory;
            for (int c = 0; c < out_channels; ++c) out[c][done + i] = c < ch ? h[c] * gain : 0.0f;
            if (on) fadePos_ += fadePos_ < kFadeFrames;
            else fadePos_ -= fadePos_ > 0;
        }
        done += n;
    }
    leave(s);
    return allOn ? frames : 0;
}

std::vector<SourceInfo> BridgeClient::sources() const {
    std::vector<SourceInfo> v;
    const Slot* s = enter();
    if (s->header) {
        v.assign(s->header->sources, s->header->sources + s->sourceCount);
        for (SourceInfo& i : v) i.name[sizeof i.name - 1] = '\0';   // validated at attach(); kept so regardless
    }
    leave(s);
    return v;
}

int BridgeClient::delayFrames() const {
    const Slot* s = enter();
    const int d = s->header ? s->header->delay_frames.load(std::memory_order_acquire) : 0;
    leave(s);
    return d;
}

bool BridgeClient::mapped() const {
    const Slot* s = enter();
    const bool m = s->header != nullptr;
    leave(s);
    return m;
}

} // namespace bridge
