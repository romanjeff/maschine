// BridgeClient, the plug-in side of a device segment: validation, status, fades and concurrent use.
#include "shm/BridgeClient.h"
#include "shm/ClockShare.h"
#include "shm/Segment.h"
#include "tests/Check.h"
#include "tests/ShmTest.h"

#include <cmath>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <thread>
#include <vector>

using namespace bridge;
using Status = BridgeClient::Status;

constexpr uint64_t kMs = 1000000;

// Frame f of source s, channel c: never 0, so silence is always distinguishable.
static float value(int s, FrameIndex f, int c) { return float(s * 1000 + c * 100) + float(f % 50) * 0.5f + 0.25f; }

static void writeSource(Segment& seg, int s, int channels, FrameIndex at, int count) {
    std::vector<float> in(size_t(count) * size_t(channels));
    for (int i = 0; i < count; ++i)
        for (int c = 0; c < channels; ++c) in[size_t(i) * size_t(channels) + size_t(c)] = value(s, at + i, c);
    seg.source(s).write(at, in.data(), count);
}

// Planar output of up to 2 channels.
struct Out {
    std::vector<float> ch[2];
    float* ptr[2];
    explicit Out(int frames, float fill = 99.0f) {
        for (int c = 0; c < 2; ++c) { ch[c].assign(size_t(frames), fill); ptr[c] = ch[c].data(); }
    }
    bool silent(int c, int from, int to) const {
        for (int i = from; i < to; ++i) if (ch[c][size_t(i)] != 0.0f) return false;
        return true;
    }
    bool equals(int s, int c, FrameIndex at, int from, int to) const {
        for (int i = from; i < to; ++i) if (ch[c][size_t(i)] != value(s, at + i, c)) return false;
        return true;
    }
};

static std::unique_ptr<Segment> running(const TempDir& dir, const std::string& serial, uint32_t ring_frames = 4800) {
    std::string why;
    auto seg = Segment::create(testLayout(serial, ring_frames), why, dir.path);
    if (!seg) { printf("  create failed: %s\n", why.c_str()); return nullptr; }
    seg->header().state.store(2);
    seg->beat(nowNs());
    return seg;
}

// Review Focus 2: a writer process killed mid-stream; within 200 ms + one block the reader is silent, after a fade.
static void killedWriterGoesSilentWithinOneBlock() {
    TempDir dir;
    auto seg = running(dir, "KILL", 48000);
    CHECK(seg != nullptr);
    if (!seg) return;
    fflush(stdout);
    const pid_t child = fork();
    if (child == 0) {   // the writer: 48 frames and a heartbeat every millisecond, until killed
        prctl(PR_SET_PDEATHSIG, SIGKILL);   // never outlives a test that crashed
        for (FrameIndex at = 0;; at += 48) {
            writeSource(*seg, 0, 2, at, 48);
            seg->beat(nowNs());
            usleep(1000);
        }
    }
    CHECK(child > 0);
    if (child <= 0) return;

    BridgeClient client(dir.path, dir.path);
    client.attach("KILL");
    auto* rh = reinterpret_cast<RingHeader*>(reinterpret_cast<char*>(&seg->header()) + ringHeaderOffset(0));
    const uint64_t deadline = nowNs() + 2000 * kMs;
    while (rh->written_to.load() < 4096 && nowNs() < deadline) usleep(1000);
    CHECK(rh->written_to.load() >= 4096);
    CHECK(client.status(nowNs()) == Status::Ok);

    Out out(128);
    CHECK(client.read(0, 2048, 0, out.ptr, 2, 128, nowNs()) == 128);   // fades in over 64 frames
    CHECK(out.ch[0][0] == 0.0f && out.ch[0][100] == value(0, 2048 + 100, 0));
    CHECK(client.read(0, 2176, 0, out.ptr, 2, 128, nowNs()) == 128);
    CHECK(out.equals(0, 0, 2176, 0, 128) && out.equals(0, 1, 2176, 0, 128));

    kill(child, SIGKILL);
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child && WIFSIGNALED(status));
    usleep(250000);
    const uint64_t now = nowNs();
    CHECK(client.status(now) == Status::NotRunning);
    // The ring still holds these frames, but the status is no longer Ok: a fade out, then silence.
    CHECK(client.read(0, 2304, 0, out.ptr, 2, 128, now) == 0);
    CHECK(out.ch[0][0] != 0.0f && std::fabs(out.ch[0][32]) < std::fabs(value(0, 2304 + 32, 0)));
    CHECK(out.silent(0, 64, 128) && out.silent(1, 64, 128));
    CHECK(client.read(0, 2432, 0, out.ptr, 2, 128, now) == 0);
    CHECK(out.silent(0, 0, 128) && out.silent(1, 0, 128));
}

static void attachRejectsWrongMagicVersionOrSize() {
    TempDir dir;
    auto seg = running(dir, "SN");
    CHECK(seg != nullptr);
    if (!seg) return;
    writeSource(*seg, 0, 2, 0, 1024);
    BridgeClient client(dir.path, dir.path);
    Out out(64);
    const auto rejected = [&] {
        client.attach("SN");
        Out o(64);
        const bool r = client.status(nowNs()) == Status::BadSegment && client.sources().empty() &&
                       client.read(0, 256, 0, o.ptr, 2, 64, nowNs()) == 0 && o.silent(0, 0, 64) && o.silent(1, 0, 64);
        return r;
    };
    client.attach("SN");
    CHECK(client.status(nowNs()) == Status::Ok && client.sources().size() == 3);

    SegmentHeader& h = seg->header();
    h.magic ^= 1;
    CHECK(rejected());
    h.magic ^= 1;
    h.version = 2;
    CHECK(rejected());
    h.version = kLayoutVersion;
    h.size += 64;
    CHECK(rejected());
    h.size -= 64;
    client.attach("SN");
    CHECK(client.status(nowNs()) == Status::Ok);

    // The file grown behind the header's back: size no longer matches.
    {
        const int fd = open(seg->path().c_str(), O_RDWR);
        CHECK(fd >= 0 && ftruncate(fd, off_t(h.size) + 4096) == 0);
        CHECK(rejected());
        CHECK(ftruncate(fd, off_t(h.size)) == 0);
        close(fd);
    }
    // A file shorter than a header, and an empty one.
    {
        const int fd = open(dir.file("bridge-TINY").c_str(), O_CREAT | O_RDWR, 0600);
        CHECK(fd >= 0 && write(fd, "BRDG", 4) == 4);
        close(fd);
        client.attach("TINY");
        CHECK(client.status(nowNs()) == Status::BadSegment);
        const int fd2 = open(dir.file("bridge-EMPTY").c_str(), O_CREAT | O_RDWR, 0600);
        close(fd2);
        client.attach("EMPTY");
        CHECK(client.status(nowNs()) == Status::BadSegment);
    }
    client.attach("SN");
    CHECK(client.status(nowNs()) == Status::Ok);
}

static void statusFollowsInstallDirHeartbeatAndState() {
    TempDir dir;
    BridgeClient none(dir.path, dir.file("not-installed"));
    CHECK(none.status(nowNs()) == Status::NotInstalled);   // before any attach
    none.attach("SN");
    CHECK(none.status(nowNs()) == Status::NotInstalled);
    BridgeClient client(dir.path, dir.path);
    client.attach("SN");
    CHECK(client.status(nowNs()) == Status::NotRunning);
    CHECK(!client.mapped());
    client.attach("../SN");   // not a serial: treated as no segment
    CHECK(client.status(nowNs()) == Status::NotRunning);

    auto seg = running(dir, "SN");
    CHECK(seg != nullptr);
    if (!seg) return;
    client.attach("SN");
    const uint64_t t = nowNs();
    seg->beat(t);
    CHECK(client.mapped());
    CHECK(client.status(t + 200 * kMs) == Status::Ok);
    CHECK(client.status(t + 201 * kMs) == Status::NotRunning);
    CHECK(client.status(t - 5 * kMs) == Status::Ok);   // a beat a little newer than the reader's clock
    const struct { uint32_t state; Status expected; } states[] = {
        {0, Status::NotRunning}, {1, Status::NotRunning}, {2, Status::Ok}, {3, Status::NotConnected},
        {4, Status::RateNotSupported}, {5, Status::BadSegment}};
    for (auto s : states) {
        seg->header().state.store(s.state);
        CHECK(client.status(t) == s.expected);
    }
    CHECK(!strcmp(BridgeClient::statusText(Status::NotRunning), "bridge not running"));
    CHECK(!strcmp(BridgeClient::statusText(Status::NotInstalled), "not installed"));

    // Another device's segment beats but OTHER has none: not running without bridged's clock segment, not
    // connected with it; not running again once the beat is old.
    seg->header().state.store(2);
    seg->beat(nowNs());
    BridgeClient other(dir.path, dir.path);
    other.attach("OTHER");
    CHECK(other.status(nowNs()) == Status::NotRunning);
    std::string why;
    CHECK(ClockShare::createSegment(dir.path, why));
    other.attach("OTHER");
    CHECK(other.status(nowNs()) == Status::NotConnected);
    seg->beat(nowNs() - 300 * kMs);
    other.attach("OTHER");
    CHECK(other.status(nowNs()) == Status::NotRunning);
}

// Any index or size in the segment that would send a read outside the mapping makes it BadSegment.
static void outOfRangeIndicesInSegmentAreRejected() {
    TempDir dir;
    auto seg = running(dir, "SN", 256);
    CHECK(seg != nullptr);
    if (!seg) return;
    SegmentHeader& h = seg->header();
    auto ringHeader = [&](int r) {
        return reinterpret_cast<RingHeader*>(reinterpret_cast<char*>(&h) + ringHeaderOffset(r));
    };
    BridgeClient client(dir.path, dir.path);
    const auto rejectedAfter = [&](auto corrupt, auto repair) {
        corrupt();
        client.attach("SN");
        Out o(64);
        const bool r = client.status(nowNs()) == Status::BadSegment &&
                       client.read(0, 0, 0, o.ptr, 2, 64, nowNs()) == 0 && o.silent(0, 0, 64);
        repair();
        client.attach("SN");
        return r && client.status(nowNs()) == Status::Ok;
    };
    CHECK(rejectedAfter([&] { h.sources[0].ring = 999; }, [&] { h.sources[0].ring = 0; }));
    CHECK(rejectedAfter([&] { h.sources[2].ring = 4; }, [&] { h.sources[2].ring = 2; }));    // = ring count
    CHECK(rejectedAfter([&] { h.sources[2].ring = 0; }, [&] { h.sources[2].ring = 2; }));    // ring 0 twice
    CHECK(rejectedAfter([&] { h.destinations[0].ring = 1; }, [&] { h.destinations[0].ring = 3; }));
    CHECK(rejectedAfter([&] { h.sources[1].channels = 2; }, [&] { h.sources[1].channels = 1; }));
    CHECK(rejectedAfter([&] { h.sources[1].channels = 0; }, [&] { h.sources[1].channels = 1; }));
    CHECK(rejectedAfter([&] { h.sources[0].channels = 3; }, [&] { h.sources[0].channels = 2; }));
    CHECK(rejectedAfter([&] { h.source_count = 65; }, [&] { h.source_count = 3; }));
    CHECK(rejectedAfter([&] { h.source_count = 2; }, [&] { h.source_count = 3; }));        // ring 2 orphaned
    CHECK(rejectedAfter([&] { h.destination_count = 17; }, [&] { h.destination_count = 1; }));
    CHECK(rejectedAfter([&] { h.ring_frames = 0; }, [&] { h.ring_frames = 256; }));
    CHECK(rejectedAfter([&] { h.ring_frames = 0x40000000; }, [&] { h.ring_frames = 256; }));
    CHECK(rejectedAfter([&] { ringHeader(2)->capacity = 1 << 20; }, [&] { ringHeader(2)->capacity = 256; }));
    CHECK(rejectedAfter([&] { ringHeader(1)->channels = 2; }, [&] { ringHeader(1)->channels = 1; }));
    CHECK(rejectedAfter([&] { ringHeader(3)->capacity = 0; }, [&] { ringHeader(3)->capacity = 256; }));
    CHECK(rejectedAfter([&] { memset(h.sources[1].name, 'x', sizeof h.sources[1].name); },
                        [&] { snprintf(h.sources[1].name, sizeof h.sources[1].name, "Track 1"); }));
    CHECK(rejectedAfter([&] { memset(h.device_name, 'x', sizeof h.device_name); },
                        [&] { snprintf(h.device_name, sizeof h.device_name, "Test Box"); }));
}

static void readsSourcesWithOffsetAndFades() {
    TempDir dir;
    auto seg = running(dir, "SN");
    CHECK(seg != nullptr);
    if (!seg) return;
    writeSource(*seg, 0, 2, 0, 2000);
    writeSource(*seg, 1, 1, 0, 2000);
    BridgeClient client(dir.path, dir.path);
    CHECK(client.delayFrames() == 0);   // nothing attached
    seg->header().delay_frames.store(280);
    client.attach("SN");
    CHECK(client.delayFrames() == 280);   // the fixed delay of the stream, for the Receiver's latency
    const auto src = client.sources();
    CHECK(src.size() == 3 && !strcmp(src[1].name, "Track 1") && src[1].channels == 1 && src[2].channels == 2);
    const uint64_t now = nowNs();

    Out out(128);
    CHECK(client.read(0, 600, 100, out.ptr, 2, 128, now) == 128);   // frames [500, 628), fading in
    CHECK(out.ch[0][0] == 0.0f);
    for (int i = 1; i < 64; ++i) CHECK(std::fabs(out.ch[0][size_t(i)]) < std::fabs(value(0, 500 + i, 0)));
    CHECK(out.equals(0, 0, 500, 64, 128) && out.equals(0, 1, 500, 64, 128));
    CHECK(client.read(0, 728, 100, out.ptr, 2, 128, now) == 128);
    CHECK(out.equals(0, 0, 628, 0, 128) && out.equals(0, 1, 628, 0, 128));

    // Another source starts from silence again; a mono source leaves the second output channel silent.
    CHECK(client.read(1, 756, 0, out.ptr, 2, 128, now) == 128);
    CHECK(out.ch[0][0] == 0.0f && out.equals(1, 0, 756, 64, 128) && out.silent(1, 0, 128));
    // A stereo source into one output channel: only that channel is written.
    Out one(128, 7.0f);
    CHECK(client.read(1, 884, 0, one.ptr, 1, 128, now) == 128);
    CHECK(client.read(0, 1012, 0, one.ptr, 1, 128, now) == 128);
    CHECK(one.ch[0][0] == 0.0f && one.equals(0, 0, 1012, 64, 128) && one.ch[1][0] == 7.0f);
    CHECK(client.read(0, 1140, 0, one.ptr, 1, 128, now) == 128 && one.equals(0, 0, 1140, 0, 128));

    // Not written yet (Task 11 bug 2): the frames that are there play in full; from the first missing one the
    // output fades out over 64 frames on a mirror of what it just played (x[g + k] = x[g - 1 - k]), never a jump to
    // zero (a click); then silence; then back in when it is there.
    CHECK(client.read(0, 1862, 0, out.ptr, 2, 128, now) == 128 && out.equals(0, 0, 1862, 0, 128));
    CHECK(client.read(0, 1990, 0, out.ptr, 2, 128, now) == 0);
    CHECK(out.equals(0, 0, 1990, 0, 10) && out.equals(0, 1, 1990, 0, 10));   // [1990, 2000) are written
    bool mirrored = true;
    for (int k = 0; k < kFadeFrames; ++k)
        for (int c = 0; c < 2; ++c)
            mirrored = mirrored && out.ch[c][size_t(10 + k)] ==
                                       value(0, 1999 - k, c) * (float(kFadeFrames - k) * (1.0f / kFadeFrames));
    CHECK(mirrored);
    CHECK(out.silent(0, 10 + kFadeFrames, 128) && out.silent(1, 10 + kFadeFrames, 128));
    CHECK(client.read(0, 1500, 0, out.ptr, 2, 128, now) == 128);
    CHECK(out.ch[0][0] == 0.0f && out.equals(0, 0, 1500, 64, 128));

    // Bad arguments: silence, never a crash.
    CHECK(client.read(3, 0, 0, out.ptr, 2, 128, now) == 0 && out.silent(0, 0, 128) && out.silent(1, 0, 128));
    CHECK(client.read(-1, 0, 0, out.ptr, 2, 128, now) == 0 && out.silent(0, 0, 128));
    CHECK(client.read(0, 0, 0, out.ptr, 2, 0, now) == 0);
    // A block longer than kMaxBlock is read in pieces (a ring of 1 s holds all of it).
    auto large = running(dir, "LARGE", 48000);
    CHECK(large != nullptr);
    if (!large) return;
    writeSource(*large, 2, 2, 0, 8000);
    client.attach("LARGE");
    Out big(kMaxBlock + 500);
    CHECK(client.read(2, 0, 0, big.ptr, 2, kMaxBlock + 500, nowNs()) == kMaxBlock + 500);
    CHECK(big.equals(2, 1, 0, 64, kMaxBlock + 500));
}

// Review Focus 4: two Receivers on the same source, on two threads, give identical, sample-aligned output.
static void twoReadersOnTwoThreadsAreIdentical() {
    TempDir dir;
    auto seg = running(dir, "SN", 48000);
    CHECK(seg != nullptr);
    if (!seg) return;
    auto* rh = reinterpret_cast<RingHeader*>(reinterpret_cast<char*>(&seg->header()) + ringHeaderOffset(0));
    constexpr int kBlocks = 3000, kBlock = 128;
    std::atomic<int> progress[2] = {0, 0};   // blocks each reader has finished
    std::atomic<bool> stop{false};
    std::thread writer([&] {   // stays at most 8 blocks ahead of the slower reader
        for (FrameIndex at = 0; !stop.load();) {
            const FrameIndex slowest = FrameIndex(std::min(progress[0].load(), progress[1].load())) * kBlock;
            if (at - slowest > 8 * kBlock) { std::this_thread::yield(); continue; }
            writeSource(*seg, 0, 2, at, 37);   // a transfer size unrelated to the block size
            seg->beat(nowNs());
            at += 37;
        }
    });
    std::vector<float> result[2];
    std::thread readers[2];
    for (int t = 0; t < 2; ++t) {
        readers[t] = std::thread([&, t] {
            BridgeClient client(dir.path, dir.path);
            client.attach("SN");
            Out out(kBlock);
            result[t].reserve(size_t(kBlocks) * kBlock * 2);
            for (int b = 0; b < kBlocks; ++b) {
                const FrameIndex start = FrameIndex(b) * kBlock;
                while (rh->written_to.load() < start + kBlock) std::this_thread::yield();
                client.read(0, start, 0, out.ptr, 2, kBlock, nowNs());
                for (int c = 0; c < 2; ++c) result[t].insert(result[t].end(), out.ch[c].begin(), out.ch[c].end());
                progress[t].store(b + 1);
            }
        });
    }
    for (auto& r : readers) r.join();
    stop.store(true);
    writer.join();
    CHECK(result[0].size() == size_t(kBlocks) * kBlock * 2);
    CHECK(result[0] == result[1]);
    // And it is the source itself after the first fade.
    bool exact = true;
    for (int b = 1; b < kBlocks; ++b)
        for (int i = 0; i < kBlock; ++i)
            exact = exact && result[0][size_t(b) * kBlock * 2 + size_t(i)] == value(0, FrameIndex(b) * kBlock + i, 0);
    CHECK(exact);
}

// attach() on one thread while read() and status() run on others: never a crash, never a torn view.
static void reattachWhileReadingIsSafe() {
    TempDir dir;
    auto a = running(dir, "A");
    auto b = running(dir, "B", 1024);
    CHECK(a && b);
    if (!a || !b) return;
    writeSource(*a, 0, 2, 0, 4000);
    writeSource(*b, 0, 2, 0, 1000);
    BridgeClient client(dir.path, dir.path);
    client.attach("A");
    std::atomic<bool> stop{false};
    std::atomic<int> reads{0}, wrong{0};
    std::thread audio([&] {
        Out out(64);
        while (!stop.load()) {
            const uint64_t now = nowNs();
            a->beat(now);   // the test's stand-in for both bridged heartbeats
            b->beat(now);
            client.read(0, 512, 0, out.ptr, 2, 64, now);
            // Either segment holds the same values at these frames, or silence/fade: nothing else.
            for (int i = 0; i < 64; ++i) {
                const float v = out.ch[0][size_t(i)], full = value(0, 512 + i, 0);
                if (!(v == 0.0f || v == full || (std::fabs(v) < std::fabs(full)))) wrong.fetch_add(1);
            }
            reads.fetch_add(1);
        }
    });
    std::thread ui([&] {
        while (!stop.load()) (void)client.status(nowNs());
    });
    for (int i = 0; i < 2000; ++i) {
        client.attach(i % 3 == 0 ? "A" : i % 3 == 1 ? "B" : "missing");
        if (i % 50 == 0) (void)client.sources();
    }
    client.attach("A");
    const int before = reads.load();
    while (reads.load() < before + 200) std::this_thread::yield();   // reads go on fine afterwards
    stop.store(true);
    audio.join();
    ui.join();
    CHECK(wrong.load() == 0);
    CHECK(client.status(nowNs()) == Status::Ok);
}

int main() {
    killedWriterGoesSilentWithinOneBlock();   // first: it forks, so no other thread may exist yet
    attachRejectsWrongMagicVersionOrSize();
    statusFollowsInstallDirHeartbeatAndState();
    outOfRangeIndicesInSegmentAreRejected();
    readsSourcesWithOffsetAndFades();
    twoReadersOnTwoThreadsAreIdentical();
    reattachWhileReadingIsSafe();
    printf("client_test: %d failed\n", checkFailures);
    return checkExit();
}
