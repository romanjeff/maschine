// How bridged reaches one USB audio device. Plain C++: no Linux, USB, ALSA or VST3 header, so the engine that
// drives a Backend can be tested against a simulated one.
#pragma once

#include "core/Layout.h"

#include <functional>
#include <string>
#include <vector>

namespace bridge {

struct DeviceDescription {
    std::string name, serial;
    double rate;                                  // the device's nominal sample rate
    std::vector<SourceInfo> sources, destinations;  // the channels of each, in order, make up the device's frames
    int transfer_frames = 0;                      // device frames per transfer (the most one captured() delivers
                                                  // at a time, nominally); 0 = unknown. Sizes the fixed delay.
};

class Backend {
public:
    struct Callbacks {
        // Interleaved, all device channels. `now` is when the transfer completed (seconds, CLOCK_MONOTONIC);
        // the frames are those delivered since the previous report.
        std::function<void(const float *frames, int count, double now)> captured;
        // Fills `count` device-rate frames to send, interleaved; returns how many it filled.
        std::function<int(float *frames, int count, double now)> wantPlayback;
        std::function<void(bool connected)> connection;
        // Optional. `count` device frames were lost on the host side before the next captured() (the back end's
        // processing fell behind and its queue overflowed, ruling 60); `now` is when the last of them arrived (the
        // same time base as captured()'s). Called on the captured() thread, ordered with it. A consumer counts them
        // as delivered (the device's clock went on) and treats the next frames as a break.
        std::function<void(int count, double now)> lost;
    };
    virtual ~Backend() = default;
    virtual DeviceDescription describe() const = 0;
    // Runs its own thread(s). Callback threads: captured() calls never overlap one another, nor wantPlayback() or
    // lost(); connection() may come from another thread than captured(). After connection(false), no captured() starts until
    // connection(true) has been called; one already running may still finish (a consumer such as DeviceEngine must
    // not let it undo what connection(false) did).
    virtual bool start(Callbacks, std::string &why) = 0;
    // Idempotent. When it returns, no callback is running and none will be called again.
    virtual void stop() = 0;
    // One line about the transport for the worker's periodic log, covering the time since the previous call; empty:
    // nothing to say. Any thread but a real-time one (it may allocate).
    virtual std::string diagnostics() { return {}; }
};

}  // namespace bridge
