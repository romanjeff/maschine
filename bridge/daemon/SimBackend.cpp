#include "daemon/SimBackend.h"

#include <chrono>
#include <cmath>

namespace bridge {

namespace {
double monotonicSeconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();  // CLOCK_MONOTONIC on Linux
}
}  // namespace

SimBackend::SimBackend(DeviceDescription d, double ppm, double jitter_ms, int transfer_frames, uint32_t seed,
                       bool simulated)
    : desc_(std::move(d)), transfer_frames_(transfer_frames), clock_rate_(desc_.rate * (1.0 + ppm * 1e-6)),
      jitter_s_(jitter_ms * 1e-3), rng_(seed), simulated_(simulated) {
    desc_.transfer_frames = transfer_frames_;
    for (const SourceInfo &s : desc_.sources) capture_channels_ += s.channels;
    for (const SourceInfo &s : desc_.destinations) playback_channels_ += s.channels;
    capture_.resize(size_t(transfer_frames_) * size_t(capture_channels_));
    playback_.resize(size_t(transfer_frames_) * size_t(playback_channels_) + 1);
}

SimBackend::~SimBackend() { stop(); }

bool SimBackend::start(Callbacks cb, std::string &why) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (started_ || stopping_) { why = "already started"; return false; }
    if (transfer_frames_ <= 0 || desc_.rate <= 0.0) { why = "bad transfer size or rate"; return false; }
    cb_ = std::move(cb);
    started_ = true;
    if (!simulated_) {
        t0_ = monotonicSeconds();
        thread_ = std::thread([this] { threadMain(); });
    }
    return true;
}

void SimBackend::stop() {
    std::thread t;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        t = std::move(thread_);
    }
    wake_.notify_all();
    if (t.joinable()) t.join();   // after this the thread is gone; the lock was released for it to finish
}

void SimBackend::applyPlug(bool plugged) {
    if (plugged == plugged_) return;
    plugged_ = plugged;
    if (cb_.connection) cb_.connection(plugged);
}

void SimBackend::unplug() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (simulated_) { pending_plug_.push_back(false); return; }
    if (started_ && !stopping_) applyPlug(false); else plugged_ = false;
}

void SimBackend::replug() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (simulated_) { pending_plug_.push_back(true); return; }
    if (started_ && !stopping_) applyPlug(true); else plugged_ = true;
}

void SimBackend::deliverDue(double device_time) {
    while (!stopping_ && completionTime(next_transfer_) <= device_time) {
        const int64_t k = next_transfer_++;
        const double jitter = jitter_s_ * gauss_(rng_);   // drawn even when unplugged: the run stays reproducible
        if (!plugged_) continue;                          // the device clock ran on; this transfer is lost
        const double now = completionTime(k) + (simulated_ ? 0.0 : t0_) + jitter;
        const int64_t first = k * transfer_frames_;
        for (int i = 0; i < transfer_frames_; ++i) {
            int c = 0;
            for (const SourceInfo &s : desc_.sources)
                for (int ch = 0; ch < s.channels; ++ch, ++c) {
                    const double cycles = channelFrequency(c) * double(first + i) / desc_.rate;
                    capture_[size_t(i) * size_t(capture_channels_) + size_t(c)] =
                        float(0.5 * std::sin(2.0 * M_PI * (cycles - std::floor(cycles))));
                }
        }
        if (cb_.captured) cb_.captured(capture_.data(), transfer_frames_, now);
        if (cb_.wantPlayback) {
            std::fill(playback_.begin(), playback_.end(), 0.0f);
            cb_.wantPlayback(playback_.data(), transfer_frames_, now);
            last_playback_.assign(playback_.begin(), playback_.end() - 1);
        }
    }
}

void SimBackend::advanceTo(double sim_now) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!simulated_ || !started_ || stopping_) return;
    for (bool p : pending_plug_) applyPlug(p);
    pending_plug_.clear();
    deliverDue(sim_now);
}

void SimBackend::threadMain() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopping_) {
        deliverDue(monotonicSeconds() - t0_);
        if (stopping_) break;
        const double due = t0_ + completionTime(next_transfer_);
        wake_.wait_until(lock, std::chrono::steady_clock::time_point(
                                   std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                       std::chrono::duration<double>(due))));
    }
}

std::vector<float> SimBackend::lastPlayback() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_playback_;
}

}  // namespace bridge
