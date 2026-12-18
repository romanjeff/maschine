// A simulated device for the tests of the device engine: a sine per channel, a clock that is off by some ppm, and
// jitter on the times it reports.
#pragma once

#include "core/Backend.h"

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

namespace bridge {

class SimBackend : public Backend {
public:
    // ppm: the device clock runs at rate * (1 + ppm * 1e-6). jitter_ms: standard deviation of Gaussian noise
    // (fixed seed) on the reported `now` only, never on the frame count. A transfer is transfer_frames frames at the
    // device's own clock; `now` is the time the transfer completed.
    // simulated == false: start() runs a thread, paced by CLOCK_MONOTONIC, and `now` is on that clock.
    // simulated == true: no thread. The caller moves time with advanceTo(); `now` is simulated seconds since
    // start(), which is 0.
    SimBackend(DeviceDescription, double ppm, double jitter_ms, int transfer_frames = 48, uint32_t seed = 1,
               bool simulated = false);
    ~SimBackend() override;

    DeviceDescription describe() const override { return desc_; }
    bool start(Callbacks, std::string &why) override;
    void stop() override;

    // Simulated mode: delivers, on the caller's thread, every transfer that completes by sim_now.
    void advanceTo(double sim_now);

    // Unplug: no more captured callbacks, connection(false) once. Replug: connection(true) once, reports resume.
    // The device clock keeps running while unplugged, so the frames of that time are lost, as on real hardware
    // (the sines carry on, so the lost frames show as a phase jump).
    // Real-time mode: immediate. Simulated mode: takes effect at the next advanceTo().
    void unplug();
    void replug();

    // The last frames wantPlayback filled (transfer_frames frames, interleaved); empty before the first.
    std::vector<float> lastPlayback() const;
    double channelFrequency(int channel) const { return 440.0 * (1.0 + 0.25 * channel); }

    // Callbacks run with an internal lock held: they must not call back into the SimBackend.
private:
    void applyPlug(bool plugged);                 // lock held
    void deliverDue(double device_time);          // lock held: every transfer completing by device_time
    double completionTime(int64_t k) const { return double(k + 1) * transfer_frames_ / clock_rate_; }
    void threadMain();

    DeviceDescription desc_;
    int transfer_frames_, capture_channels_ = 0, playback_channels_ = 0;
    double clock_rate_, jitter_s_;

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    Callbacks cb_;
    std::mt19937 rng_;
    std::normal_distribution<double> gauss_{0.0, 1.0};
    bool started_ = false, stopping_ = false, plugged_ = true, simulated_;
    std::vector<bool> pending_plug_;              // simulated mode: unplug/replug requests for the next advanceTo
    int64_t next_transfer_ = 0;                   // device transfers completed so far, delivered or lost
    double t0_ = 0.0;                             // real-time mode: CLOCK_MONOTONIC at start()
    std::vector<float> capture_, playback_, last_playback_;
    std::thread thread_;
};

}  // namespace bridge
