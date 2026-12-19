// DeviceEngine against SimBackend and a simulated Maschine clock, in simulated time (SimBackend's advanceTo), except
// realTimeThreads, which runs SimBackend's own thread and a clock thread for the thread sanitizer.
//
// The simulated Maschine runs 128-frame blocks on its own clock (ppm off nominal) and publishes {now + 0.5 ms
// Gaussian jitter, frame} for each block, as ClockShare does. Before each block the device catches up to the block's
// time, then the block's clock sample goes to the engine, then the block is read as a plug-in would.
//
// What is measured is the output itself, not the engine's own estimate: the device sends a sine of known frequency
// and phase, so the delay of each block read can be fitted from its phase (phaseError(): the delay error in Maschine
// frames against the engine's fixed delay, unambiguous within +-50 frames at 440 Hz and 44.1 kHz).
#include "daemon/DeviceEngine.h"
#include "daemon/SimBackend.h"
#include "shm/BridgeClient.h"
#include "tests/Check.h"
#include "tests/ShmTest.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <random>
#include <thread>
#include <vector>

using namespace bridge;

#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
constexpr double kHour = 600.0;     // under the sanitizers only: 10 simulated minutes (an hour takes too long there)
#else
constexpr double kHour = 3600.0;
#endif

constexpr double kDevRate = 48000.0;
constexpr int kBlock = 128;            // Maschine block
constexpr int kTransfer = 48;          // device frames per transfer (1 ms)
constexpr int kTargetLow = 128 + 45;   // the caller's headroom: one Maschine block + one transfer (48 * 44.1/48)
constexpr double kJitter = 0.5e-3;

static uint64_t ns(double t) { return t > 0.0 ? uint64_t(t * 1e9) : 0; }

// A frame counter running at `rate` (true frames per true second), piecewise (copied from driftloop_test).
struct SimClock {
    double rate;
    double baseTime;
    double baseFrame = 0.0;
    double frameAt(double t) const { return baseFrame + (t - baseTime) * rate; }
    double timeOf(double f) const { return baseTime + (f - baseFrame) / rate; }
    void changeRate(double t, double newRate) { baseFrame = frameAt(t); baseTime = t; rate = newRate; }
    void freeze(double t, double seconds) { baseFrame = frameAt(t); baseTime = t + seconds; }
    void jump(double t, double frames) { baseFrame = frameAt(t) + frames; baseTime = t; }
};

static SourceInfo source(const char* name, int channels) {
    SourceInfo s{};
    snprintf(s.name, sizeof s.name, "%s", name);
    s.channels = uint8_t(channels);
    return s;
}

static DeviceDescription device(std::vector<SourceInfo> sources, const char* serial = "SIM0001") {
    DeviceDescription d;
    d.name = "Sim Box";
    d.serial = serial;
    d.rate = kDevRate;
    d.sources = std::move(sources);
    return d;
}

// Passes a mono SimBackend's transfers on with its one channel copied into every channel of `desc`.
class CopyChannelBackend : public Backend {
public:
    CopyChannelBackend(DeviceDescription desc, SimBackend& inner) : desc_(std::move(desc)), inner_(inner) {
        for (const SourceInfo& s : desc_.sources) channels_ += s.channels;
        buf_.resize(size_t(kMaxBlock) * size_t(channels_));
    }
    DeviceDescription describe() const override { return desc_; }
    bool start(Callbacks cb, std::string& why) override {
        Callbacks mine = cb;
        mine.captured = [this, cb](const float* frames, int count, double now) {
            for (int i = 0; i < count; ++i)
                for (int c = 0; c < channels_; ++c) buf_[size_t(i) * size_t(channels_) + size_t(c)] = frames[i];
            cb.captured(buf_.data(), count, now);
        };
        return inner_.start(mine, why);
    }
    void stop() override { inner_.stop(); }

private:
    DeviceDescription desc_;
    SimBackend& inner_;
    int channels_ = 0;
    std::vector<float> buf_;
};

// Passes another back end's callbacks on and calls `after` right after every captured() returns: a test sees the
// engine's state after each transfer, not only after a whole block's worth (advanceTo() delivers several at once).
class ProbeBackend : public Backend {
public:
    ProbeBackend(Backend& inner, std::function<void()> after) : inner_(inner), after_(std::move(after)) {}
    DeviceDescription describe() const override { return inner_.describe(); }
    bool start(Callbacks cb, std::string& why) override {
        Callbacks mine = cb;
        mine.captured = [this, cb](const float* frames, int count, double now) {
            cb.captured(frames, count, now);
            after_();
        };
        return inner_.start(mine, why);
    }
    void stop() override { inner_.stop(); }

private:
    Backend& inner_;
    std::function<void()> after_;
};

struct Rig {
    TempDir dir;
    DeviceDescription desc;
    double devPpm;
    std::unique_ptr<SimBackend> sim;
    std::unique_ptr<Backend> wrapper;   // CopyChannelBackend, if any
    std::unique_ptr<Backend> probe;     // ProbeBackend around the one above
    // The header state after every transfer: once it has been running (2), how many transfers left it at 1.
    bool wasRunning = false;
    long startingAfterRunning = 0, transfersSeen = 0;
    std::unique_ptr<Segment> seg;
    std::unique_ptr<DeviceEngine> engine;
    SimClock mas;
    double published;
    uint32_t pid = 4242;
    FrameIndex masNext = 0;
    std::mt19937_64 rng{20261217};
    std::normal_distribution<double> jitter{0.0, kJitter};
    double now = 0.0;
    int delay = 0;
    bool publishing = true;
    std::string why;

    // copyChannel: the device is a mono sine copied into every channel of `d`.
    Rig(DeviceDescription d, std::vector<int> inUse, double devPpm_, double masRate, double masPpm,
        bool copyChannel = false, int target = kTargetLow, int transfer = kTransfer)
        // Maschine has been running for a while: its counter is well above 0 (frames below 0 do not exist in a ring).
        : desc(std::move(d)), devPpm(devPpm_), mas{masRate * (1.0 + masPpm * 1e-6), 0.0123, 1.0e6}, published(masRate) {
        Backend* backend;
        if (copyChannel) {
            sim = std::make_unique<SimBackend>(device({source("Mono", 1)}, desc.serial.c_str()), devPpm, 0.5,
                                               transfer, 1, true);
            wrapper = std::make_unique<CopyChannelBackend>(desc, *sim);
            backend = wrapper.get();
        } else {
            sim = std::make_unique<SimBackend>(desc, devPpm, 0.5, transfer, 1, true);
            backend = sim.get();
        }
        probe = std::make_unique<ProbeBackend>(*backend, [this] {
            const uint32_t st = seg->header().state.load();
            ++transfersSeen;
            if (st == 2) wasRunning = true;
            if (wasRunning && st == 1) ++startingAfterRunning;
        });
        backend = probe.get();
        SegmentLayout l;
        l.rate = masRate;
        l.device_name = desc.name;
        l.serial = desc.serial;
        l.sources = desc.sources;
        l.ring_frames = 48000;
        seg = Segment::create(l, why, dir.path);
        CHECK(seg != nullptr);
        if (!seg) { printf("segment: %s\n", why.c_str()); std::abort(); }
        engine = std::make_unique<DeviceEngine>(*backend, *seg, target, inUse);
        const bool started = engine->start(why);
        CHECK(started);
        if (!started) { printf("start: %s\n", why.c_str()); std::abort(); }
        delay = seg->header().delay_frames.load();
        masNext = FrameIndex(std::ceil(mas.frameAt(0.0) / kBlock)) * kBlock;
    }
    ~Rig() { engine->stop(); }

    double devClockRate() const { return kDevRate * (1.0 + devPpm * 1e-6); }
    uint32_t state() const { return seg->header().state.load(); }

    // Runs Maschine blocks until true time `end`; f(block_start, t) after each block's clock sample.
    template <class F> void runUntil(double end, F&& f) {
        for (;;) {
            const double t = mas.timeOf(double(masNext));
            if (t > end) break;
            now = t;
            sim->advanceTo(t);
            if (publishing) engine->onMaschineClock({t + jitter(rng), masNext}, published, pid);
            f(masNext, t);
            masNext += kBlock;
        }
        sim->advanceTo(end);
        now = end;
    }
    void runUntil(double end) { runUntil(end, [](FrameIndex, double) {}); }
    bool runUntilRunning(double deadline) {
        while (state() != 2 && now < deadline) runUntil(now + 0.1);
        return state() == 2;
    }
    // After an event that moves the Maschine counter (rate change, jump): the next block on the new counter.
    void realignBlocks() { masNext = FrameIndex(std::ceil(mas.frameAt(now) / kBlock)) * kBlock; }

    // The device frame (real-valued) that belongs at Maschine frame m: captured when Maschine's counter stood at
    // m - delay. Valid while m - delay lies on the clock's current piece.
    double devFrameFor(double m) const { return mas.timeOf(m - delay) * devClockRate(); }

    // The delay error in Maschine frames of n frames x[0], x[stride], ... read at Maschine frames [m0, m0 + n),
    // carrying the device's sine of `freq` Hz (SimBackend: 0.5 sin(2 pi freq d / 48000) at device frame d).
    // Least squares on x = a sin(theta) + b cos(theta): the phase offset is atan2(b, a).
    double phaseError(const float* x, int stride, int n, FrameIndex m0, double freq) const {
        double ss = 0, sc = 0, cc = 0, xs = 0, xc = 0;
        for (int i = 0; i < n; ++i) {
            const double cycles = freq * devFrameFor(double(m0 + i)) / kDevRate;
            const double th = 2.0 * M_PI * (cycles - std::floor(cycles));
            const double s = std::sin(th), c = std::cos(th), v = x[size_t(i) * size_t(stride)];
            ss += s * s; sc += s * c; cc += c * c; xs += v * s; xc += v * c;
        }
        const double det = ss * cc - sc * sc;
        const double a = (xs * cc - xc * sc) / det, b = (xc * ss - xs * sc) / det;
        const double slope = 2.0 * M_PI * freq / kDevRate * (devFrameFor(double(m0) + 1.0) - devFrameFor(double(m0)));
        return -std::atan2(b, a) / slope;
    }

    // Reads one block of source `src` (RingView, as a plug-in reads it); returns whether it was complete.
    bool readBlock(int src, FrameIndex at, std::vector<float>& out) {
        const int ch = seg->header().sources[src].channels;
        out.resize(size_t(kBlock) * size_t(ch));
        bool complete = false;
        seg->source(src).read(at, out.data(), kBlock, &complete);
        return complete;
    }
};

static double freqOf(int deviceChannel) { return 440.0 * (1.0 + 0.25 * deviceChannel); }

// max(worst, |e|), with a NaN as infinitely wrong (fmax would ignore it).
static double worse(double worst, double e) { return std::isnan(e) ? INFINITY : std::fmax(worst, std::fabs(e)); }

// The worst delay error over the blocks fitted, with the blocks fitted and those that were not complete counted,
// so that a check on `worst` can never pass on no data. A NaN fit counts as infinitely wrong.
struct DelayFit {
    long fits = 0, incomplete = 0;
    double worst = 0.0, sum = 0.0;
    void add(Rig& r, FrameIndex b) {
        std::vector<float> blk;
        if (!r.readBlock(0, b, blk)) { ++incomplete; return; }
        const double e = r.phaseError(blk.data(), 1, kBlock, b, freqOf(0));
        worst = worse(worst, e);
        sum += e;
        ++fits;
    }
    double mean() const { return fits ? sum / double(fits) : NAN; }
    bool ok(long minFits) const { return fits >= minFits && incomplete == 0 && worst <= 8.0; }
};

// After locking, every block of every source in use arrives complete and continuous: for a sine, x[i+1] + x[i-1]
// - 2 cos(w) x[i] = 0, and a discontinuity (a lost, doubled or shifted frame) makes that residual jump (one frame's
// slip gives about 0.03 at 440 Hz). Checked across block boundaries too. Two sources, three channels.
static void sineArrivesContinuous() {
    Rig r(device({source("Main", 2), source("Track", 1)}), {0, 1}, 80.0, 44100.0, -40.0);
    CHECK(r.runUntilRunning(15.0));
    const double lockedAt = r.now;
    std::vector<float> blk;
    double prev[3][2] = {};
    bool havePrev = false, stayed = true;
    long incomplete = 0, blocks = 0;
    double worst = 0.0;
    r.runUntil(lockedAt + 30.0, [&](FrameIndex b, double) {
        stayed = stayed && r.state() == 2;
        ++blocks;
        float x[3][kBlock];
        bool complete = r.readBlock(0, b, blk);
        for (int i = 0; i < kBlock; ++i) { x[0][i] = blk[size_t(i) * 2]; x[1][i] = blk[size_t(i) * 2 + 1]; }
        complete = r.readBlock(1, b, blk) && complete;
        for (int i = 0; i < kBlock; ++i) x[2][i] = blk[size_t(i)];
        if (!complete) { ++incomplete; havePrev = false; return; }
        for (int c = 0; c < 3; ++c) {
            const double w = 2.0 * M_PI * freqOf(c) / kDevRate * (r.devFrameFor(double(b) + 1.0) - r.devFrameFor(double(b)));
            const double k = 2.0 * std::cos(w);
            double xm1 = prev[c][0], x0 = prev[c][1];
            for (int i = 0; i < kBlock; ++i) {
                if (havePrev || i >= 2) worst = std::fmax(worst, std::fabs(double(x[c][i]) + xm1 - k * x0));
                xm1 = x0;
                x0 = x[c][i];
            }
            prev[c][0] = xm1;
            prev[c][1] = x0;
        }
        havePrev = true;
    });
    const DeviceEngine::Stats st = r.engine->stats();
    printf("sineArrivesContinuous: running after %.1f s; %ld blocks in 30 s, %ld incomplete, worst residual %.2e; "
           "resyncs %llu, skips %llu, restarts %llu\n", lockedAt, blocks, incomplete, worst,
           (unsigned long long)st.resyncs, (unsigned long long)st.skips, (unsigned long long)st.restarts);
    CHECK(stayed);
    CHECK(incomplete == 0);
    CHECK(worst < 1e-3);
    CHECK(st.resyncs == 0 && st.skips == 0 && st.restarts == 0 && st.overlapFrames == 0);
}

// One simulated hour after locking (10 minutes under the sanitizers): every block complete, the delay read from the
// output's phase within 8 frames of the fixed delay every 0.25 s, the fixed delay in the header unchanged.
static void delayIsConstantAcrossOneHour() {
    const auto t0 = std::chrono::steady_clock::now();
    Rig r(device({source("Main", 1)}), {0}, 200.0, 44100.0, 30.0);
    CHECK(r.runUntilRunning(15.0));
    const double lockedAt = r.now;
    std::vector<float> blk;
    long incomplete = 0, fits = 0, n = 0;
    double worst = 0.0, worstAt = 0.0, sum = 0.0;
    const int delay0 = r.seg->header().delay_frames.load();
    r.runUntil(lockedAt + kHour, [&](FrameIndex b, double t) {
        if (!r.readBlock(0, b, blk)) { ++incomplete; return; }
        if (++n % 86 != 0) return;   // every 0.25 s
        const double e = r.phaseError(blk.data(), 1, kBlock, b, freqOf(0));
        sum += e;
        ++fits;
        if (std::isnan(e) || std::fabs(e) > worst) { worst = std::isnan(e) ? INFINITY : std::fabs(e); worstAt = t - lockedAt; }
    });
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const DeviceEngine::Stats st = r.engine->stats();
    printf("delayIsConstantAcrossOneHour: fixed delay %d frames (%.2f ms); %.0f s after locking at %.1f s: %ld fits, "
           "worst delay error %.2f frames (%.0f s after locking), mean %+.2f; %ld incomplete blocks; resyncs %llu, "
           "skips %llu; %.1f s wall\n", r.delay, r.delay / 44.1, kHour, lockedAt, fits, worst, worstAt,
           sum / double(fits), incomplete, (unsigned long long)st.resyncs, (unsigned long long)st.skips, wall);
    CHECK(fits > long(kHour * 3.9));
    CHECK(worst <= 8.0);
    CHECK(incomplete == 0);
    CHECK(r.seg->header().delay_frames.load() == delay0);
    CHECK(r.state() == 2);
    CHECK(st.resyncs == 0 && st.skips == 0 && st.restarts == 0 && st.overlapFrames == 0);
}

// Every channel of the device carries the same sine (a mono SimBackend copied into all channels). Sources 0 (stereo)
// and 2 (mono) are in use: their rings advance together and hold the same samples frame for frame, bit for bit;
// source 1, not in use, is never written.
static void allSourcesSampleAligned() {
    Rig r(device({source("Main", 2), source("Track 1", 1), source("Track 2", 1)}), {0, 2}, -150.0, 44100.0, 0.0,
          true);
    CHECK(r.runUntilRunning(15.0));
    std::vector<float> a, c;
    long blocks = 0, different = 0, incomplete = 0, unusedWritten = 0;
    r.runUntil(r.now + 5.0, [&](FrameIndex b, double) {
        ++blocks;
        const bool ca = r.readBlock(0, b, a), cc = r.readBlock(2, b, c);
        if (!ca || !cc) ++incomplete;
        for (int i = 0; i < kBlock; ++i)
            if (a[size_t(i) * 2] != c[size_t(i)] || a[size_t(i) * 2 + 1] != c[size_t(i)]) ++different;
        std::vector<float> u;
        bool complete = true;
        u.resize(kBlock);
        r.seg->source(1).read(b, u.data(), kBlock, &complete);
        if (complete) ++unusedWritten;
        for (float v : u) if (v != 0.0f) ++unusedWritten;
    });
    // A long stretch at once, from the ring's history: identical there too.
    const FrameIndex end = r.masNext, start = end - 20000;
    std::vector<float> la(size_t(20000) * 2), lc(20000);
    bool ca = false, cc = false;
    r.seg->source(0).read(start, la.data(), 20000, &ca);
    r.seg->source(2).read(start, lc.data(), 20000, &cc);
    long differentLong = 0, nonzero = 0;
    for (int i = 0; i < 20000; ++i) {
        if (la[size_t(i) * 2] != lc[size_t(i)] || la[size_t(i) * 2 + 1] != lc[size_t(i)]) ++differentLong;
        if (lc[size_t(i)] != 0.0f) ++nonzero;
    }
    printf("allSourcesSampleAligned: %ld blocks, %ld frames differ, %ld incomplete; 20000 frames of history: %ld "
           "differ, %ld non-zero; unused source written %ld times\n", blocks, different, incomplete, differentLong,
           nonzero, unusedWritten);
    CHECK(blocks > 1000);
    CHECK(different == 0 && incomplete == 0);
    CHECK(ca && cc && differentLong == 0 && nonzero > 19000);
    CHECK(unusedWritten == 0);
}

// Review Focus 1, simulated: the box is unplugged for 3 s while Maschine plays. A Receiver (BridgeClient) shows
// "not connected" from the next block on (the heartbeat stays fresh: the clock thread beats while the device is
// gone) and its output is silent after the 64-frame fade. Plugged in again: Ok again, the same fixed delay in the
// header, the delay read from the output within the 2 ms margin from the first block and within 8 frames of
// what it was before the unplug after 5 s; the write position only went forward.
static void unplugFadesAndReplugResumesSameDelay() {
    Rig r(device({source("Main", 1)}), {0}, 120.0, 44100.0, -60.0);
    BridgeClient client(r.dir.path, r.dir.path);
    client.attach(r.desc.serial);
    float buf[kBlock];
    float* out[1] = {buf};
    CHECK(r.runUntilRunning(15.0));
    double before = 0.0;
    int nBefore = 0;
    r.runUntil(15.0, [&](FrameIndex b, double t) {
        client.read(0, b, 0, out, 1, kBlock, ns(t));
        if (t > 10.0) { before += r.phaseError(buf, 1, kBlock, b, freqOf(0)); ++nBefore; }
    });
    before /= nBefore;
    const int delay0 = r.seg->header().delay_frames.load();

    r.sim->unplug();   // takes effect at the next advanceTo
    const double unplugAt = r.now;
    int blocksToNotConnected = -1, block = 0, notSilent = 0, notConnected = 0, blocks = 0;
    bool firstChecked = false, fadeOk = true;
    r.runUntil(unplugAt + 3.0, [&](FrameIndex b, double t) {
        const BridgeClient::Status s = client.status(ns(t));
        client.read(0, b, 0, out, 1, kBlock, ns(t));
        ++blocks;
        if (s == BridgeClient::Status::NotConnected) {
            ++notConnected;
            if (blocksToNotConnected < 0) blocksToNotConnected = block;
            if (!firstChecked) {   // this block fades: zero from frame 64 on
                for (int i = kFadeFrames; i < kBlock; ++i) fadeOk = fadeOk && buf[i] == 0.0f;
                firstChecked = true;
            } else {
                for (int i = 0; i < kBlock; ++i) notSilent += buf[i] != 0.0f;
            }
        }
        ++block;
    });
    printf("unplugFadesAndReplugResumesSameDelay: not connected from block %d after the unplug, %d of %d blocks "
           "not connected, %d non-zero samples after the fade\n", blocksToNotConnected, notConnected, blocks, notSilent);
    CHECK(blocksToNotConnected == 0);
    CHECK(notConnected == blocks);
    CHECK(fadeOk && notSilent == 0);

    r.sim->replug();
    const double replugAt = r.now;
    // In the first 5 s the output's phase cannot be trusted (the first frames after the jump are muted, and the
    // error may exceed the +-50 frames the phase can tell apart): there the reads being complete is the check that
    // the delay stayed within the margin, and the engine's estimate is printed.
    double okAt = -1.0, lowestEstimate = 0.0, worstLate = 0.0, after = 0.0;
    int nAfter = 0;
    long incompleteAfterOk = 0;
    r.runUntil(replugAt + 12.0, [&](FrameIndex b, double t) {
        const BridgeClient::Status s = client.status(ns(t));
        const int got = client.read(0, b, 0, out, 1, kBlock, ns(t));
        if (s != BridgeClient::Status::Ok) return;
        if (okAt < 0.0) okAt = t;
        if (got != kBlock) ++incompleteAfterOk;
        if (t < replugAt + 5.0) { lowestEstimate = std::fmin(lowestEstimate, r.engine->stats().delayError); return; }
        std::vector<float> raw;
        r.readBlock(0, b, raw);
        const double e = r.phaseError(raw.data(), 1, kBlock, b, freqOf(0));
        worstLate = worse(worstLate, e - before);
        after += e;
        ++nAfter;
    });
    after /= nAfter;
    const DeviceEngine::Stats st = r.engine->stats();
    printf("unplugFadesAndReplugResumesSameDelay: Ok again %.1f ms after the replug; delay error before %+.2f, "
           "after %+.2f frames; engine's estimate down to %+.1f frames in the first 5 s, %.2f frames off the old "
           "delay from 5 s to 12 s; %ld incomplete reads after Ok; resyncs %llu, overlap %llu\n",
           (okAt - replugAt) * 1e3, before, after, lowestEstimate, worstLate, incompleteAfterOk,
           (unsigned long long)st.resyncs, (unsigned long long)st.overlapFrames);
    CHECK(okAt > 0.0 && okAt - replugAt < 0.05);
    CHECK(r.seg->header().delay_frames.load() == delay0);
    CHECK(incompleteAfterOk == 0);       // never past the margin: no underrun
    CHECK(worstLate <= 8.0);
    CHECK(st.resyncs >= 1);
    CHECK(st.overlapFrames == 0);
}

// Review Focus 3: Maschine goes from 44.1 to 48 kHz and publishes it (counter going on), with 48- and 256-frame
// transfers. The loop restarts, but the header stays running (ruling 20) and the output resumes within 1 s: from then
// on every block is complete, carries the sine and reads Ok through BridgeClient. The loop locks again and holds the
// same fixed delay, now in 48 kHz frames: the delay measured from the output's phase 10-30 s after the change is
// compared with the one before it. That offset is what a change leaves behind for good (the loop cannot see it):
// with libsamplerate ramping the ratio across the output room it was -0.7 frames at 48 and -9.5 at 256; with no ramp
// but the input inside the resampler converted at the new ratio, +2.0 and +2.3 (review round 1).
static void maschineRateChangeRelocks() {
    struct Case { double from, to; int transfer; };
    for (const Case& c : {Case{44100.0, 48000.0, 48}, Case{44100.0, 48000.0, 256}, Case{48000.0, 44100.0, 48}}) {
        const int transfer = c.transfer;
        const int target = kBlock + int(std::ceil(transfer * c.from / kDevRate));   // block + transfer
        Rig r(device({source("Main", 1)}), {0}, -100.0, c.from, 20.0, false, target, transfer);
        BridgeClient client(r.dir.path, r.dir.path);
        client.attach(r.desc.serial);
        float buf[kBlock];
        float* out[1] = {buf};
        CHECK(r.runUntilRunning(15.0));
        DelayFit before;
        r.runUntil(15.0, [&](FrameIndex b, double t) {
            client.read(0, b, 0, out, 1, kBlock, ns(t));
            if (t > 10.0) before.add(r, b);
        });
        const double changeAt = r.now;
        r.mas.changeRate(changeAt, c.to * (1.0 + 20e-6));
        r.realignBlocks();
        r.published = c.to;
        double lastBad = changeAt, relockedAt = -1.0;
        bool stayedRunning = true, unlocked = false;
        DelayFit late;
        std::vector<float> blk;
        r.runUntil(changeAt + 30.0, [&](FrameIndex b, double t) {
            stayedRunning = stayedRunning && r.state() == 2;
            const DeviceEngine::Stats st = r.engine->stats();
            unlocked = unlocked || !st.locked;
            if (unlocked && relockedAt < 0.0 && st.locked) relockedAt = t;
            const int got = client.read(0, b, 0, out, 1, kBlock, ns(t));
            double energy = 0.0;
            for (float v : buf) energy += double(v) * v;
            const bool complete = r.readBlock(0, b, blk);
            if (got != kBlock || !complete || std::sqrt(energy / kBlock) < 0.3) lastBad = t;   // the sine: rms 0.35
            if (t > changeAt + 10.0) late.add(r, b);
        });
        const DeviceEngine::Stats st = r.engine->stats();
        const double offset = late.mean() - before.mean();
        printf("maschineRateChangeRelocks: %.1f -> %.1f kHz, %3d-frame transfers, fixed delay %d frames: header "
               "running throughout %s (after every one of %ld transfers: %ld at starting); output back %.1f ms after the "
               "change; loop locked again after %.1f s; delay error before %+.2f, 10-30 s after %+.2f frames: offset "
               "left by the change %+.2f frames; worst %.2f, %ld fits, %ld incomplete; header rate %u; overlap %llu, "
               "resyncs %llu\n", c.from / 1e3, c.to / 1e3, transfer, r.delay, stayedRunning ? "yes" : "no",
               r.transfersSeen, r.startingAfterRunning,
               (lastBad - changeAt) * 1e3, relockedAt - changeAt, before.mean(), late.mean(), offset, late.worst,
               late.fits, late.incomplete, r.seg->header().rate, (unsigned long long)st.overlapFrames,
               (unsigned long long)st.resyncs);
        CHECK(stayedRunning);
        CHECK(r.startingAfterRunning == 0);
        CHECK(lastBad - changeAt < 1.0);
        CHECK(unlocked && relockedAt > 0.0 && relockedAt - changeAt < 15.0);
        CHECK(before.ok(1000) && late.ok(1000));
        CHECK(std::fabs(offset) <= 2.0);
        // At the step the engine moves its output back by lookahead * step (about 2 frames, see place()) so the
        // input still in the resampler lands right; what that puts below the written frames (muted anyway) is
        // dropped, never rewritten.
        CHECK(st.overlapFrames <= 3 && st.resyncs == 0);
        CHECK(r.seg->header().rate == uint32_t(c.to));
    }
}

// Review Focus 3: a published rate other than 44100 or 48000 Hz: state 4 (rate not supported) and the rings stop
// advancing, so nothing at a wrong speed is ever written. Back at 44.1 kHz: the stream restarts and, the device having
// locked once already, is running again at once (ruling 20).
static void unsupportedRateShowsState() {
    Rig r(device({source("Main", 1)}), {0}, 0.0, 44100.0, 0.0);
    BridgeClient client(r.dir.path, r.dir.path);
    client.attach(r.desc.serial);
    CHECK(r.runUntilRunning(15.0));
    r.runUntil(15.0);
    const double changeAt = r.now;
    r.mas.changeRate(changeAt, 96000.0);
    r.realignBlocks();
    r.published = 96000.0;
    double unsupportedAt = -1.0;
    FrameIndex writtenThen = -1;
    r.runUntil(changeAt + 2.0, [&](FrameIndex, double t) {
        if (unsupportedAt < 0.0 && client.status(ns(t)) == BridgeClient::Status::RateNotSupported) {
            unsupportedAt = t;
            writtenThen = r.engine->stats().writtenTo;
        }
    });
    // The ring itself: written up to writtenThen and not one frame further, 2 s later.
    const FrameIndex writtenNow = r.engine->stats().writtenTo;
    bool lastIn = false, nextIn = true;
    float x[2];
    r.seg->source(0).read(writtenThen - 1, x, 1, &lastIn);
    r.seg->source(0).read(writtenThen, x, 1, &nextIn);
    const bool frozen = writtenNow == writtenThen && lastIn && !nextIn;
    const bool stillUnsupported = r.state() == 4;
    r.mas.changeRate(r.now, 44100.0);
    r.realignBlocks();
    r.published = 44100.0;
    const double backAt = r.now;
    double runningAt = -1.0;
    long incompleteAfter1s = 0;
    DelayFit late;
    std::vector<float> blk;
    r.runUntil(backAt + 25.0, [&](FrameIndex b, double t) {
        if (runningAt < 0.0 && r.state() == 2) runningAt = t;
        if (t > backAt + 1.0 && t <= backAt + 10.0 && !r.readBlock(0, b, blk)) ++incompleteAfter1s;
        if (t > backAt + 10.0) late.add(r, b);
    });
    const DeviceEngine::Stats st = r.engine->stats();
    printf("unsupportedRateShowsState: \"%s\" %.1f ms after 96 kHz was published; ring frozen %s; running again "
           "%.1f ms after 44.1 kHz returned, %ld incomplete blocks from 1 s to 10 s; from 10 s: %ld blocks fitted, %ld "
           "incomplete, worst delay error %.2f frames; restarts %llu\n",
           BridgeClient::statusText(BridgeClient::Status::RateNotSupported), (unsupportedAt - changeAt) * 1e3,
           frozen ? "yes" : "no", (runningAt - backAt) * 1e3, incompleteAfter1s, late.fits, late.incomplete,
           late.worst, (unsigned long long)st.restarts);
    CHECK(unsupportedAt > 0.0 && unsupportedAt - changeAt < 0.01);
    CHECK(stillUnsupported);
    CHECK(frozen);
    CHECK(runningAt > 0.0 && runningAt - backAt < 0.01);   // ruling 20: no new wait for lock
    CHECK(r.startingAfterRunning == 0);                     // not one transfer at starting on the way back
    CHECK(incompleteAfter1s == 0);
    CHECK(late.ok(1000));
    CHECK(st.restarts == 1);
}

// Maschine stalls for 20 ms with its counter frozen (no clock samples meanwhile): the delay is 20 ms too large. The
// engine drops device frames instead of slewing for 26 s: the delay is back within 8 frames in under 3 s (the
// engine's own estimate), the output's phase confirms it from 3 s on, the write position never jumps or goes back
// (no resync, no overlap), and every block read after the stall is complete. The estimate is sampled once per
// block, so its peak is seen after a few transfers have already dropped frames.
static void maschineStallRecoversWithinSeconds() {
    Rig r(device({source("Main", 1)}), {0}, 50.0, 44100.0, 0.0);
    CHECK(r.runUntilRunning(15.0));
    r.runUntil(20.0);
    const double stallAt = r.now;
    r.mas.freeze(stallAt, 0.020);
    double backAt = -1.0, worstLate = 0.0, worstEstimate = 0.0;
    long incomplete = 0;
    std::vector<float> blk;
    r.runUntil(stallAt + 20.0, [&](FrameIndex b, double t) {
        const DeviceEngine::Stats st = r.engine->stats();
        worstEstimate = std::fmax(worstEstimate, st.delayError);
        if (backAt < 0.0 && t > stallAt + 0.021 && std::fabs(st.delayError) <= 8.0) backAt = t;
        if (!r.readBlock(0, b, blk)) { ++incomplete; return; }
        if (t > stallAt + 3.0) worstLate = worse(worstLate, r.phaseError(blk.data(), 1, kBlock, b, freqOf(0)));
    });
    const DeviceEngine::Stats st = r.engine->stats();
    printf("maschineStallRecoversWithinSeconds: delay error up to %.0f frames, back within 8 frames %.2f s after the "
           "stall; %llu device frames dropped in %llu skips; worst delay error %.2f frames from 3 s to 20 s; %ld "
           "incomplete blocks; resyncs %llu, overlap %llu\n", worstEstimate, backAt - stallAt,
           (unsigned long long)st.skippedFrames, (unsigned long long)st.skips, worstLate, incomplete,
           (unsigned long long)st.resyncs, (unsigned long long)st.overlapFrames);
    CHECK(worstEstimate > 600.0);   // 882 frames at the stall; sampled once per block, after a few transfers' skips
    CHECK(backAt > 0.0 && backAt - stallAt < 3.0);
    CHECK(worstLate <= 8.0);
    CHECK(incomplete == 0);
    CHECK(st.resyncs == 0 && st.overlapFrames == 0 && st.restarts == 0);
    CHECK(r.state() == 2);
}

// Maschine restarts: its clock samples stop for 1 s, then come from a new pid with the counter jumped forward
// (ClockShare seeds a new process forward; here 2 s further than time alone would give). The engine restarts the
// loop, the write position only goes forward, and (ruling 20) the header stays running: every block read from 10 ms
// after the restart on is complete. The loop locks again and holds the fixed delay. Then a new pid whose counter
// simply goes on (a seed that matches time), and the same pid with its counter jumping 2 s forward without a pause:
// each one restart, forward only.
static void maschineRestartIsForwardOnly() {
    struct Case { bool newPid; double pause, extra; int transfer; const char* name; };
    for (const Case& c : {Case{true, 1.0, 2.0, 48, "new pid, counter 2 s ahead"},
                          Case{true, 1.0, 0.0, 48, "new pid, counter on time"},
                          Case{false, 0.0, 2.0, 48, "same pid, counter jumps 2 s"},
                          Case{false, 0.0, 2.0, 256, "same pid, counter jumps 2 s, 256-frame transfers"}}) {
        const int target = kBlock + int(std::ceil(c.transfer * 44100.0 / kDevRate));
        Rig r(device({source("Main", 1)}), {0}, -80.0, 44100.0, 10.0, false, target, c.transfer);
        CHECK(r.runUntilRunning(15.0));
        r.runUntil(15.0);
        if (c.pause > 0.0) {
            r.publishing = false;
            r.runUntil(15.0 + c.pause);
        }
        r.mas.jump(r.now, c.extra * 44100.0);
        r.realignBlocks();
        if (c.newPid) r.pid = 5151;
        r.publishing = true;
        const double restartAt = r.now;
        bool stayedRunning = true, unlocked = false;
        double relockedAt = -1.0;
        DelayFit late;
        long incompleteAcross = 0;   // from 10 ms after the restart: written at the new counter right away
        std::vector<float> blk;
        r.runUntil(restartAt + 30.0, [&](FrameIndex b, double t) {
            stayedRunning = stayedRunning && r.state() == 2;
            const DeviceEngine::Stats st = r.engine->stats();
            unlocked = unlocked || !st.locked;
            if (unlocked && relockedAt < 0.0 && st.locked) relockedAt = t;
            if (t > restartAt + 0.01 && !r.readBlock(0, b, blk)) ++incompleteAcross;
            if (t > restartAt + 10.0) late.add(r, b);
        });
        const DeviceEngine::Stats st = r.engine->stats();
        printf("maschineRestartIsForwardOnly: %s: restarts %llu, header running throughout %s (after every one of %ld "
               "transfers: %ld at starting), loop locked again after %.1f s; %ld incomplete blocks from 10 ms after the "
               "restart; from 10 s: %ld blocks fitted, worst delay error %.2f frames; overlap %llu frames\n", c.name,
               (unsigned long long)st.restarts, stayedRunning ? "yes" : "no", r.transfersSeen,
               r.startingAfterRunning, relockedAt - restartAt, incompleteAcross, late.fits, late.worst,
               (unsigned long long)st.overlapFrames);
        CHECK(st.restarts == 1);
        CHECK(stayedRunning);
        CHECK(r.startingAfterRunning == 0);
        CHECK(unlocked && relockedAt > 0.0 && relockedAt - restartAt < 15.0);
        CHECK(incompleteAcross == 0);
        CHECK(late.ok(1000));
        CHECK(st.overlapFrames < 200);   // a new loop may anchor a few frames below the old; those are dropped
    }
}

// Task 11 bug 2 (176 of 526 dropouts in the safe run began with no fade-out, after skips, a restart and resyncs):
// every way the engine breaks the stream must reach a Receiver without a click. The output is read through
// BridgeClient, block after block as a Receiver plays it, across
//  - a Maschine stall of 20 ms (the engine drops device frames: skips),
//  - the counter jumping 2 s (a restart of the drift loop),
//  - the counter jumping 20 ms (an underrun: the engine re-syncs forward, the reader first finds frames missing).
// The device sends a 0.5 sine at 440 Hz: at 44.1 kHz no two neighbouring samples differ by more than 0.032, and a
// 64-frame fade adds at most 0.008. A step above 0.08 is a click; a run of exact zeros right after a sample above
// 0.02 is a hard cut (the independent check's test on the WAV).
static void discontinuitiesFadeOut() {
    struct Case { int kind; const char* name; };
    for (const Case& c : {Case{0, "stall 20 ms (skips)"}, Case{1, "counter jumps 2 s (restart)"},
                          Case{2, "counter jumps 20 ms (resync)"}}) {
        Rig r(device({source("Main", 1)}), {0}, 50.0, 44100.0, 0.0);
        BridgeClient client(r.dir.path, r.dir.path);
        client.attach(r.desc.serial);
        float buf[kBlock];
        float* out[1] = {buf};
        CHECK(r.runUntilRunning(15.0));
        r.runUntil(20.0, [&](FrameIndex b, double t) { client.read(0, b, 0, out, 1, kBlock, ns(t)); });
        const DeviceEngine::Stats before = r.engine->stats();
        const double eventAt = r.now;
        if (c.kind == 0) r.mas.freeze(eventAt, 0.020);
        else r.mas.jump(eventAt, (c.kind == 1 ? 2.0 : 0.020) * 44100.0);
        if (c.kind != 0) r.realignBlocks();
        float prev = buf[kBlock - 1], lastLoud = 0.0f;
        double worstStep = 0.0;
        int zeros = 0, hardCuts = 0, silences = 0;
        long blocks = 0, full = 0;
        r.runUntil(eventAt + 5.0, [&](FrameIndex b, double t) {
            full += client.read(0, b, 0, out, 1, kBlock, ns(t)) == kBlock;
            ++blocks;
            for (int i = 0; i < kBlock; ++i) {
                const float x = buf[i];
                worstStep = std::fmax(worstStep, std::fabs(double(x) - double(prev)));
                if (x == 0.0f) {
                    if (++zeros == 3) {
                        ++silences;
                        if (std::fabs(lastLoud) > 0.02f) ++hardCuts;
                    }
                } else {
                    zeros = 0;
                    lastLoud = x;
                }
                prev = x;
            }
        });
        const DeviceEngine::Stats st = r.engine->stats();
        printf("discontinuitiesFadeOut: %s: skips %llu, restarts %llu, resyncs %llu; %ld of %ld blocks full; %d "
               "silences, %d hard cuts; largest step %.4f\n", c.name,
               (unsigned long long)(st.skips - before.skips), (unsigned long long)(st.restarts - before.restarts),
               (unsigned long long)(st.resyncs - before.resyncs), full, blocks, silences, hardCuts, worstStep);
        if (c.kind == 0) CHECK(st.skips > before.skips);
        if (c.kind == 1) CHECK(st.restarts == before.restarts + 1);
        if (c.kind == 2) CHECK(st.resyncs > before.resyncs && st.restarts == before.restarts);
        CHECK(full > blocks * 9 / 10);   // it plays again
        CHECK(hardCuts == 0);
        CHECK(worstStep < 0.08);
    }
}

// A back end may deliver a transfer late, after connection(false) (another thread). The header must stay "not
// connected" until connection(true): a late captured() must not overwrite it with running.
static void lateTransferKeepsNotConnected() {
    struct FakeBackend : Backend {
        DeviceDescription desc;
        Callbacks cb;
        DeviceDescription describe() const override { return desc; }
        bool start(Callbacks c, std::string&) override { cb = std::move(c); return true; }
        void stop() override {}
    } fake;
    fake.desc = device({source("Main", 1)});
    TempDir dir;
    SegmentLayout l;
    l.rate = 44100.0;
    l.device_name = fake.desc.name;
    l.serial = fake.desc.serial;
    l.sources = fake.desc.sources;
    l.ring_frames = 48000;
    std::string why;
    std::unique_ptr<Segment> seg = Segment::create(l, why, dir.path);
    CHECK(seg != nullptr);
    if (!seg) return;
    DeviceEngine engine(fake, *seg, kTargetLow, {0});
    CHECK(engine.start(why));
    std::vector<float> frames(kTransfer, 0.1f);
    FrameIndex m = 1000000;
    double t = 0.0;
    for (int i = 0; i < 12000; ++i) {   // 12 s of 1 ms transfers and 44.1 kHz Maschine blocks, exact times: locks
        t = 0.001 * (i + 1);
        for (double tm; (tm = double(m - 1000000) / 44100.0) <= t; m += kBlock) engine.onMaschineClock({tm, m}, 44100.0, 1);
        fake.cb.captured(frames.data(), kTransfer, t);
    }
    const uint32_t running = seg->header().state.load();
    fake.cb.connection(false);
    fake.cb.captured(frames.data(), kTransfer, t + 0.001);   // late
    const uint32_t afterLate = seg->header().state.load();
    fake.cb.connection(true);
    fake.cb.captured(frames.data(), kTransfer, t + 0.002);
    const uint32_t back = seg->header().state.load();
    printf("lateTransferKeepsNotConnected: state %u before, %u after a late transfer, %u after the replug\n", running,
           afterLate, back);
    CHECK(running == 2);
    CHECK(afterLate == 3);
    CHECK(back == 2);
}

// Ruling 60: frames the back end lost before they reached the engine (its queue overflowed) come as lost(n, now). The
// engine counts them as delivered (the drift loop's frame count stays exact), re-syncs once, and the next frames are
// a break with a fade-out tail and a fade-in: no step larger than the sine's own, no further re-sync, the delay holds.
static void lostFramesKeepThePlace() {
    struct FakeBackend : Backend {
        DeviceDescription desc;
        Callbacks cb;
        DeviceDescription describe() const override { return desc; }
        bool start(Callbacks c, std::string&) override { cb = std::move(c); return true; }
        void stop() override {}
    } fake;
    fake.desc = device({source("Main", 1)});
    TempDir dir;
    SegmentLayout l;
    l.rate = 44100.0;
    l.device_name = fake.desc.name;
    l.serial = fake.desc.serial;
    l.sources = fake.desc.sources;
    l.ring_frames = 48000;
    std::string why;
    std::unique_ptr<Segment> seg = Segment::create(l, why, dir.path);
    CHECK(seg != nullptr);
    if (!seg) return;
    DeviceEngine engine(fake, *seg, kTargetLow, {0});
    CHECK(engine.start(why));
    CHECK(bool(fake.cb.lost));
    std::vector<float> frames(kTransfer);
    FrameIndex m = 1000000, d = 0;
    auto transfer = [&](int i, bool deliver) {   // device transfer i (1 ms), the Maschine blocks up to its end
        const double t = 0.001 * (i + 1);
        for (double tm; (tm = double(m - 1000000) / 44100.0) <= t; m += kBlock) engine.onMaschineClock({tm, m}, 44100.0, 1);
        for (int k = 0; k < kTransfer; ++k) frames[size_t(k)] = float(0.5 * std::sin(2.0 * M_PI * 440.0 * double(d + k) / kDevRate));
        d += kTransfer;
        if (deliver) fake.cb.captured(frames.data(), kTransfer, t);
        return t;
    };
    int i = 0;
    for (; i < 12000; ++i) transfer(i, true);   // locks
    const DeviceEngine::Stats before = engine.stats();
    double lastLost = 0.0;
    for (int k = 0; k < 10; ++k, ++i) lastLost = transfer(i, false);   // 10 transfers never reach the engine
    fake.cb.lost(10 * kTransfer, lastLost);
    const DeviceEngine::Stats atLoss = engine.stats();
    for (int k = 0; k < 100; ++k, ++i) transfer(i, true);
    // The ring around the break, as a reader sees it (before the ring wraps): 512 frames before the gap to 1024 after.
    const FrameIndex from = before.writtenTo - 512, to = before.writtenTo + 480 + 1024;
    std::vector<float> got(size_t(to - from));
    bool complete = false;
    seg->source(0).read(from, got.data(), int(to - from), &complete);
    double worstStep = 0.0;
    for (size_t k = 1; k < got.size(); ++k) worstStep = std::fmax(worstStep, std::fabs(double(got[k]) - double(got[k - 1])));
    for (int k = 100; k < 2000; ++k, ++i) transfer(i, true);
    const DeviceEngine::Stats after = engine.stats();
    printf("lostFramesKeepThePlace: lost %llu frames, resyncs %llu -> %llu -> %llu, written %lld -> %lld (+%lld for "
           "480 lost + 2000 ms), delay error %+.2f, largest step around the break %.4f\n",
           (unsigned long long)after.lostFrames, (unsigned long long)before.resyncs,
           (unsigned long long)atLoss.resyncs, (unsigned long long)after.resyncs, (long long)before.writtenTo,
           (long long)after.writtenTo, (long long)(after.writtenTo - before.writtenTo), after.delayError, worstStep);
    CHECK(after.lostFrames == 480);
    CHECK(atLoss.resyncs == before.resyncs + 1);
    CHECK(after.resyncs == atLoss.resyncs);   // no underrun afterwards: the lost frames were accounted
    CHECK(std::fabs(after.delayError) < 8.0 && after.locked);
    // Written on for 2000 transfers plus the 10 lost, 48 frames each at 44.1 / 48 (the gap included).
    const double expect = 2010.0 * kTransfer * 44100.0 / kDevRate;
    CHECK(std::fabs(double(after.writtenTo - before.writtenTo) - expect) < 32.0);
    CHECK(worstStep < 0.08);
    CHECK(seg->header().state.load() == 2);
}

// A second process (a plug-in scanner) publishes clock samples between Maschine's, with its own pid and counter. They
// are ignored while Maschine's pid is alive: no restart, the delay holds within 8 frames, state stays running. Once
// Maschine's pid has been silent for more than 500 ms, the other one is taken (one restart).
static void alternatingPidIsIgnored() {
    Rig r(device({source("Main", 1)}), {0}, 30.0, 44100.0, 0.0);
    CHECK(r.runUntilRunning(15.0));
    r.runUntil(15.0);
    FrameIndex otherFrame = r.masNext + 777777;
    double worst = 0.0;
    bool stayed = true;
    std::vector<float> blk;
    int n = 0;
    r.runUntil(25.0, [&](FrameIndex b, double t) {
        if (++n % 2 == 0) {   // the other process, every other Maschine block, half a block later
            r.engine->onMaschineClock({t + 0.0014 + r.jitter(r.rng), otherFrame}, 44100.0, 9999);
            otherFrame += kBlock;
        }
        stayed = stayed && r.state() == 2;
        if (r.readBlock(0, b, blk)) worst = worse(worst, r.phaseError(blk.data(), 1, kBlock, b, freqOf(0)));
        else stayed = false;
    });
    DeviceEngine::Stats st = r.engine->stats();
    printf("alternatingPidIsIgnored: %llu samples ignored, restarts %llu, worst delay error %.2f frames over 10 s\n",
           (unsigned long long)st.ignoredSamples, (unsigned long long)st.restarts, worst);
    CHECK(st.ignoredSamples > 1000);
    CHECK(st.restarts == 0);
    CHECK(stayed);
    CHECK(worst <= 8.0);

    // Maschine's pid goes silent; the other goes on. Taken over after 500 ms, not before.
    r.publishing = false;
    const double silentFrom = r.now;
    double takenAt = -1.0;
    r.runUntil(silentFrom + 1.0, [&](FrameIndex, double t) {
        r.engine->onMaschineClock({t + r.jitter(r.rng), otherFrame}, 44100.0, 9999);
        otherFrame += kBlock;
        if (takenAt < 0.0 && r.engine->stats().restarts == 1) takenAt = t;   // after the next transfer applied it
    });
    st = r.engine->stats();
    printf("alternatingPidIsIgnored: the other pid taken %.3f s after Maschine's went silent; restarts %llu\n",
           takenAt - silentFrom, (unsigned long long)st.restarts);
    // 500 ms after Maschine's last sample (up to one block and the jitter before silentFrom), never much before
    CHECK(takenAt - silentFrom > 0.49 && takenAt - silentFrom < 0.52);
    CHECK(st.restarts == 1);
}

// The engine's threads as in bridged: SimBackend's own thread (real time, CLOCK_MONOTONIC) calls captured() while a
// clock thread calls onMaschineClock() and a reader reads the rings. For the thread sanitizer; 1.5 s.
static void realTimeThreads() {
    TempDir dir;
    DeviceDescription d = device({source("Main", 2), source("Track", 1)});
    SimBackend sim(d, 0.0, 0.1, kTransfer, 1, false);
    SegmentLayout l;
    l.rate = 44100.0;
    l.device_name = d.name;
    l.serial = d.serial;
    l.sources = d.sources;
    l.ring_frames = 48000;
    std::string why;
    std::unique_ptr<Segment> seg = Segment::create(l, why, dir.path);
    CHECK(seg != nullptr);
    if (!seg) return;
    DeviceEngine engine(sim, *seg, kTargetLow, {0, 1});
    CHECK(engine.start(why));
    std::atomic<bool> stop{false};
    auto mono = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    const double t0 = mono();
    std::thread clock([&] {
        FrameIndex next = 0;
        while (!stop.load()) {
            const double t = mono();
            const FrameIndex f = FrameIndex((t - t0) * 44100.0) / kBlock * kBlock;
            if (f >= next) { engine.onMaschineClock({t, f}, 44100.0, 77); next = f + kBlock; }
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
    });
    long reads = 0, complete = 0;
    std::vector<float> buf(size_t(kBlock) * 2);
    while (mono() - t0 < 1.5) {
        const FrameIndex f = FrameIndex((mono() - t0) * 44100.0);
        bool c = false;
        seg->source(0).read(f, buf.data(), kBlock, &c);
        ++reads;
        complete += c;
        (void)engine.stats();
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    stop.store(true);
    clock.join();
    engine.stop();
    engine.stop();   // idempotent
    const DeviceEngine::Stats st = engine.stats();
    printf("realTimeThreads: %llu transfers, %ld reads (%ld complete), state after stop %u\n",
           (unsigned long long)st.transfers, reads, complete, seg->header().state.load());
    CHECK(st.transfers > 1000);
    CHECK(complete > reads / 2);
    CHECK(seg->header().state.load() == 0);
}

// start() refuses what it cannot run, with a reason: a source index out of range, one given twice, a segment whose
// sources differ from the device's.
static void startRejectsBadSources() {
    TempDir dir;
    DeviceDescription d = device({source("Main", 2), source("Track", 1)});
    SimBackend sim(d, 0.0, 0.0, kTransfer, 1, true);
    SegmentLayout l;
    l.rate = 44100.0;
    l.device_name = d.name;
    l.serial = d.serial;
    l.sources = d.sources;
    l.ring_frames = 4800;
    std::string why;
    std::unique_ptr<Segment> seg = Segment::create(l, why, dir.path);
    CHECK(seg != nullptr);
    if (!seg) return;
    for (const std::vector<int>& bad : {std::vector<int>{2}, std::vector<int>{-1}, std::vector<int>{0, 0}}) {
        DeviceEngine e(sim, *seg, kTargetLow, bad);
        why.clear();
        CHECK(!e.start(why));
        CHECK(!why.empty());
    }
    l.sources = {source("Main", 1), source("Track", 1)};
    l.serial = "OTHER";
    std::unique_ptr<Segment> other = Segment::create(l, why, dir.path);
    CHECK(other != nullptr);
    if (!other) return;
    DeviceEngine e(sim, *other, kTargetLow, {0});
    why.clear();
    CHECK(!e.start(why));
    printf("startRejectsBadSources: last reason \"%s\"\n", why.c_str());
    CHECK(!why.empty());
}

int main() {
    startRejectsBadSources();
    sineArrivesContinuous();
    allSourcesSampleAligned();
    unplugFadesAndReplugResumesSameDelay();
    maschineRateChangeRelocks();
    unsupportedRateShowsState();
    maschineStallRecoversWithinSeconds();
    maschineRestartIsForwardOnly();
    discontinuitiesFadeOut();
    lateTransferKeepsNotConnected();
    lostFramesKeepThePlace();
    alternatingPidIsIgnored();
    realTimeThreads();
    delayIsConstantAcrossOneHour();
    printf("engine_test: %d failed\n", checkFailures);
    return checkExit();
}
