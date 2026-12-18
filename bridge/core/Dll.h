// Delay-locked loop: a filtered estimate of when a periodic event happens, from jittered timestamps of it.
//
// Written from the published method: F. Adriaensen, "Using a DLL to filter time" (Linux Audio Conference 2005),
// the second-order loop of zita-ajbridge. Per update of one period T, with e = now - (predicted time):
//     time     <- predicted + b * e
//     period   <- period + c * e
//     b = sqrt(2) * w, c = w * w, w = 2 * pi * bandwidth * T     (damping 0.707)
// An update that spans k periods (a USB transfer of k frames when one period is one frame) predicts k periods
// ahead and applies k times the per-period gains: the loop's continuous-time response stays the same. That holds
// while k * b is small, which it is for every use here (k * b < 0.03); the gains are capped at 0.5 for safety.
// Time is in seconds, double.
#pragma once

namespace bridge {

class Dll {
public:
    void reset(double now, double period, double bandwidth_hz);   // `now` is the time of this update
    // New gains; time and period go on. With hold_period, only the time is corrected (a first-order loop): for
    // re-anchoring the time after a discontinuity without letting the fast loop's noise into the period.
    void setBandwidth(double bandwidth_hz, bool hold_period = false);
    void update(double now) { update(now, 1.0); }                 // one call per period of the clock being tracked
    void update(double now, double periods);                      // one call spanning `periods` periods
    double period() const { return period_; }                     // smoothed seconds per period
    double time() const { return time_; }                         // smoothed time of the last update
    double timeOfNext() const { return time_ + period_; }

private:
    double time_ = 0.0, period_ = 0.0, b_ = 0.0, c_ = 0.0;
};

} // namespace bridge
