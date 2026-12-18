#include "core/Layout.h"
#include "core/Ring.h"
#include "tests/Check.h"

#include <atomic>
#include <thread>
#include <vector>

using namespace bridge;

// A ring of `capacity` frames and `channels` channels with its own memory.
struct TestRing {
    RingHeader header;
    std::vector<float> samples;
    RingView view;
    TestRing(uint32_t capacity, uint32_t channels)
        : header{0, capacity, channels}, samples(size_t(capacity) * channels), view(&header, samples.data()) {}
};

// Frame f of the ramp: channel 0 is f + 1, channel 1 its negative (so f = 0 differs from silence).
static float ramp(FrameIndex f, int c) { return c == 0 ? float(f + 1) : -float(f + 1); }

static void writeRamp(TestRing& r, FrameIndex at, int count) {
    std::vector<float> in(size_t(count) * 2);
    for (int i = 0; i < count; ++i) for (int c = 0; c < 2; ++c) in[size_t(i) * 2 + c] = ramp(at + i, c);
    r.view.write(at, in.data(), count);
}

static bool isRamp(const std::vector<float>& out, FrameIndex at, int count) {
    for (int i = 0; i < count; ++i) for (int c = 0; c < 2; ++c) if (out[size_t(i) * 2 + c] != ramp(at + i, c)) return false;
    return true;
}

static bool isSilent(const std::vector<float>& out, int from, int to) {
    for (int i = from * 2; i < to * 2; ++i) if (out[size_t(i)] != 0.0f) return false;
    return true;
}

static void writeThenRead() {
    TestRing r(1000, 2);
    writeRamp(r, 0, 100);
    std::vector<float> out(200);
    bool complete = false;
    r.view.read(0, out.data(), 100, &complete);
    CHECK(complete);
    CHECK(isRamp(out, 0, 100));
    r.view.read(37, out.data(), 20, &complete);
    CHECK(complete);
    CHECK(isRamp(out, 37, 20));
    CHECK(r.header.written_to.load() == 100);
}

static void readAheadIsSilentAndIncomplete() {
    TestRing r(1000, 2);
    writeRamp(r, 0, 100);
    std::vector<float> out(200, 9.0f);
    bool complete = true;
    r.view.read(90, out.data(), 20, &complete);  // 10 written, 10 not yet
    CHECK(!complete);
    CHECK(isRamp(std::vector<float>(out.begin(), out.begin() + 20), 90, 10));
    CHECK(isSilent(out, 10, 20));
    complete = true;
    r.view.read(100, out.data(), 10, &complete);
    CHECK(!complete);
    CHECK(isSilent(out, 0, 10));
    complete = true;
    r.view.read(-5, out.data(), 10, &complete);  // before the epoch
    CHECK(!complete);
    CHECK(isSilent(out, 0, 5));
    CHECK(isRamp(std::vector<float>(out.begin() + 10, out.begin() + 20), 0, 5));
    complete = false;
    r.view.read(0, out.data(), 0, &complete);  // nothing asked for, nothing missing
    CHECK(complete);
}

static void overwrittenIsSilentAndIncomplete() {
    TestRing r(1000, 2);
    for (FrameIndex at = 0; at < 3000; at += 100) writeRamp(r, at, 100);
    std::vector<float> out(200, 9.0f);
    bool complete = true;
    r.view.read(0, out.data(), 100, &complete);
    CHECK(!complete);
    CHECK(isSilent(out, 0, 100));
    complete = true;
    r.view.read(2000 - 1, out.data(), 100, &complete);  // 1000 behind written_to: over the usable history
    CHECK(!complete);
    // The newest frames are fine, and so is everything within capacity minus the guard.
    const int usable = 1000 - int(RingView::guardFrames(1000));
    complete = false;
    r.view.read(3000 - usable, out.data(), 100, &complete);
    CHECK(complete);
    CHECK(isRamp(out, 3000 - usable, 100));
}

static void wrapAround() {
    TestRing r(64, 2);
    FrameIndex at = 0;
    for (int block = 0; block < 50; ++block) {
        writeRamp(r, at, 13);  // 13 does not divide 64: the write straddles the end of the memory
        at += 13;
        std::vector<float> out(2 * 13);
        bool complete = false;
        r.view.read(at - 13, out.data(), 13, &complete);
        CHECK(complete);
        CHECK(isRamp(out, at - 13, 13));
    }
}

static void gapIsSilent() {
    TestRing r(64, 2);
    writeRamp(r, 0, 10);
    writeRamp(r, 30, 10);  // frames 10..29 skipped
    std::vector<float> out(2 * 40);
    bool complete = false;
    r.view.read(0, out.data(), 40, &complete);
    CHECK(complete);
    CHECK(isRamp(out, 0, 10));
    CHECK(isSilent(out, 10, 30));
}

static void hugeGapIsFastAndSilent() {
    TestRing r(1000, 2);
    writeRamp(r, 0, 100);
    const FrameIndex at = FrameIndex(1) << 40;  // about 6 hours of frames at 48 kHz, times 23
    writeRamp(r, at, 50);                       // would take minutes if the gap were filled frame by frame
    const int guard = int(RingView::guardFrames(1000));
    std::vector<float> out(2 * 1000);
    bool complete = false;
    r.view.read(at + 50 - 1000 + guard, out.data(), 1000 - guard - 50, &complete);  // the window below the new data
    CHECK(complete);
    CHECK(isSilent(out, 0, 1000 - guard - 50));
    r.view.read(at, out.data(), 50, &complete);
    CHECK(complete);
    CHECK(isRamp(out, at, 50));
    complete = true;
    r.view.read(0, out.data(), 100, &complete);  // the old frames are gone
    CHECK(!complete);
    CHECK(isSilent(out, 0, 100));
}

// After a write with a gap, every frame of the gap reads as zero with complete set, and nothing older than the
// window is reported complete: no stale samples, for a gap inside one ring and for one that needs the jump.
static void gapFramesNeverReadStale() {
    const int cap = 1000, guard = int(RingView::guardFrames(cap));
    for (FrameIndex at : {FrameIndex(100 + 400), FrameIndex(100 + cap), FrameIndex(100 + cap + 1), FrameIndex(100 + 3 * cap + 7)}) {
        TestRing r(cap, 2);
        writeRamp(r, 0, 100);
        for (float& s : r.samples) if (s == 0.0f) s = 7.0f;  // slots the writer never touched hold garbage
        writeRamp(r, at, 10);
        std::vector<float> out(2 * cap);
        for (FrameIndex from = std::max<FrameIndex>(0, at + 10 - cap - 50); from < at; from += 13) {
            bool complete = false;
            const int n = int(std::min<FrameIndex>(37, at - from));
            r.view.read(from, out.data(), n, &complete);
            bool bad = false;
            for (int i = 0; i < n; ++i) {
                const FrameIndex f = from + i;
                const bool zero = out[size_t(i) * 2] == 0.0f && out[size_t(i) * 2 + 1] == 0.0f;
                const bool old = f < 100 && out[size_t(i) * 2] == ramp(f, 0);
                if (complete && !zero && !old) bad = true;                    // complete implies a true value
                if (complete && f >= 100 && !zero) bad = true;                // gap frames are zero
                if (!complete && !zero) bad = true;                           // incomplete frames read as zero
            }
            if (complete && from < at + 10 - cap + guard) bad = true;         // below the window: not complete
            CHECK(!bad);
        }
    }
}

static void negativeStartIsSafe() {
    TestRing r(64, 2);
    std::vector<float> in(2 * 20);
    for (int i = 0; i < 20; ++i) for (int c = 0; c < 2; ++c) in[size_t(i) * 2 + c] = ramp(-5 + i, c);
    r.view.write(-5, in.data(), 20);  // frames -5..-1 do not exist and are dropped
    CHECK(r.header.written_to.load() == 15);
    std::vector<float> out(2 * 20, 9.0f);
    bool complete = true;
    r.view.read(-5, out.data(), 20, &complete);
    CHECK(!complete);
    CHECK(isSilent(out, 0, 5));
    CHECK(isRamp(std::vector<float>(out.begin() + 10, out.begin() + 30), 0, 10));
    complete = true;
    r.view.read(-100, out.data(), 10, &complete);
    CHECK(!complete);
    CHECK(isSilent(out, 0, 10));
    r.view.write(-30, in.data(), 10);  // entirely below 0: nothing happens
    CHECK(r.header.written_to.load() == 15);
}

// The writer writes ramps as fast as it can; readers look at positions around the edge of the history. A frame is
// either exactly the ramp for its index, or silence with complete == false.
static void concurrentReaderNeverSeesTornFrame() {
#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
    const int blocks = 50000;   // the sanitizers are 5-20 times slower; the normal build runs the full count
#else
    const int blocks = 1000000;
#endif
    const int blockFrames = 8, capacity = 256;
    TestRing r(capacity, 2);
    std::atomic<bool> done{false};
    std::atomic<int> torn{0}, completeReads{0}, incompleteReads{0};
    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t) {
        readers.emplace_back([&, t] {
            uint32_t rnd = 12345u + uint32_t(t);
            std::vector<float> out(2 * 40);
            while (!done.load(std::memory_order_acquire)) {
                const FrameIndex w = r.header.written_to.load(std::memory_order_acquire);
                rnd = rnd * 1664525u + 1013904223u;
                const int count = 1 + int((rnd >> 8) % 40);
                const FrameIndex at = w - FrameIndex((rnd >> 16) % (capacity + 20)) + 10;  // some even ahead of w
                bool complete = false;
                r.view.read(at, out.data(), count, &complete);
                bool bad = false;
                for (int i = 0; i < count; ++i) {
                    const bool isR = out[size_t(i) * 2] == ramp(at + i, 0) && out[size_t(i) * 2 + 1] == ramp(at + i, 1);
                    const bool isZ = out[size_t(i) * 2] == 0.0f && out[size_t(i) * 2 + 1] == 0.0f;
                    if (!isR && !isZ) bad = true;
                    if (complete && !isR) bad = true;
                }
                if (bad) ++torn;
                ++(complete ? completeReads : incompleteReads);
            }
        });
    }
    std::vector<float> in(size_t(blockFrames) * 2);
    for (int b = 0; b < blocks; ++b) {
        const FrameIndex at = FrameIndex(b) * blockFrames;
        for (int i = 0; i < blockFrames; ++i) for (int c = 0; c < 2; ++c) in[size_t(i) * 2 + c] = ramp(at + i, c);
        r.view.write(at, in.data(), blockFrames);
    }
    done.store(true, std::memory_order_release);
    for (auto& th : readers) th.join();
    CHECK(torn.load() == 0);
    CHECK(completeReads.load() > 0);
    CHECK(incompleteReads.load() > 0);
    printf("ring_test: %d complete reads, %d incomplete reads\n", completeReads.load(), incompleteReads.load());
}

static void layout() {
    CHECK(kMagic == 0x42524447);
    CHECK(kLayoutVersion == 1);
    CHECK(sizeof(SourceInfo) == 52);
    CHECK(sizeof(RingHeader) == 16);
}

int main() {
    writeThenRead();
    readAheadIsSilentAndIncomplete();
    overwrittenIsSilentAndIncomplete();
    wrapAround();
    gapIsSilent();
    hugeGapIsFastAndSilent();
    gapFramesNeverReadStale();
    negativeStartIsSafe();
    concurrentReaderNeverSeesTornFrame();
    layout();
    printf("ring_test: %d failed\n", checkFailures);
    return checkExit();
}
