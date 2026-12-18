#include "core/Dll.h"

#include <cmath>
#include <numbers>

namespace bridge {

void Dll::reset(double now, double period, double bandwidth_hz) {
    time_ = now;
    period_ = period;
    setBandwidth(bandwidth_hz);
}

void Dll::setBandwidth(double bandwidth_hz, bool hold_period) {
    const double w = 2.0 * std::numbers::pi * bandwidth_hz * period_;
    b_ = std::sqrt(2.0) * w;
    c_ = hold_period ? 0.0 : w * w;
}

void Dll::update(double now, double periods) {
    const double predicted = time_ + periods * period_;
    const double e = now - predicted;
    double gb = periods * b_, gc = periods * c_;
    if (gb > 0.5) {   // far outside the use here (see Dll.h); keeps the loop stable instead of oscillating
        gc *= 0.5 / gb;
        gb = 0.5;
    }
    time_ = predicted + gb * e;
    period_ += gc * e;
}

} // namespace bridge
