// The device segment as bridged creates it, and the clock share between the plug-ins and bridged.
#include "shm/ClockShare.h"
#include "shm/Segment.h"
#include "tests/Check.h"
#include "tests/ShmTest.h"

#include <barrier>
#include <cstring>
#include <fcntl.h>
#include <grp.h>
#include <random>
#include <sys/mman.h>
#include <thread>
#include <vector>

using namespace bridge;

static gid_t audioGid() {
    const group* g = getgrnam("audio");
    return g ? g->gr_gid : gid_t(-1);
}

static bool onlyFile(const TempDir& dir, const std::string& name) {
    int n = 0;
    bool found = false;
    if (DIR* d = opendir(dir.path.c_str())) {
        while (dirent* e = readdir(d)) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            ++n;
            found = found || name == e->d_name;
        }
        closedir(d);
    }
    return n == 1 && found;
}

static void createIsFixedSizeGroupAudio0660() {
    TempDir dir;
    CHECK(audioGid() != gid_t(-1));   // the test host has the group (WSL: audio:x:29)
    const mode_t old = umask(0077);   // create() must not depend on the umask
    std::string why;
    auto seg = Segment::create(testLayout("SN1"), why, dir.path);
    umask(old);
    CHECK(seg != nullptr);
    if (!seg) { printf("  why: %s\n", why.c_str()); return; }
    CHECK(seg->path() == dir.file("bridge-SN1"));
    CHECK(onlyFile(dir, "bridge-SN1"));   // no temporary left behind

    struct stat st{};
    CHECK(stat(seg->path().c_str(), &st) == 0);
    CHECK((st.st_mode & 07777) == 0660);
    CHECK(st.st_gid == audioGid());
    const SegmentHeader& h = seg->header();
    CHECK(uint64_t(st.st_size) == h.size);
    // Rings: sources 2+1+2 channels, destination 2: 7 channels of 4800 frames, each array aligned up to 64.
    const uint8_t ch[] = {2, 1, 2, 2};
    uint64_t off[4];
    CHECK(h.size == segmentOffsets(4, 4800, ch, off));
    CHECK(h.size == alignUp(sizeof(SegmentHeader)) + 4 * 64 + 4800 * 7 * 4);
    CHECK(h.magic == kMagic && h.version == kLayoutVersion && h.rate == 48000 && h.ring_frames == 4800);
    CHECK(h.source_count == 3 && h.destination_count == 1);
    CHECK(!strcmp(h.device_name, "Test Box") && !strcmp(h.sources[1].name, "Track 1"));
    CHECK(h.sources[0].ring == 0 && h.sources[1].ring == 1 && h.sources[2].ring == 2 && h.destinations[0].ring == 3);
    CHECK(h.state.load() == 0 && h.heartbeat_ns.load() == 0);
    for (int r = 0; r < 4; ++r) {
        auto* rh = reinterpret_cast<const RingHeader*>(reinterpret_cast<const char*>(&h) + ringHeaderOffset(r));
        CHECK(rh->capacity == 4800 && rh->channels == ch[r] && rh->written_to.load() == 0);
        CHECK(off[r] % 64 == 0);
    }
    seg->beat(12345);
    CHECK(h.heartbeat_ns.load() == 12345);

    // A second create for the same serial replaces the file (a new inode); the size is the layout's, never a resize.
    auto again = Segment::create(testLayout("SN1"), why, dir.path);
    CHECK(again != nullptr);
    struct stat st2{};
    CHECK(stat(dir.file("bridge-SN1").c_str(), &st2) == 0);
    CHECK(st2.st_ino != st.st_ino && st2.st_size == st.st_size);
    seg.reset();   // the old one's destructor must not remove its successor
    CHECK(stat(dir.file("bridge-SN1").c_str(), &st2) == 0);
    again.reset();
    CHECK(stat(dir.file("bridge-SN1").c_str(), &st2) != 0);
}

static void createRejectsBadLayouts() {
    TempDir dir;
    std::string why;
    auto bad = [&](SegmentLayout l) {
        why.clear();
        const bool rejected = Segment::create(l, why, dir.path) == nullptr && !why.empty();
        return rejected;
    };
    SegmentLayout l = testLayout("a/b");
    CHECK(bad(l));
    l = testLayout("..");
    CHECK(bad(l));
    l = testLayout("");
    CHECK(bad(l));
    l = testLayout("SN");
    l.sources[0].channels = 3;
    CHECK(bad(l));
    l = testLayout("SN");
    l.sources[1].channels = 0;
    CHECK(bad(l));
    l = testLayout("SN");
    l.sources.assign(65, sourceInfo("x", 1));
    CHECK(bad(l));
    l = testLayout("SN");
    l.destinations.assign(17, sourceInfo("x", 1));
    CHECK(bad(l));
    l = testLayout("SN", 3);   // a ring needs at least 4 frames
    CHECK(bad(l));
    l = testLayout("SN");
    l.device_name = std::string(48, 'x');   // no room for the terminator
    CHECK(bad(l));
    l = testLayout("SN");
    memset(l.sources[0].name, 'x', sizeof l.sources[0].name);
    CHECK(bad(l));
    l = testLayout("SN", 0x7fffffff);   // over 4 GiB
    CHECK(bad(l));
    CHECK(Segment::create(testLayout("SN"), why, dir.path + "/missing") == nullptr && !why.empty());
}

// Each ring filled to capacity leaves every other ring untouched: the arrays do not overlap.
static void ringsAreDisjoint() {
    TempDir dir;
    std::string why;
    auto seg = Segment::create(testLayout("SN2", 64), why, dir.path);
    CHECK(seg != nullptr);
    if (!seg) return;
    std::vector<float> in(64 * 2);
    const int channels[] = {2, 1, 2, 2};
    for (int r = 0; r < 4; ++r) {
        for (size_t i = 0; i < in.size(); ++i) in[i] = float(r + 1);
        RingView v = r < 3 ? seg->source(r) : seg->destination(0);
        v.write(0, in.data(), 64);
    }
    for (int r = 0; r < 4; ++r) {
        RingView v = r < 3 ? seg->source(r) : seg->destination(0);
        std::vector<float> out(64 * 2, -1.0f);
        bool complete = false;
        v.read(16, out.data(), 16, &complete);   // inside the guard-safe part of a 64-frame ring
        CHECK(complete);
        bool same = true;
        for (int i = 0; i < 16 * channels[r]; ++i) same = same && out[size_t(i)] == float(r + 1);
        CHECK(same);
    }
}

static ClockSegment* mapClock(const TempDir& dir) {
    const int fd = open(dir.file("bridge-clock").c_str(), O_RDWR);
    if (fd < 0) return nullptr;
    void* p = mmap(nullptr, sizeof(ClockSegment), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    return p == MAP_FAILED ? nullptr : static_cast<ClockSegment*>(p);
}

static void clockSegmentIsFixedSizeGroupAudio0660() {
    TempDir dir;
    std::string why;
    const mode_t old = umask(0077);
    CHECK(ClockShare::createSegment(dir.path, why));
    umask(old);
    struct stat st{};
    CHECK(stat(dir.file("bridge-clock").c_str(), &st) == 0);
    CHECK(st.st_size == sizeof(ClockSegment) && (st.st_mode & 07777) == 0660 && st.st_gid == audioGid());
    CHECK(onlyFile(dir, "bridge-clock"));

    // A valid one is kept (plug-ins keep their mapping across bridged restarts) ...
    CHECK(ClockShare::createSegment(dir.path, why));
    struct stat st2{};
    CHECK(stat(dir.file("bridge-clock").c_str(), &st2) == 0 && st2.st_ino == st.st_ino);
    // ... an invalid one is replaced.
    ClockSegment* c = mapClock(dir);
    CHECK(c != nullptr);
    if (c) { c->magic = 0; munmap(c, sizeof(ClockSegment)); }
    CHECK(ClockShare::createSegment(dir.path, why));
    CHECK(stat(dir.file("bridge-clock").c_str(), &st2) == 0 && st2.st_ino != st.st_ino);
    CHECK(st2.st_size == sizeof(ClockSegment));

    ClockReader reader;
    CHECK(reader.open(dir.path, why));
    ClockReading r{};
    CHECK(!reader.read(r));   // nothing published yet
    ClockReader none;
    CHECK(!none.open(dir.path + "/missing", why) && !why.empty());
}

// 3 threads (the plug-in instances of one Maschine block) call blockStart in random order for `blocks` blocks.
// starts[t][b] is what thread t got in block b. cts: continuousTimeSamples given, else synthetic times.
static std::vector<std::vector<FrameIndex>> runBlocks(ClockShare& clock, int blocks, bool cts, int (*frames)(int)) {
    constexpr int kThreads = 3;
    std::vector<std::vector<FrameIndex>> starts(kThreads, std::vector<FrameIndex>(size_t(blocks)));
    std::barrier sync(kThreads);
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            std::mt19937 rng(uint32_t(t + 1));
            int64_t time = 0;   // continuousTimeSamples
            for (int b = 0; b < blocks; ++b) {
                sync.arrive_and_wait();   // block b starts after every thread finished block b - 1
                const int n = frames(b);
                for (int spin = int(rng() % 200); spin > 0; --spin) std::atomic_signal_fence(std::memory_order_seq_cst);
                if (cts) {
                    starts[size_t(t)][size_t(b)] = clock.blockStartAt(n, 48000, time, 0);
                } else {
                    // Blocks 2.9 ms apart; the callers of one block within 0.3 ms of each other.
                    const uint64_t now = 1000000000ull + uint64_t(b) * 2900000ull + rng() % 300000;
                    starts[size_t(t)][size_t(b)] = clock.blockStartAt(n, 48000, -1, now);
                }
                time += n;
                if (b == blocks / 2) time += 1 << 20;   // a jump of continuousTimeSamples is just a new block
            }
        });
    }
    for (auto& th : threads) th.join();
    return starts;
}

static int fixed128(int) { return 128; }
static int varying(int b) { return b < 1000 ? 128 : b < 2000 ? 256 : 64 + b % 3; }

static void clockShareGivesSameIndexWithinBlock() {
    for (bool cts : {true, false}) {
        ClockShare clock;
        const int blocks = 100000;
        auto s = runBlocks(clock, blocks, cts, fixed128);
        int mismatches = 0;
        for (int b = 0; b < blocks; ++b)
            if (s[0][size_t(b)] != s[1][size_t(b)] || s[0][size_t(b)] != s[2][size_t(b)]) ++mismatches;
        CHECK(mismatches == 0);
        if (mismatches) printf("  cts=%d: %d blocks with differing indices\n", int(cts), mismatches);
    }
}

static void clockShareAdvancesPerBlock() {
    for (bool cts : {true, false}) {
        for (auto frames : {fixed128, varying}) {
            ClockShare clock;
            const int blocks = cts && frames == fixed128 ? 100000 : 5000;
            auto s = runBlocks(clock, blocks, cts, frames);
            int bad = 0;
            if (s[0][0] != 0) ++bad;
            for (int b = 1; b < blocks; ++b)
                for (int t = 0; t < 3; ++t)
                    if (s[size_t(t)][size_t(b)] != s[size_t(t)][size_t(b - 1)] + frames(b - 1)) ++bad;
            CHECK(bad == 0);
            if (bad) printf("  cts=%d: %d bad steps\n", int(cts), bad);
        }
    }
    // Rate changes do not reset the counter; with block_frames clamped to [0, kMaxBlock].
    ClockShare clock;
    CHECK(clock.blockStartAt(128, 44100, 0, 0) == 0);
    CHECK(clock.blockStartAt(128, 48000, 128, 0) == 128);
    CHECK(clock.blockStartAt(99999, 48000, 256, 0) == 256);
    CHECK(clock.blockStartAt(-5, 48000, 99999, 0) == 256 + kMaxBlock);
    CHECK(clock.blockStartAt(-5, 48000, 99999, 0) == 256 + kMaxBlock);   // same block, length 0
    // Unattached, blockStart() still counts with the real clock.
    ClockShare live;
    const FrameIndex a = live.blockStart(64, 48000, 0);
    CHECK(live.blockStart(64, 48000, 0) == a);
    CHECK(live.blockStart(64, 48000, 64) == a + 64);
}

// A writer thread publishes blocks whose rate alternates with the block number; a reader thread on the bridged side
// checks that every sample it sees pairs a frame with that block's rate and length.
static void clockSharePublishesRateAndFrameTogether() {
    TempDir dir;
    std::string why;
    CHECK(ClockShare::createSegment(dir.path, why));
    ClockShare clock;
    CHECK(clock.attach(dir.path, why));
    CHECK(clock.attached());
    ClockReader reader;
    CHECK(reader.open(dir.path, why));

    std::atomic<bool> done{false};
    std::atomic<int> seen{0}, wrong{0};
    std::thread r([&] {
        uint64_t last = 0;
        FrameIndex lastFrame = -1;
        while (!done.load()) {
            ClockReading s{};
            if (!reader.read(s) || s.seq == last) continue;
            last = s.seq;
            const int64_t block = s.frame / 100;   // every block is 100 frames
            const double rate = block % 2 ? 44100.0 : 48000.0;
            if (s.frame % 100 || s.rate != rate || s.block_frames != 100 || s.frame <= lastFrame ||
                s.now_ns != uint64_t(block) * 1000 + 7 || s.pid != uint32_t(getpid()))
                wrong.fetch_add(1);
            lastFrame = s.frame;
            seen.fetch_add(1);
        }
    });
    for (int b = 0; b < 200000; ++b) clock.blockStartAt(100, b % 2 ? 44100.0 : 48000.0, int64_t(b) * 100, uint64_t(b) * 1000 + 7);
    done.store(true);
    r.join();
    CHECK(wrong.load() == 0);
    CHECK(seen.load() > 0);
    ClockReading s{};
    CHECK(reader.read(s) && s.frame == 199999 * 100 && s.rate == 44100.0);
}

// Maschine restarted: the new process continues the counter where the old one would be now, never below it.
// A sample left half-written (seq odd) by the killed process is repaired on attach.
static void clockShareContinuesAfterMaschineRestart() {
    TempDir dir;
    std::string why;
    CHECK(ClockShare::createSegment(dir.path, why));
    {
        ClockShare old;
        CHECK(old.attach(dir.path, why));
        const uint64_t t = nowNs();
        for (int b = 0; b < 1000; ++b) old.blockStartAt(128, 48000, int64_t(b) * 128, t);
    }
    ClockSegment* c = mapClock(dir);
    CHECK(c != nullptr);
    if (!c) return;
    CHECK(c->frame.load() == 999 * 128);
    c->pid.store(c->pid.load() + 1);   // as if published by another process
    c->seq.fetch_add(1);               // and killed mid-sample
    usleep(50000);

    ClockShare fresh;
    CHECK(fresh.attach(dir.path, why));
    CHECK(c->seq.load() % 2 == 0);
    const FrameIndex f = fresh.blockStartAt(128, 48000, 0, nowNs());
    const FrameIndex expected = 1000 * 128 + 48000 / 20;   // the old next block, then 50 ms
    CHECK(f >= expected && f < expected + 48000 / 2);
    CHECK(fresh.blockStartAt(128, 48000, 128, nowNs()) == f + 128);
    ClockReader reader;
    CHECK(reader.open(dir.path, why));
    ClockReading s{};
    CHECK(reader.read(s) && s.frame == f + 128 && s.pid == uint32_t(getpid()));

    // The same process attaching again changes nothing.
    CHECK(fresh.attach(dir.path, why));
    CHECK(fresh.blockStartAt(128, 48000, 256, nowNs()) == f + 256);
    munmap(c, sizeof(ClockSegment));
}

// Ruling 32: one instance per process publishes. Never counts without publishing; Always publishes its block's
// sample even when another caller started the block; the default keeps "first caller of a block publishes".
static void clockSharePublisherModes() {
    using P = ClockShare::Publish;
    TempDir dir;
    std::string why;
    CHECK(ClockShare::createSegment(dir.path, why));
    ClockShare clock;
    CHECK(clock.attach(dir.path, why));
    ClockReader reader;
    CHECK(reader.open(dir.path, why));
    ClockReading s{};
    CHECK(clock.blockStartAt(128, 48000, 0, 5, P::Never) == 0);
    CHECK(!reader.read(s));
    CHECK(clock.blockStartAt(128, 48000, 128, 6, P::Never) == 128);   // starts the block, publishes nothing
    CHECK(clock.blockStartAt(128, 48000, 128, 9, P::Always) == 128);  // the publisher, second in its block
    CHECK(reader.read(s) && s.frame == 128 && s.now_ns == 9 && s.block_frames == 128 && s.rate == 48000);
    const uint64_t seq = s.seq;
    CHECK(clock.blockStartAt(128, 48000, 128, 10, P::Never) == 128);
    CHECK(reader.read(s) && s.seq == seq);
    CHECK(clock.blockStartAt(64, 44100, 256, 11, P::Always) == 256);  // first in its block
    CHECK(reader.read(s) && s.frame == 256 && s.rate == 44100 && s.block_frames == 64 && s.now_ns == 11);
    CHECK(clock.blockStartAt(0, 44100, 999, 12, P::Always) == 320);   // length 0: nothing to publish
    CHECK(reader.read(s) && s.frame == 256);
    CHECK(clock.blockStartAt(128, 48000, 320, 13) == 320);            // default: the first caller publishes
    CHECK(reader.read(s) && s.frame == 320 && s.now_ns == 13);
}

int main() {
    createIsFixedSizeGroupAudio0660();
    createRejectsBadLayouts();
    ringsAreDisjoint();
    clockSegmentIsFixedSizeGroupAudio0660();
    clockShareGivesSameIndexWithinBlock();
    clockShareAdvancesPerBlock();
    clockSharePublishesRateAndFrameTogether();
    clockShareContinuesAfterMaschineRestart();
    clockSharePublisherModes();
    printf("segment_test: %d failed\n", checkFailures);
    return checkExit();
}
