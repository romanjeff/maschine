#include "core/VelocityMap.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>

namespace touchingpads {

namespace {

constexpr size_t kMissesToDoubt = 3;
constexpr int kAgreedToTrust = 8;

} // namespace

// Measured on Maschine 3.7.3 with the velocity setting of the recordings in tests/data.
VelocityMap::VelocityMap()
    : points_{{3, 5},     {8, 9},     {16, 13},   {25, 16},   {39, 20},    {64, 26},    {87, 30},    {119, 35},
              {164, 41},  {214, 47},  {258, 51},  {307, 56},  {357, 60},   {455, 67},   {538, 72},   {651, 78},
              {768, 84},  {864, 88},  {959, 91},  {1172, 98}, {1498, 106}, {1858, 113}, {2766, 123}, {4095, 127}}
{
}

double VelocityMap::expected(int pressValue) const
{
    const auto above = std::find_if(points_.begin(), points_.end(), [&](const Point &p) { return p.press >= pressValue; });
    if (above == points_.end())
        return points_.back().velocity;
    if (above == points_.begin() || above->press == pressValue)
        return above->velocity;
    const Point &a = *(above - 1), &b = *above;
    return a.velocity + static_cast<double>(b.velocity - a.velocity) * (pressValue - a.press) / (b.press - a.press);
}

bool VelocityMap::flat() const
{
    int lowest = 128, highest = -1;
    for (const Point &p : points_)
        if (p.learned) {
            lowest = std::min(lowest, p.velocity);
            highest = std::max(highest, p.velocity);
        }
    return highest >= 0 && highest - lowest <= kTolerance;
}

void VelocityMap::learn(int pressValue, int velocity)
{
    const bool agrees = std::abs(expected(pressValue) - velocity) <= kTolerance;
    if (trusted_) {
        if (agrees) {
            misses_.clear();
            return;
        }
        misses_.push_back({pressValue, velocity, true});
        if (misses_.size() < kMissesToDoubt)
            return;
        for (const Point &miss : misses_)
            insert(miss);
        misses_.clear();
        trusted_ = false;
        agreed_ = 0;
    } else if (!agrees) {
        insert({pressValue, velocity, true});
        agreed_ = 0;
    } else if (++agreed_ >= kAgreedToTrust)
        trusted_ = true;
}

/// What contradicts the new point goes: a softer press with a higher velocity, or the other way round.
void VelocityMap::insert(Point point)
{
    std::erase_if(points_, [&](const Point &p) {
        return p.press == point.press || (p.press < point.press ? p.velocity > point.velocity : p.velocity < point.velocity);
    });
    points_.insert(std::find_if(points_.begin(), points_.end(), [&](const Point &p) { return p.press > point.press; }), point);
}

} // namespace touchingpads
