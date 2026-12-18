// See DriftLoop.h for the model. Written from F. Adriaensen, "Using a DLL to filter time" (2005); the periods and
// bandwidths below are values of Overwitch (GPLv3), cited, not its code.
#include "core/DriftLoop.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <numbers>

namespace bridge {

namespace {

constexpr double kBootSeconds = 3.0;    // Overwitch resampler.c, BOOTING_PERIOD_US
constexpr double kTuneSeconds = 4.0;    // Overwitch resampler.c, TUNING_PERIOD_US
// Bandwidth of the delay correction, Hz: the values Overwitch resampler.c passes to ow_dll_host_set_loop_filter() in
// its boot, tune and run states. Here they set the time constant 1 / (2 pi B) of a proportional correction on top of
// a feed-forward rate ratio, which is not what they mean in Overwitch's filter cascade; they were re-validated for
// this loop by driftloop_test (delay within +-8 frames over an hour with 0.5 ms jitter).
constexpr double kBootLoopHz = 1.0, kTuneLoopHz = 0.5, kRunLoopHz = 0.05;
constexpr double kDllHz = 0.1;          // Overwitch dll.c, ow_dll_overbridge_init(): w = 2 pi 0.1 dt
constexpr double kReacquireDllHz = 1.0; // ours: time only (period held), after a discontinuity
constexpr double kBootMaxError = 4.0, kTuneMaxError = 2.0;   // frames, to leave boot and tune
constexpr double kMaxDeviation = 1000e-6;                    // of the ratio from nominal
constexpr double kDiscontinuity = 0.010;                     // seconds off the DLL's prediction
constexpr double kReacquireSeconds = 1.0;
constexpr double kRateWindow = 0.25, kRateTolerance = 0.01;  // Maschine rate cross-check
constexpr int kRateMismatchWindows = 2;                      // windows in a row off the published rate

} // namespace

DriftLoop::DriftLoop(double device_rate, double maschine_rate, int target_delay_frames)
    : devRate_(device_rate), masRate_(maschine_rate), target_(target_delay_frames),
      ratio_(maschine_rate / device_rate) {}

double DriftLoop::devFrameToTime(double d) const { return dev_.time() + (d - double(devFrame_)) * dev_.period(); }

double DriftLoop::masTimeToFrame(double t) const { return double(masFrame_) + (t - mas_.time()) / mas_.period(); }

double DriftLoop::estimatedError() const {
    return basePos_ - target_ - masTimeToFrame(devFrameToTime(double(baseFrame_)));
}

void DriftLoop::applyBandwidths() {
    const double dllHz = fast_ ? kReacquireDllHz : kDllHz;
    if (devSeen_) dev_.setBandwidth(dllHz, fast_);
    if (masSeen_) mas_.setBandwidth(dllHz, fast_);
}

void DriftLoop::setPhase(Phase p, double now) {
    phase_ = p;
    phaseStart_ = now;
    applyBandwidths();
}

void DriftLoop::anchor(double now, bool forwardOnly) {
    // W at the end of the newest transfer. That transfer is resampled with ratio_ (the value read after the
    // onDevice() that reported it), whether the caller did so before this restart or does so after it: so a restart
    // keeps ratio_, and the new rate's ratio applies from the next onDevice(). Changing it here would move the start
    // of a transfer not yet resampled (writePosition() of its first frame) back by n * (new - old) frames.
    const double oldPos = basePos_ + double(devFrame_ - baseFrame_) * ratio_;
    baseFrame_ = devFrame_;
    const double wanted = target_ + masTimeToFrame(devFrameToTime(double(baseFrame_)));
    if (forwardOnly) {
        basePos_ = oldPos + std::max(0.0, std::round(wanted - oldPos));   // forward, whole frames, as resyncToTarget()
    } else {
        basePos_ = std::round(wanted);
        ratio_ = masRate_ / devRate_;   // nothing resampled yet
    }
    err_ = estimatedError();
    ++epoch_;
    setPhase(Phase::Boot, now);
}

double DriftLoop::loopHz() const {
    if (phase_ == Phase::Boot) return kBootLoopHz;
    return (phase_ == Phase::Tune || fast_) ? kTuneLoopHz : kRunLoopHz;
}

void DriftLoop::updateRatio() {
    const double nominal = masRate_ / devRate_;
    const double r = dev_.period() / mas_.period() - 2.0 * std::numbers::pi * loopHz() * err_ / devRate_;
    ratio_ = std::clamp(r, nominal * (1.0 - kMaxDeviation), nominal * (1.0 + kMaxDeviation));
}

void DriftLoop::startReacquire(double now) {
    reacquireUntil_ = now + kReacquireSeconds;
    fast_ = true;
    applyBandwidths();
}

void DriftLoop::onDevice(ClockSample s) {
    if (!devSeen_) {
        devSeen_ = true;
        dev_.reset(s.now, 1.0 / devRate_, kDllHz);
        devFrame_ = s.frame;
        if (masSeen_) anchor(s.now, false);
        return;
    }
    const FrameIndex n = s.frame - devFrame_;
    if (n <= 0) return;   // nothing new
    const FrameIndex previous = devFrame_;
    if (std::fabs(s.now - (dev_.time() + double(n) * dev_.period())) > kDiscontinuity) {
        dev_.reset(s.now, dev_.period(), kDllHz);
        startReacquire(s.now);
    } else {
        dev_.update(s.now, double(n));
    }
    devFrame_ = s.frame;
    if (phase_ == Phase::Waiting) return;

    // The frames reported last time were resampled with the ratio read after that report.
    basePos_ += double(previous - baseFrame_) * ratio_;
    baseFrame_ = previous;

    err_ = estimatedError();
    if (fast_ && s.now >= reacquireUntil_) {
        fast_ = false;
        applyBandwidths();
    }
    updateRatio();

    const double inPhase = s.now - phaseStart_;
    if (phase_ == Phase::Boot && inPhase >= kBootSeconds && std::fabs(err_) < kBootMaxError) setPhase(Phase::Tune, s.now);
    else if (phase_ == Phase::Tune && inPhase >= kTuneSeconds && std::fabs(err_) < kTuneMaxError) setPhase(Phase::Run, s.now);
}

void DriftLoop::onMaschine(ClockSample s) {
    if (!masSeen_) {
        masSeen_ = true;
        mas_.reset(s.now, 1.0 / masRate_, kDllHz);
        masFrame_ = s.frame;
        rateRef_ = s;
        if (devSeen_) anchor(s.now, false);
        return;
    }
    if (pendingRate_ > 0.0) {
        restartAtMaschineRate(s);
        return;
    }
    const FrameIndex n = s.frame - masFrame_;
    if (n <= 0) return;
    checkMaschineRate(s);
    if (std::fabs(s.now - (mas_.time() + double(n) * mas_.period())) > kDiscontinuity) {
        mas_.reset(s.now, mas_.period(), kDllHz);
        startReacquire(s.now);
    } else {
        mas_.update(s.now, double(n));
    }
    masFrame_ = s.frame;
}

void DriftLoop::setMaschineRate(double rate) {
    if (!(rate > 0.0)) return;
    if (!masSeen_) {   // nothing to restart yet
        masRate_ = rate;
        if (!devSeen_) ratio_ = masRate_ / devRate_;
        return;
    }
    pendingRate_ = rate == masRate_ ? 0.0 : rate;
}

void DriftLoop::restartAtMaschineRate(ClockSample s) {
    masRate_ = pendingRate_;
    pendingRate_ = 0.0;
    mas_.reset(s.now, 1.0 / masRate_, kDllHz);
    masFrame_ = s.frame;
    rateRef_ = s;
    rateMismatches_ = 0;
    implausible_ = false;
    fast_ = false;
    if (phase_ != Phase::Waiting) anchor(s.now, true);
    else if (devSeen_) anchor(s.now, false);
}

// The cross-check only: it never restarts the loop.
void DriftLoop::checkMaschineRate(ClockSample s) {
    if (s.now - rateRef_.now < kRateWindow) return;
    const double measured = double(s.frame - rateRef_.frame) / (s.now - rateRef_.now);
    rateRef_ = s;
    if (std::fabs(measured / masRate_ - 1.0) > kRateTolerance) {
        if (++rateMismatches_ >= kRateMismatchWindows) implausible_ = true;
    } else {
        rateMismatches_ = 0;
        implausible_ = false;
    }
}

FrameIndex DriftLoop::writeIndexFor(FrameIndex device_frame) const {
    return FrameIndex(std::llround(writePosition(device_frame)));
}

double DriftLoop::writePosition(FrameIndex device_frame) const {
    assert(phase_ != Phase::Waiting && "writeIndexFor() before both clocks were seen");
    if (phase_ == Phase::Waiting) return 0.0;
    return basePos_ + double(device_frame - baseFrame_) * ratio_;
}

void DriftLoop::resyncToTarget() {
    if (phase_ == Phase::Waiting) return;
    // A whole number of frames, so that the resampler's fractional phase still matches basePos_.
    const double jump = std::round(-estimatedError());
    if (jump > 0.0) basePos_ += jump;
    err_ = estimatedError();
    updateRatio();   // not the ratio computed from the error before the jump
    ++epoch_;
}

void DriftLoop::skipDeviceFrames(FrameIndex n) {
    if (phase_ == Phase::Waiting) return;
    // After onDevice(), baseFrame_ is the newest transfer's first frame and basePos_ its write position. Moving
    // baseFrame_ forward with basePos_ kept maps the first frame still to be fed to the same W; the next onDevice()
    // then integrates only the frames fed (devFrame_ - baseFrame_) at the ratio read after this call.
    n = std::min(n, devFrame_ - baseFrame_);
    if (n <= 0) return;
    baseFrame_ += n;
    err_ = estimatedError();
    updateRatio();
    ++epoch_;
}

} // namespace bridge
