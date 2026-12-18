#include "core/PressMatcher.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numeric>

namespace touchingpads {

namespace {

constexpr double kTie = 1;    // expected velocities this close are as good as equal
constexpr double kExact = 1;  // what rounding and the map's own error make of an equal one

} // namespace

void PressMatcher::press(const PadEvent &event) { presses_[event.pad] = {true, event.ns, event.value, 0}; }

void PressMatcher::advance(int64_t ns)
{
    for (Press &p : presses_)
        if (p.waiting && ns - p.ns > kWindowNs) {
            p.waiting = false;
            if (p.misfit)
                velocities_.learn(p.value, p.misfit);
        }
}

std::vector<int> PressMatcher::match(const std::vector<uint8_t> &pitches, int velocity)
{
    std::vector<int> fitting, equal;  // equal: all made this velocity
    for (int p = 0; p < kPads; ++p)
        if (presses_[p].waiting && fits(presses_[p].value, velocity)) {
            fitting.push_back(p);
            if (!velocities_.trusted() || matches(presses_[p].value, velocity))
                equal.push_back(p);
        }
    if (fitting.empty())
        return {};
    std::vector<int> result(pitches.size());
    if (equal.size() >= 2 && equal.size() == pitches.size()) {
        std::sort(equal.begin(), equal.end(), lower);
        std::vector<size_t> rising(pitches.size());
        std::iota(rising.begin(), rising.end(), size_t{0});
        std::stable_sort(rising.begin(), rising.end(), [&](size_t a, size_t b) { return pitches[a] < pitches[b]; });
        for (size_t i = 0; i < rising.size(); ++i) {
            result[rising[i]] = equal[i];
            presses_[equal[i]].waiting = false;
        }
        return result;
    }
    const auto distance = [&](int p) {
        return velocities_.trusted() ? std::abs(velocities_.expected(presses_[p].value) - velocity) : 0;
    };
    double nearest = distance(fitting[0]);
    for (const int p : fitting)
        nearest = std::min(nearest, distance(p));
    int best = -1;
    for (const int p : fitting)
        if (distance(p) <= nearest + kTie && (best < 0 || presses_[p].ns < presses_[best].ns))
            best = p;
    if (onlyWaiting() == best)
        velocities_.learn(presses_[best].value, velocity);
    presses_[best].waiting = false;
    std::fill(result.begin(), result.end(), best);
    return result;
}

int PressMatcher::onlyWaiting() const
{
    int only = -1;
    for (int p = 0; p < kPads; ++p)
        if (presses_[p].waiting) {
            if (only >= 0)
                return -1;
            only = p;
        }
    return only;
}

void PressMatcher::misfit(int pad, int velocity)
{
    if (!presses_[pad].misfit)
        presses_[pad].misfit = velocity;
}

bool PressMatcher::fits(int value, int velocity) const
{
    return !velocities_.trusted() || std::abs(velocities_.expected(value) - velocity) <= VelocityMap::kTolerance;
}

bool PressMatcher::matches(int value, int velocity) const
{
    return velocities_.trusted() && std::abs(velocities_.expected(value) - velocity) <= kExact;
}

} // namespace touchingpads
