#include "core/Curve.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace touchingpads {

int applyCurve(int curve, double start, int raw)
{
    // What half the pressure gives. Linear is exactly half.
    static constexpr std::array kHalf{96.0, 87.0, 76.0, 63.5, 51.0, 36.0, 22.0};
    const double pressed = std::clamp(raw, 0, 4095) / 4095.0;
    if (pressed <= start || start >= 1.0)
        return 0;
    const double x = (pressed - start) / (1.0 - start);
    const double power = std::log(kHalf[static_cast<size_t>(std::clamp(curve, 0, 6))] / 127.0) / std::log(0.5);
    return static_cast<int>(std::lround(127.0 * std::pow(x, power)));
}

} // namespace touchingpads
