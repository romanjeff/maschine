// See DriftLoop.h for the model. Written from F. Adriaensen, "Using a DLL to filter time" (2005); the periods and
// bandwidths below are values of Overwitch (GPLv3), cited, not its code.
#include "core/DriftLoop.h"

#include <cmath>
#include <numbers>

namespace bridge {

namespace {

constexpr double kBootSeconds = 3.0;    // Overwitch resampler.c, BOOTING_PERIOD_US
constexpr double kTuneSeconds = 4.0;    // Overwitch resampler.c, TUNING_PERIOD_US
// Bandwidth of the delay correction, Hz: Overwitch resampler.c's ow_dll_host_set_loop_filter() bandwidths for the
// boot, tune and run states.
constexpr double kBootLoopHz = 1.0, kTuneLoopHz = 0.5, kRunLoopHz = 0.05;
constexpr double kDllHz = 0.1;          // Overwitch dll.c, ow_dll_overbridge_init(): w = 2 pi 0.1 dt
constexpr double kReacquireDllHz = 1.0; // ours: time only (period held), after a discontinuity
constexpr double kBootMaxError = 4.0, kTuneMaxError = 2.0;   // frames, to leave boot and tune
constexpr double kMaxDeviation = 1000e-6;                    // of the ratio from nominal
constexpr double kDiscontinuity = 0.010;                     // seconds off the DLL's prediction
constexpr double kReacquireSeconds = 1.0;
constexpr double kRateWindow = 0.25, kRateTolerance = 0.01;  // Maschine rate measurement
constexpr double kMaschineRates[] = {44100.0, 48000.0};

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

void DriftLoop::anchor(double now) {
    baseFrame_ = devFrame_;
    basePos_ = std::round(target_ + masTimeToFrame(devFrameToTime(double(baseFrame_))));
    ratio_ = masRate_ / devRate_;
    err_ = estimatedError();
    setPhase(Phase::Boot, now);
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
        if (masSeen_) anchor(s.now);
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
    const double loopHz = phase_ == Phase::Boot ? kBootLoopHz
                        : (phase_ == Phase::Tune || fast_) ? kTuneLoopHz : kRunLoopHz;
    const double nominal = masRate_ / devRate_;
    double r = dev_.period() / mas_.period() - 2.0 * std::numbers::pi * loopHz * err_ / devRate_;
    if (r > nominal * (1.0 + kMaxDeviation)) r = nominal * (1.0 + kMaxDeviation);
    if (r < nominal * (1.0 - kMaxDeviation)) r = nominal * (1.0 - kMaxDeviation);
    ratio_ = r;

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
        if (devSeen_) anchor(s.now);
        return;
    }
    const FrameIndex n = s.frame - masFrame_;
    if (n <= 0) return;
    if (s.now - rateRef_.now >= kRateWindow) {
        const double measured = double(s.frame - rateRef_.frame) / (s.now - rateRef_.now);
        rateRef_ = s;
        for (double rate : kMaschineRates) {
            if (rate != masRate_ && std::fabs(measured / rate - 1.0) < kRateTolerance) {
                restartAtMaschineRate(rate, s);
                return;
            }
        }
    }
    if (std::fabs(s.now - (mas_.time() + double(n) * mas_.period())) > kDiscontinuity) {
        mas_.reset(s.now, mas_.period(), kDllHz);
        startReacquire(s.now);
    } else {
        mas_.update(s.now, double(n));
    }
    masFrame_ = s.frame;
}

void DriftLoop::restartAtMaschineRate(double rate, ClockSample s) {
    masRate_ = rate;
    mas_.reset(s.now, 1.0 / rate, kDllHz);
    masFrame_ = s.frame;
    fast_ = false;
    if (devSeen_) anchor(s.now);
}

FrameIndex DriftLoop::writeIndexFor(FrameIndex device_frame) const {
    if (phase_ == Phase::Waiting) return 0;
    return FrameIndex(std::llround(basePos_ + double(device_frame - baseFrame_) * ratio_));
}

void DriftLoop::resyncToTarget() {
    if (phase_ == Phase::Waiting) return;
    // A whole number of frames, so that the resampler's fractional phase still matches basePos_.
    const double jump = std::round(-estimatedError());
    if (jump > 0.0) basePos_ += jump;
    err_ = estimatedError();
}

} // namespace bridge
