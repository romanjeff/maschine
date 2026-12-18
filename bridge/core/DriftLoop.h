// Device clock -> Maschine clock: the resampling ratio and the Maschine frame each device frame is written at.
// One per device and direction. Not thread-safe; no allocation, no I/O, no system calls.
//
// Terms
//  - A clock sample (now, frame): at time `now` (seconds, any one time base shared by both clocks) the clock's
//    frame counter stood at `frame`. onDevice() gets one after each USB transfer or ALSA period, with `frame` the
//    count of device frames delivered so far (the next frame's index); onMaschine() one per Maschine block.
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
//  - Maschine rate change: every >= 0.25 s, the Maschine rate is measured from raw samples. If it is within 1 % of
//    the other supported rate (44100 or 48000), the loop restarts at that rate: Maschine DLL reset, W re-anchored,
//    boot phase, locked() false. A rate within neither is ignored (a stall of Maschine, not a rate change).
//    The caller must treat this as a stream restart: the re-anchored W may lie below what was already written.
#pragma once

#include "core/Dll.h"
#include "core/Frames.h"

namespace bridge {

struct ClockSample { double now; FrameIndex frame; };   // one observation of a clock

class DriftLoop {
public:
    DriftLoop(double device_rate, double maschine_rate, int target_delay_frames);
    void onDevice(ClockSample s);             // after each USB transfer or ALSA period
    void onMaschine(ClockSample s);           // from ClockShare (Task 4)
    double ratio() const { return ratio_; }   // for the Resampler: Maschine frames per device frame
    // Where device frame d lands in Maschine frames, for d at or after the first frame of the newest transfer.
    // Valid once both clocks have been seen (anchored()); 0 before.
    FrameIndex writeIndexFor(FrameIndex device_frame) const;
    bool locked() const { return phase_ == Phase::Run; }   // after the boot and tuning periods
    // After an underrun: the write position jumps forward so that the delay is the target again. Never backward
    // (readers are not safe against rewrites), so it never makes the delay larger than the target.
    void resyncToTarget();

    bool anchored() const { return phase_ != Phase::Waiting; }
    double maschineRate() const { return masRate_; }   // the supported rate in use (44100 or 48000)
    double delayError() const { return err_; }         // e of the model above, Maschine frames

private:
    enum class Phase { Waiting, Boot, Tune, Run };
    double masTimeToFrame(double t) const;
    double devFrameToTime(double d) const;
    double estimatedError() const;
    void anchor(double now);
    void setPhase(Phase p, double now);
    void applyBandwidths();
    void startReacquire(double now);
    void restartAtMaschineRate(double rate, ClockSample s);

    double devRate_, masRate_, target_;
    Dll dev_, mas_;
    bool devSeen_ = false, masSeen_ = false;
    FrameIndex devFrame_ = 0, masFrame_ = 0;   // frames of the newest samples
    ClockSample rateRef_{0.0, 0};               // start of the current Maschine rate measurement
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
