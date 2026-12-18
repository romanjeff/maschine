// Pad pressure to 0-127, by curve and start.
#include "core/Curve.h"
#include "tests/Check.h"

#include <array>

using namespace touchingpads;

int main()
{
    constexpr std::array half{96, 87, 76, 64, 51, 36, 22};  // Soft 3 to Hard 3
    for (int curve = 0; curve < 7; ++curve) {
        CHECK(applyCurve(curve, 0.0, 2048) == half[static_cast<size_t>(curve)]);
        for (const double start : {0.0, 0.05, 0.5}) {
            CHECK(applyCurve(curve, start, 0) == 0);
            CHECK(applyCurve(curve, start, 4095) == 127);
            int before = 0;
            for (int raw = 0; raw <= 4095; ++raw) {
                const int value = applyCurve(curve, start, raw);
                CHECK(value >= before && value <= 127);
                before = value;
            }
        }
    }
    CHECK(applyCurve(3, 0.05, 200) == 0);
    CHECK(applyCurve(3, 0.5, 3071) == 63);  // the range above the start is stretched
    CHECK(applyCurve(3, 1.0, 4095) == 0);   // nothing is above such a start

    // Out of range: as the nearest one.
    CHECK(applyCurve(-1, 0.0, 2048) == 96 && applyCurve(7, 0.0, 2048) == 22);
    CHECK(applyCurve(3, 0.0, -5) == 0 && applyCurve(3, 0.0, 65535) == 127);

    printf("curve_test: %d failed\n", checkFailures);
    return checkExit();
}
