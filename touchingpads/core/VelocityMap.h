// How hard a pad was hit decides the velocity of its note. The map knows the velocity to expect for a
// press, so that a note can be matched to one of several presses.
#pragma once

#include <vector>

namespace touchingpads {

/// Starts with the function measured on Maschine 3.7.3. The user can choose another one in Maschine's
/// settings; the map then notices that it is wrong and learns the new one from single presses.
///
/// Trust is lost after 3 misses in a row of more than kTolerance. The map is then set aside and a new one
/// started from these misses. Trust returns when
/// - 3 presses in a row are within 1 of the map set aside: a false alarm, and it is taken back as it was; or
/// - 16 presses in a row agree with the new map: the old one is dropped.
class VelocityMap {
public:
    static constexpr int kTolerance = 4;  // a velocity this far off still agrees

    VelocityMap();
    double expected(int pressValue) const { return map_.expected(pressValue); }
    void learn(int pressValue, int velocity);
    bool trusted() const { return trusted_; }
    /// All presses that agreed had about the same velocity, as with Fixed Velocity. The points do not tell: one
    /// may be left from a press before the setting changed, where nobody has played since.
    bool flat() const { return map_.highest - map_.lowest <= kTolerance; }

private:
    struct Point {
        int press, velocity;
    };
    struct Map {
        std::vector<Point> points;      // both rise; none only in an unused map
        int lowest = 127, highest = 0;  // velocities that agreed; of the latest ones in a row while not trusted

        double expected(int pressValue) const;  // linear between points
        void insert(Point point);
        void agreed(int velocity);
    };

    Map map_;
    bool trusted_ = true;
    std::vector<Point> misses_;  // while trusted: the last ones in a row

    // While not trusted:
    Map previous_;
    int agreed_ = 0, agreedWithPrevious_ = 0;  // in a row
};

} // namespace touchingpads
