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
    };
    virtual ~Backend() = default;
    virtual DeviceDescription describe() const = 0;
    virtual bool start(Callbacks, std::string &why) = 0;  // runs its own thread(s)
    // Idempotent. When it returns, no callback is running and none will be called again.
    virtual void stop() = 0;
};

}  // namespace bridge
