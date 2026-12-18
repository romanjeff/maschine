// DriftLoop against simulated clocks: no threads, no sleeps, simulated time only.
//
// Time is the simulation's true time in seconds. The device clock reports every 48 of its frames (a 1 ms USB
// transfer at 48 kHz), Maschine every 128 of its frames (one audio block). Both reports carry 0.5 ms of Gaussian
// jitter on the timestamp (fixed seed). The delay is measured as DriftLoop.h defines it:
//     delay(d) = writeIndexFor(d) - M(t_d)
// where t_d is the true moment the device clock reaches frame d and M(t) Maschine's true frame counter at t.
#include "core/DriftLoop.h"
#include "tests/Check.h"

#include <cmath>
#include <cstdio>
#include <random>

using namespace bridge;

constexpr double kHoldSeconds = 3600.0;  // one simulated hour: about 3 s here, about 20 s under the sanitizers

constexpr double kDeviceRate = 48000.0;
constexpr int kTarget = 300;              // frames
constexpr double kJitter = 0.5e-3;        // seconds, standard deviation

// A frame counter running at `rate` (true frames per true second), piecewise so that the rate can change.
struct SimClock {
    double rate;
    double baseTime;          // the counter is at baseFrame at baseTime
    double baseFrame = 0.0;
    double frameAt(double t) const { return baseFrame + (t - baseTime) * rate; }
    double timeOf(double f) const { return baseTime + (f - baseFrame) / rate; }
    void changeRate(double t, double newRate) { baseFrame = frameAt(t); baseTime = t; rate = newRate; }
    // The counter stops at time t for `seconds`, then goes on from where it stopped.
    void freeze(double t, double seconds) { baseFrame = frameAt(t); baseTime = t + seconds; }
};

struct Sim {
    SimClock dev, mas;
    double lost = 0.0;        // device frames that were never reported (a stall): reported frame d is true d + lost
    FrameIndex devNext = 0, masNext = 0;
    std::mt19937_64 rng;
    std::normal_distribution<double> jitter{0.0, kJitter};
    DriftLoop loop;
    double now = 0.0;
    bool deviceStalled = false;
    double published;         // the Maschine rate ClockShare publishes, passed with every Maschine sample
    int devBlock = 48;        // device frames per transfer
    // The caller's order. false: onDevice(), resample (f()), then later Maschine samples. true: the Maschine samples
    // due before the next transfer arrive between onDevice() and the resample.
    bool maschineBeforeResample = false;

    Sim(double devPpm, double masRate, uint64_t seed = 20261217)
        : dev{kDeviceRate * (1.0 + devPpm * 1e-6), 0.0123}, mas{masRate, 0.0}, rng(seed),
          loop(kDeviceRate, masRate, kTarget), published(masRate) {}

    double devTime(FrameIndex d) const { return dev.timeOf(double(d) + lost); }
    // The delay of reported device frame d, as DriftLoop.h defines it.
    double delayOf(FrameIndex d) const { return double(loop.writeIndexFor(d)) - mas.frameAt(devTime(d)); }
    FrameIndex lastDevice() const { return devNext - devBlock; }   // the frame count of the newest report

    void maschineSample(double tm) {
        now = tm;
        loop.setMaschineRate(published);
        loop.onMaschine({tm + jitter(rng), masNext});
        masNext += 128;
    }

    // Runs both clocks until true time `end`; after each device report, calls f().
    template <class F> void runUntil(double end, F&& f) {
        for (;;) {
            const double td = devTime(devNext), tm = mas.timeOf(double(masNext));
            if (td <= tm) {
                if (td > end) break;
                now = td;
                if (deviceStalled) { lost += devBlock; continue; }   // frames that never arrive
                loop.onDevice({td + jitter(rng), devNext});
                devNext += devBlock;
                if (maschineBeforeResample) {
                    const double next = std::fmin(devTime(devNext), end);
                    while (mas.timeOf(double(masNext)) <= next) maschineSample(mas.timeOf(double(masNext)));
                    now = td;
                }
                f();
            } else {
                if (tm > end) break;
                maschineSample(tm);
            }
        }
    }
    void runUntil(double end) { runUntil(end, [] {}); }

    // Runs until locked() or `deadline`; returns whether it locked.
    bool runUntilLocked(double deadline) {
        while (!loop.locked() && now < deadline) runUntil(now + 0.1);
        return loop.locked();
    }
};

// Holds the delay for kHoldSeconds after locking, for device clocks at -300, 0 and +300 ppm, Maschine at 44.1 and
// 48 kHz. The ratio settles: over the last minute its mean is within 2 ppm of the true ratio (no systematic error),
// its wander under 25 ppm rms and 100 ppm worst. The wander is the jitter that gets through the DLLs; 100 ppm is
// 0.17 cent, far below audible pitch modulation.
static void driftLoopHoldsDelay() {
    for (double masRate : {44100.0, 48000.0}) {
        for (double ppm : {-300.0, 0.0, 300.0}) {
            Sim s(ppm, masRate);
            const bool locked = s.runUntilLocked(15.0);
            CHECK(locked);
            if (!locked) continue;
            const double lockedAt = s.now, end = s.now + kHoldSeconds;
            const double trueRatio = masRate / s.dev.rate;
            double worst = 0.0, worstAt = 0.0, worstRatio = 0.0, sumRatio = 0.0, sumRatio2 = 0.0;
            long nRatio = 0;
            bool stayedLocked = true;
            s.runUntil(end, [&] {
                const double err = std::fabs(s.delayOf(s.lastDevice()) - kTarget);
                if (err > worst) { worst = err; worstAt = s.now - lockedAt; }
                stayedLocked = stayedLocked && s.loop.locked();
                if (s.now > end - 60.0) {
                    const double r = s.loop.ratio() / trueRatio - 1.0;
                    worstRatio = std::fmax(worstRatio, std::fabs(r));
                    sumRatio += r;
                    sumRatio2 += r * r;
                    ++nRatio;
                }
            });
            const double meanRatio = sumRatio / double(nRatio), rmsRatio = std::sqrt(sumRatio2 / double(nRatio));
            printf("driftLoopHoldsDelay: Maschine %5.0f Hz, device %+4.0f ppm: locked after %.1f s, worst delay error "
                   "%.2f frames (%.0f s after locking) in %.0f s, ratio in the last minute: mean %+.2f ppm, rms %.1f ppm, worst %.1f ppm\n",
                   masRate, ppm, lockedAt, worst, worstAt, kHoldSeconds, meanRatio * 1e6, rmsRatio * 1e6, worstRatio * 1e6);
            CHECK(stayedLocked);
            CHECK(worst <= 8.0);
            CHECK(std::fabs(meanRatio) < 2e-6);
            CHECK(rmsRatio < 25e-6);
            CHECK(worstRatio < 100e-6);
        }
    }
}

// The device stops delivering for 200 ms (its frames are lost) and Maschine reads past what was written: an
// underrun. resyncToTarget() moves the write position forward, never back, and the delay returns to the same target.
static void underrunResyncsToSameDelay() {
    Sim s(300.0, 48000.0);
    CHECK(s.runUntilLocked(15.0));
    s.runUntil(s.now + 60.0);
    const FrameIndex before = s.loop.writeIndexFor(s.lastDevice());
    CHECK(std::fabs(s.delayOf(s.lastDevice()) - kTarget) <= 8.0);

    s.deviceStalled = true;
    s.runUntil(s.now + 0.2);
    s.deviceStalled = false;
    s.runUntil(s.now + 0.0011);   // the first transfer after the stall
    const FrameIndex d = s.lastDevice();
    const double lateBy = kTarget - s.delayOf(d);
    CHECK(lateBy > 9000.0);       // without a re-sync, this frame would land about 200 ms too early: an underrun
    const FrameIndex extrapolated = s.loop.writeIndexFor(d);
    const uint32_t epoch = s.loop.epoch();
    s.loop.resyncToTarget();
    CHECK(s.loop.epoch() == epoch + 1);
    CHECK(s.loop.writeIndexFor(d) >= extrapolated);   // forward only
    CHECK(s.loop.writeIndexFor(d) > before);
    const double right = s.delayOf(d) - kTarget;
    printf("underrunResyncsToSameDelay: %.0f frames late before the re-sync, %+.1f frames off target right after it\n",
           lateBy, right);
    CHECK(std::fabs(right) < 100.0);   // one jittered timestamp: within a few standard deviations (24 frames each)

    s.runUntil(s.now + 5.0);
    double worst = 0.0;
    bool stayedLocked = true;
    s.runUntil(s.now + 60.0, [&] {
        worst = std::fmax(worst, std::fabs(s.delayOf(s.lastDevice()) - kTarget));
        stayedLocked = stayedLocked && s.loop.locked();
    });
    printf("underrunResyncsToSameDelay: worst delay error %.2f frames from 5 s to 65 s after the re-sync\n", worst);
    CHECK(worst <= 8.0);
    CHECK(stayedLocked);
}

// Maschine goes from 44.1 to 48 kHz and publishes it (its frame counter goes on). locked() turns false, epoch() goes
// up once, the write position does not go back, the loop locks again and then holds the delay in 48 kHz frames.
static void rateChangeOfMaschineIsDetected() {
    Sim s(100.0, 44100.0);
    CHECK(s.runUntilLocked(15.0));
    s.runUntil(s.now + 20.0);
    CHECK(s.loop.locked());
    CHECK(s.loop.epoch() == 1);
    const double changeAt = s.now;
    const FrameIndex d0 = s.lastDevice();
    const FrameIndex w0 = s.loop.writeIndexFor(d0);
    s.mas.changeRate(changeAt, 48000.0);
    s.masNext = FrameIndex(std::ceil(s.mas.frameAt(changeAt) / 128.0)) * 128;
    s.published = 48000.0;
    double unlockedAt = -1.0;
    bool forward = true;
    FrameIndex lastW = w0, lastD = d0;
    s.runUntil(changeAt + 1.0, [&] {
        if (unlockedAt < 0 && !s.loop.locked()) unlockedAt = s.now;
        forward = forward && s.loop.writeIndexFor(lastD) >= lastW;
        lastD = s.lastDevice();
        lastW = s.loop.writeIndexFor(lastD);
    });
    CHECK(unlockedAt > 0.0);
    CHECK(forward);
    CHECK(s.loop.maschineRate() == 48000.0);
    CHECK(s.loop.epoch() == 2);
    CHECK(!s.loop.implausibleMaschineClock());
    const bool relocked = s.runUntilLocked(changeAt + 30.0);
    CHECK(relocked);
    printf("rateChangeOfMaschineIsDetected: unlocked %.3f s after the change, locked again after %.1f s\n",
           unlockedAt - changeAt, s.now - changeAt);
    double worst = 0.0;
    s.runUntil(s.now + 60.0, [&] { worst = std::fmax(worst, std::fabs(s.delayOf(s.lastDevice()) - kTarget)); });
    printf("rateChangeOfMaschineIsDetected: worst delay error %.2f frames in the minute after relocking\n", worst);
    CHECK(worst <= 8.0);
    CHECK(std::fabs(s.loop.ratio() / (48000.0 / s.dev.rate) - 1.0) < 100e-6);
    CHECK(s.loop.epoch() == 2);
}

// Maschine's clock runs at 44.1 kHz while 48 kHz stays published: the measured rate only raises
// implausibleMaschineClock(), it never restarts the loop.
static void unpublishedRateChangeIsOnlyFlagged() {
    Sim s(0.0, 48000.0);
    CHECK(s.runUntilLocked(15.0));
    s.runUntil(s.now + 5.0);
    CHECK(!s.loop.implausibleMaschineClock());
    const double changeAt = s.now;
    s.mas.changeRate(changeAt, 44100.0);
    s.masNext = FrameIndex(std::ceil(s.mas.frameAt(changeAt) / 128.0)) * 128;
    double flaggedAt = -1.0;
    s.runUntil(changeAt + 2.0, [&] { if (flaggedAt < 0 && s.loop.implausibleMaschineClock()) flaggedAt = s.now; });
    printf("unpublishedRateChangeIsOnlyFlagged: flagged %.2f s after the change\n", flaggedAt - changeAt);
    CHECK(flaggedAt > 0.0 && flaggedAt - changeAt < 1.0);
    CHECK(s.loop.maschineRate() == 48000.0);
    CHECK(s.loop.epoch() == 1);
}

// A device far off its nominal rate (2000 ppm): the ratio never leaves nominal +-1000 ppm.
static void ratioIsClamped() {
    Sim s(2000.0, 48000.0);
    double worst = 0.0;
    s.runUntil(30.0, [&] { worst = std::fmax(worst, std::fabs(s.loop.ratio() - 1.0)); });
    CHECK(worst <= 1000e-6 + 1e-12);
    CHECK(worst > 999e-6);   // it did hit the clamp
}

// Maschine stalls for 20 or 22 ms with its counter frozen (at 48 kHz, one 0.25 s window then measures about
// 44.1 kHz). That is no rate change: no restart, the write position never goes back, the loop stays locked, and the
// delay returns to the target by slewing (it cannot jump back: the ring forbids rewriting).
static void maschineStallIsNotARateChange() {
    for (double stall : {0.020, 0.022}) {
        Sim s(0.0, 48000.0);
        CHECK(s.runUntilLocked(15.0));
        s.runUntil(20.0);
        const FrameIndex d0 = s.lastDevice();
        const FrameIndex w0 = s.loop.writeIndexFor(d0);
        const uint32_t epoch = s.loop.epoch();
        s.mas.freeze(s.now, stall);
        bool stayedLocked = true, rateKept = true, forward = true, plausible = true;
        FrameIndex lastW = w0, lastD = d0;
        double backAt = -1.0, worstAfter = 0.0;
        s.runUntil(s.now + 90.0, [&] {
            stayedLocked = stayedLocked && s.loop.locked();
            rateKept = rateKept && s.loop.maschineRate() == 48000.0;
            plausible = plausible && !s.loop.implausibleMaschineClock();
            // W of the frame seen last time must not have moved back
            forward = forward && s.loop.writeIndexFor(lastD) >= lastW;
            lastD = s.lastDevice();
            lastW = s.loop.writeIndexFor(lastD);
            const double err = std::fabs(s.delayOf(s.lastDevice()) - kTarget);
            if (backAt < 0.0 && err <= 8.0 && s.now > 20.1) backAt = s.now;
            if (backAt > 0.0 && s.now > backAt + 1.0) worstAfter = std::fmax(worstAfter, err);
        });
        printf("maschineStallIsNotARateChange: %.0f ms stall: delay back within 8 frames %.1f s later, worst %.2f "
               "frames after that\n", stall * 1e3, backAt - 20.0, worstAfter);
        CHECK(stayedLocked);
        CHECK(rateKept);
        CHECK(plausible);
        CHECK(s.loop.epoch() == epoch);
        CHECK(forward);
        CHECK(backAt > 0.0 && backAt - 20.0 < 40.0);
        CHECK(worstAfter <= 8.0);
    }
}

// The caller resamples each transfer [F_prev, F) right after onDevice(F) reported it, with ratio(), and writes it
// from writeIndexFor(F_prev). Across a published rate change (both directions), with 48- and 256-frame transfers and
// with the restart's Maschine sample arriving after or before that resample, no transfer may start below the end
// of the one before: start >= previous start + n * ratio used - 0.5, on the exact positions (writePosition()).
// Whether a restart's forward jump hides an overlap depends on the jitter, so each case runs with 8 seeds.
static void transfersNeverOverlapAcrossRestart() {
    for (auto rates : {std::pair{48000.0, 44100.0}, std::pair{44100.0, 48000.0}}) {
        for (int block : {48, 256}) {
            for (bool between : {false, true}) {
                double worst = -1e9;
                for (uint64_t seed = 1; seed <= 8; ++seed) {
                    Sim s(0.0, rates.first, seed);
                    s.devBlock = block;
                    s.maschineBeforeResample = between;
                    CHECK(s.runUntilLocked(15.0));
                    double prevEnd = 0.0;
                    bool started = false;
                    auto resample = [&] {
                        const double start = s.loop.writePosition(s.lastDevice() - block);
                        if (started) worst = std::fmax(worst, prevEnd - start);
                        prevEnd = start + block * s.loop.ratio();
                        started = true;
                    };
                    s.runUntil(s.now + 2.0, resample);
                    const double changeAt = s.now + 0.0005;
                    s.mas.changeRate(changeAt, rates.second);
                    s.masNext = FrameIndex(std::ceil(s.mas.frameAt(changeAt) / 128.0)) * 128;
                    s.published = rates.second;
                    const uint32_t epoch = s.loop.epoch();
                    s.runUntil(changeAt + 3.0, resample);
                    CHECK(s.loop.epoch() == epoch + 1);
                }
                printf("transfersNeverOverlapAcrossRestart: %.0f -> %.0f Hz, %3d-frame transfers, Maschine sample %s "
                       "the resample: worst overlap %+.3f frames over 8 seeds\n", rates.first, rates.second, block,
                       between ? "before" : "after ", worst);
                CHECK(worst <= 0.5);
            }
        }
    }
}

int main() {
    driftLoopHoldsDelay();
    underrunResyncsToSameDelay();
    rateChangeOfMaschineIsDetected();
    ratioIsClamped();
    maschineStallIsNotARateChange();
    unpublishedRateChangeIsOnlyFlagged();
    transfersNeverOverlapAcrossRestart();
    printf("driftloop_test: %d failed\n", checkFailures);
    return checkExit();
}
