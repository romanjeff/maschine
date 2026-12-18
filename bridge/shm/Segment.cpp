#include "shm/Segment.h"

#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <grp.h>
#include <new>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace bridge {

namespace shm_detail {

static std::string tmpPath(const std::string& path) { return path + ".tmp-" + std::to_string(getpid()); }

static std::string sysError(const char* what, const std::string& path) {
    return std::string(what) + " " + path + ": " + strerror(errno);
}

static bool audioGid(gid_t* gid, std::string& why) {
    group g{}, *found = nullptr;
    char buf[4096];
    const int rc = getgrnam_r("audio", &g, buf, sizeof buf, &found);
    if (rc != 0 || !found) {
        why = "group \"audio\" not found; the segment must be group audio, mode 0660";
        return false;
    }
    *gid = found->gr_gid;
    return true;
}

bool createFile(const std::string& path, uint64_t size, void** base, uint64_t* dev, uint64_t* ino, std::string& why) {
    gid_t gid;
    if (!audioGid(&gid, why)) return false;
    const std::string tmp = tmpPath(path);
    unlink(tmp.c_str());   // a leftover of an earlier run of this pid
    const int fd = open(tmp.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) { why = sysError("cannot create", tmp); return false; }
    struct stat st{};
    // fchown/fchmod after creating: the umask cannot take bits away and nobody else can open it before.
    bool ok = ftruncate(fd, off_t(size)) == 0 && fchown(fd, uid_t(-1), gid) == 0 && fchmod(fd, 0660) == 0 &&
              fstat(fd, &st) == 0;
    if (!ok) why = sysError("cannot size or set group/mode of", tmp);
    void* p = MAP_FAILED;
    if (ok) {
        p = mmap(nullptr, size_t(size), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (p == MAP_FAILED) { why = sysError("cannot map", tmp); ok = false; }
    }
    close(fd);
    if (!ok) { unlink(tmp.c_str()); return false; }
    *base = p;
    *dev = uint64_t(st.st_dev);
    *ino = uint64_t(st.st_ino);
    return true;
}

bool publishFile(const std::string& path, std::string& why) {
    const std::string tmp = tmpPath(path);
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        why = sysError("cannot rename to", path);
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

bool validSerial(const std::string& serial) {
    if (serial.empty() || serial.size() > 64 || serial[0] == '.') return false;
    for (const char c : serial)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '-'))
            return false;
    return true;
}

uint64_t monotonicNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

} // namespace shm_detail

namespace {
bool terminated(const char* s, size_t n) { return memchr(s, '\0', n) != nullptr; }

bool checkInfos(const std::vector<SourceInfo>& infos, size_t max, const char* what, std::string& why) {
    if (infos.size() > max) { why = std::string("too many ") + what; return false; }
    for (const SourceInfo& s : infos) {
        if (s.channels < 1 || s.channels > kMaxChannels) { why = std::string(what) + ": channels must be 1 or 2"; return false; }
        if (!terminated(s.name, sizeof s.name)) { why = std::string(what) + ": name not terminated"; return false; }
    }
    return true;
}
} // namespace

std::unique_ptr<Segment> Segment::create(const SegmentLayout& layout, std::string& why, const std::string& shm_dir) {
    if (!shm_detail::validSerial(layout.serial)) { why = "invalid serial \"" + layout.serial + "\""; return nullptr; }
    if (layout.device_name.size() >= sizeof(SegmentHeader::device_name)) { why = "device name too long"; return nullptr; }
    if (!checkInfos(layout.sources, kMaxSources, "sources", why) ||
        !checkInfos(layout.destinations, kMaxDestinations, "destinations", why))
        return nullptr;
    if (layout.ring_frames < 4) { why = "ring_frames must be at least 4"; return nullptr; }
    if (!(layout.rate > 0 && layout.rate < 1e6)) { why = "invalid rate"; return nullptr; }

    const int sources = int(layout.sources.size()), rings = sources + int(layout.destinations.size());
    uint8_t channels[kMaxRings];
    for (int r = 0; r < rings; ++r)
        channels[r] = r < sources ? layout.sources[size_t(r)].channels : layout.destinations[size_t(r - sources)].channels;
    std::unique_ptr<Segment> seg(new Segment);
    const uint64_t size = segmentOffsets(rings, layout.ring_frames, channels, seg->sampleOffset_);
    if (size > UINT32_MAX) { why = "segment larger than 4 GiB"; return nullptr; }

    seg->path_ = shm_dir + "/bridge-" + layout.serial;
    if (!shm_detail::createFile(seg->path_, size, &seg->base_, &seg->dev_, &seg->ino_, why)) return nullptr;
    seg->size_ = size;

    // Build in place on the zeroed file; nobody can see it until publishFile().
    char* base = static_cast<char*>(seg->base_);
    auto* h = new (base) SegmentHeader;
    h->magic = kMagic;
    h->version = kLayoutVersion;
    h->size = uint32_t(size);
    h->rate = uint32_t(layout.rate + 0.5);
    h->heartbeat_ns.store(0, std::memory_order_relaxed);
    h->state.store(0, std::memory_order_relaxed);
    h->delay_frames.store(0, std::memory_order_relaxed);
    memset(h->device_name, 0, sizeof h->device_name);
    memcpy(h->device_name, layout.device_name.data(), layout.device_name.size());
    h->source_count = uint16_t(sources);
    h->destination_count = uint16_t(rings - sources);
    memset(h->sources, 0, sizeof h->sources);
    memset(h->destinations, 0, sizeof h->destinations);
    for (int r = 0; r < rings; ++r) {
        SourceInfo& info = r < sources ? h->sources[r] : h->destinations[r - sources];
        info = r < sources ? layout.sources[size_t(r)] : layout.destinations[size_t(r - sources)];
        info.ring = uint16_t(r);
        auto* rh = new (base + ringHeaderOffset(r)) RingHeader;
        rh->written_to.store(0, std::memory_order_relaxed);
        rh->capacity = layout.ring_frames;
        rh->channels = channels[r];
    }
    h->ring_frames = layout.ring_frames;
    seg->header_ = h;
    if (!shm_detail::publishFile(seg->path_, why)) return nullptr;   // the destructor unmaps; nothing to unlink
    return seg;
}

Segment::~Segment() {
    if (!base_) return;
    header_->state.store(0, std::memory_order_release);
    munmap(base_, size_t(size_));
    struct stat st{};
    if (stat(path_.c_str(), &st) == 0 && uint64_t(st.st_dev) == dev_ && uint64_t(st.st_ino) == ino_)
        unlink(path_.c_str());
}

RingView Segment::ring(int r) {
    char* base = static_cast<char*>(base_);
    return RingView(reinterpret_cast<RingHeader*>(base + ringHeaderOffset(r)),
                    reinterpret_cast<float*>(base + sampleOffset_[r]));
}

RingView Segment::source(int i) {
    assert(i >= 0 && i < header_->source_count);
    return ring(i);
}

RingView Segment::destination(int i) {
    assert(i >= 0 && i < header_->destination_count);
    return ring(header_->source_count + i);
}

} // namespace bridge
