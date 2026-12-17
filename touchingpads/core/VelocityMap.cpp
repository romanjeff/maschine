#include "core/VelocityMap.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <utility>

namespace touchingpads {

namespace {

constexpr size_t kMissesToDoubt = 3;
constexpr int kAgreedToTrust = 16;
constexpr int kAgreedToRestore = 3;

} // namespace

// Measured on Maschine 3.7.3 with the velocity setting of the recordings in tests/data.
VelocityMap::VelocityMap()
    : map_{{{3, 5},     {8, 9},     {16, 13},   {25, 16},   {39, 20},    {64, 26},    {87, 30},    {119, 35},
              {164, 41},  {214, 47},  {258, 51},  {307, 56},  {357, 60},   {455, 67},   {538, 72},   {651, 78},
              {768, 84},  {864, 88},  {959, 91},  {1172, 98}, {1498, 106}, {1858, 113}, {2766, 123}, {4095, 127}}, 5, 127}
{
}

double VelocityMap::Map::expected(int pressValue) const
{
    const auto above = std::find_if(points.begin(), points.end(), [&](const Point &p) { return p.press >= pressValue; });
    if (above == points.end())
        return points.back().velocity;
    if (above == points.begin() || above->press == pressValue)
        return above->velocity;
    const Point &a = *(above - 1), &b = *above;
    return a.velocity + static_cast<double>(b.velocity - a.velocity) * (pressValue - a.press) / (b.press - a.press);
}

void VelocityMap::learn(int pressValue, int velocity)
{
    const bool agrees = std::abs(expected(pressValue) - velocity) <= kTolerance;
    if (trusted_) {
        if (agrees) {
            misses_.clear();
            map_.agreed(velocity);
            return;
        }
        misses_.push_back({pressValue, velocity});
        if (misses_.size() < kMissesToDoubt)
            return;
        previous_ = std::exchange(map_, {});
        for (const Point &miss : misses_)
            map_.insert(miss);
        misses_.clear();
        trusted_ = false;
        agreed_ = agreedWithPrevious_ = 0;
        return;
    }
    agreedWithPrevious_ = std::abs(previous_.expected(pressValue) - velocity) <= 1 ? agreedWithPrevious_ + 1 : 0;
    if (agreedWithPrevious_ >= kAgreedToRestore) {
        map_ = std::exchange(previous_, {});
        trusted_ = true;
        return;
    }
    if (!agrees) {
        map_.insert({pressValue, velocity});
        map_.lowest = 127;
        map_.highest = 0;
        agreed_ = 0;
        return;
    }
    map_.agreed(velocity);
    if (++agreed_ >= kAgreedToTrust) {
        previous_ = {};
        trusted_ = true;
    }
}

void VelocityMap::Map::agreed(int velocity)
{
    lowest = std::min(lowest, velocity);
    highest = std::max(highest, velocity);
}

/// What contradicts the new point goes: a softer press with a higher velocity, or the other way round.
void VelocityMap::Map::insert(Point point)
{
    std::erase_if(points, [&](const Point &p) {
        return p.press == point.press || (p.press < point.press ? p.velocity > point.velocity : p.velocity < point.velocity);
    });
    points.insert(std::find_if(points.begin(), points.end(), [&](const Point &p) { return p.press > point.press; }), point);
}

} // namespace touchingpads
