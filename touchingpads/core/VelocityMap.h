// How hard a pad was hit decides the velocity of its note. The map knows the velocity to expect for a
// press, so that a note can be matched to one of several presses.
#pragma once

#include <vector>

namespace touchingpads {

/// Starts with the function measured on Maschine 3.7.3. The user can choose another one in Maschine's
/// settings; the map then notices that it is wrong and learns the new one from single presses.
class VelocityMap {
public:
    static constexpr int kTolerance = 4;  // a velocity this far off still agrees

    VelocityMap();
    double expected(int pressValue) const;  // linear between points
    void learn(int pressValue, int velocity);
    /// False after 3 misses in a row of more than kTolerance; true again after 8 learned points in a row agree.
    bool trusted() const { return trusted_; }
    /// All that was learned has about the same velocity, as with Fixed Velocity. Measured points that are left
    /// where nobody has played since do not count.
    bool flat() const;

private:
    struct Point {
        int press, velocity;
        bool learned = false;
    };
    void insert(Point point);

    std::vector<Point> points_;  // both rise
    std::vector<Point> misses_;  // while trusted: the last ones in a row
    bool trusted_ = true;
    int agreed_ = 0;  // while not trusted: in a row
};

} // namespace touchingpads
