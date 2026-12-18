// Device clock -> Maschine clock: the resampling ratio and the Maschine frame each device frame is written at.
// One per device and direction. Not thread-safe; no allocation, no I/O, no system calls.
//
// Terms
//  - A clock sample (now, frame): at time `now` (seconds, any one time base shared by both clocks) the clock's
//    frame counter stood at `frame`. onDevice() gets one after each USB transfer or ALSA period, with `frame` the
//    count of device frames delivered so far (the next frame's index); onMaschine() one per Maschine block.
//  - The caller's sequence for one transfer of device frames [F_prev, F) (F_prev = F of the previous report):
//        loop.onDevice({now, F});                       // reports [F_prev, F): these frames exist now
//        resampler.process(frames, F - F_prev, out, cap, loop.ratio(), &used);
//        ring.write(loop.writeIndexFor(F_prev) ..., out, produced);   // or continue the contiguous output stream
//    writeIndexFor(F) is where the NEXT transfer starts. Maschine samples may arrive anywhere in between.
//  - t_d: the moment the device clock reaches device frame d, on that time base.
//  - M(t): Maschine's frame counter at time t, real-valued.
//  - The delay of device frame d:  delay(d) = writeIndexFor(d) - M(t_d), in Maschine frames.
//    The loop holds delay(d) at target_delay_frames. A constant offset between the timestamps and the true capture
//    (transport latency) is invisible to it and must be budgeted by the caller, as must the resampler's lookahead
//    (Resampler::delayFrames()).
//
// Model
//  - Each clock's frame -> time mapping is estimated by its own Dll (period = one frame, so an update spans the
//    frames since the last sample). t_d ~ devDll.time() + (d - lastDeviceFrame) * devDll.period(), and
//    M(t) ~ lastMaschineFrame + (t - masDll.time()) / masDll.period().
//  - The write position W(d) is not taken from these estimates directly, because the resampler's output is one
//    contiguous stream: W advances by exactly ratio() Maschine frames per device frame, as the resampler's output
//    does. W is anchored once (writeIndexFor(first frame) = round(M(t_first) + target)) and moved only by
//    resyncToTarget() or a restart. The frames of a transfer are those resampled with the ratio() read right after
//    the onDevice() that reported them; W integrates exactly that.
//  - Delay error, at the first frame of the newest transfer: e = W(d) - target - M(t_d)  (Maschine frames).
//  - Ratio (src_ratio of libsamplerate: Maschine frames out per device frame in):
//        ratio = devDll.period() / masDll.period()  -  2 * pi * B * e / device_rate
//    The first term is the measured rate ratio (feed-forward: device seconds per frame over Maschine seconds per
//    frame), the second a proportional correction that pulls e to 0 with time constant 1 / (2 pi B). The feed-
//    forward term already follows drift, so no integral term is needed and e has no steady-state offset.
//    Clamped to nominal * (1 +- 1000 ppm), nominal = maschine_rate / device_rate.
//  - Phases, with the periods of Overwitch resampler.c (BOOTING_PERIOD_US 3 s, TUNING_PERIOD_US 4 s) and its loop
//    bandwidths for the correction B (1.0, 0.5, 0.05 Hz, the values passed to ow_dll_host_set_loop_filter):
//        boot (>= 3 s and |e| < 4 frames):  B = 1 Hz
//        tune (>= 4 s and |e| < 2 frames):  B = 0.5 Hz
//        run (locked()):                    B = 0.05 Hz
//    Both DLLs run at 0.1 Hz throughout, the bandwidth of Overwitch dll.c (ow_dll_overbridge_init). A wider DLL
//    during boot was tried and rejected: its period noise grows as bandwidth^1.5 (about 240 ppm rms at 1 Hz with
//    0.5 ms jitter), and the 0.1 Hz loop then turned that into a delay error of several frames just after locking.
//  - A timestamp more than 10 ms off its DLL's prediction is a discontinuity (a stall, lost frames): that DLL
//    re-anchors on it, keeping its period, and for 1 s both DLLs correct only their time (period held) at 1 Hz and
//    B is the tune value, to re-acquire quickly without disturbing the period. W is not moved; the caller sees the
//    underrun and calls resyncToTarget().
//  - Maschine rate: an input, never inferred. setMaschineRate() passes the rate Maschine publishes (ClockShare,
//    Task 4, publishes rate and frame together in each sample; the first sample carrying a new rate is the first
//    block at that rate). Call setMaschineRate() with that sample's rate BEFORE onMaschine() of that sample. A change
//    of the value is the only thing that restarts the loop: that onMaschine() resets the Maschine DLL on its sample
//    at the new period, before and instead of the discontinuity check (so the step in period is never mistaken for
//    a stall), W is re-anchored forward only (below), the phase goes back to boot (locked() false)
//    and epoch() goes up. The rate measured from raw samples (windows of >= 0.25 s) is only a cross-check:
//    implausibleMaschineClock() is true after two windows in a row more than 1 % off the published rate. One bad
//    window is normal: a stall of Maschine (its counter frozen for 20 ms) makes one 0.25 s window read 8 % slow.
//  - W never moves backward (readers are not safe against rewrites): a re-anchor after a restart and a re-sync both
//    move W forward by whole frames or not at all. A restart keeps ratio(): the newest transfer is resampled with
//    the ratio read after its onDevice(), whether before or after the restart, and W already counts it at that
//    ratio; the new rate's ratio starts with the next onDevice(). When the delay is above the target (Maschine stalled with its
//    counter frozen, or the restart's estimate was below the old W), the ratio slews it back, at most 1000 ppm, about
//    48 frames per second of delay at 48 kHz: a 20 or 22 ms Maschine stall takes 26-27 s (driftloop_test). A caller
//    that cannot wait that long drops device frames with skipDeviceFrames() instead (under 0.5 s, driftloop_test).
//  - epoch() counts discontinuities of W the engine must know about: the first anchor, every restart, every
//    resyncToTarget(), every skipDeviceFrames() (W stays continuous there, but the device frames fed do not).
#pragma once

#include "core/Dll.h"
#include "core/Frames.h"

#include <cstdint>

namespace bridge {

struct ClockSample { double now; FrameIndex frame; };   // one observation of a clock

class DriftLoop {
public:
    DriftLoop(double device_rate, double maschine_rate, int target_delay_frames);
    void onDevice(ClockSample s);             // after each USB transfer or ALSA period
    void onMaschine(ClockSample s);           // from ClockShare (Task 4)
    // The rate Maschine publishes, called before onMaschine() with the rate of that same sample (see above); a value
    // different from the current one restarts the loop in that onMaschine(). Before the first onMaschine() it only
    // replaces the constructor's rate. Non-positive values are ignored.
    void setMaschineRate(double rate);
    double ratio() const { return ratio_; }   // for the Resampler: Maschine frames per device frame
    // Where device frame d lands in Maschine frames, for d at or after the first frame of the newest transfer.
    // Valid once both clocks have been seen (anchored()); 0 before, and a failed assert in a debug build.
    FrameIndex writeIndexFor(FrameIndex device_frame) const;   // writePosition() rounded to a whole frame
    double writePosition(FrameIndex device_frame) const;       // W(device_frame) exactly, for checks and tests
    bool locked() const { return phase_ == Phase::Run; }   // after the boot and tuning periods
    // After an underrun: the write position jumps forward so that the delay is the target again. Never backward
    // (readers are not safe against rewrites), so it never makes the delay larger than the target. The ratio is
    // recomputed from the new error: call it before reading ratio() for the newest transfer. Bumps epoch().
    void resyncToTarget();
    // Too much delay (Maschine stalled with its counter frozen): call after the onDevice() that reported the newest
    // transfer [F_prev, F) and before its frames are resampled. Its first n frames (at most F - F_prev) are dropped,
    // never fed to the resampler: the next frame fed, F_prev + n, maps to W(F_prev), so the write position stays
    // continuous (no jump, never backward) and the delay shrinks by about n * ratio(). Faster than slewing at
    // 1000 ppm: the 960 frames of a 20 ms stall are gone after 20 transfers of 48 frames, against 26 s. The error and the
    // ratio are recomputed (read ratio() after this). Bumps epoch(). Nothing happens before anchored() or for n <= 0.
    void skipDeviceFrames(FrameIndex n);

    bool anchored() const { return phase_ != Phase::Waiting; }
    double maschineRate() const { return masRate_; }   // the published rate in use
    bool implausibleMaschineClock() const { return implausible_; }   // the measured rate disagrees (see above)
    uint32_t epoch() const { return epoch_; }          // 0 until anchored; see above
    double delayError() const { return err_; }         // e of the model above, Maschine frames

private:
    enum class Phase { Waiting, Boot, Tune, Run };
    double masTimeToFrame(double t) const;
    double devFrameToTime(double d) const;
    double estimatedError() const;
    void anchor(double now, bool forwardOnly);
    double loopHz() const;
    void updateRatio();
    void setPhase(Phase p, double now);
    void applyBandwidths();
    void startReacquire(double now);
    void restartAtMaschineRate(ClockSample s);
    void checkMaschineRate(ClockSample s);

    double devRate_, masRate_, target_;
    Dll dev_, mas_;
    bool devSeen_ = false, masSeen_ = false;
    FrameIndex devFrame_ = 0, masFrame_ = 0;   // frames of the newest samples
    double pendingRate_ = 0.0;                  // published rate not applied yet (0: none)
    ClockSample rateRef_{0.0, 0};               // start of the current Maschine rate measurement
    int rateMismatches_ = 0;                    // windows in a row off the published rate
    bool implausible_ = false;
    uint32_t epoch_ = 0;
    FrameIndex baseFrame_ = 0;                  // first frame of the newest transfer
    double basePos_ = 0.0;                      // W(baseFrame_)
    double ratio_;
    double err_ = 0.0;
    Phase phase_ = Phase::Waiting;
    double phaseStart_ = 0.0;
    double reacquireUntil_ = -1e300;            // fast gains until this time after a discontinuity
    bool fast_ = false;                         // the bandwidths in use are the reacquire ones
};

} // namespace bridge
