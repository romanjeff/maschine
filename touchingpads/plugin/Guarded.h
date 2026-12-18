// Keeps exceptions away from the host.
#pragma once

#include "pluginterfaces/base/funknown.h"

namespace touchingpads {

/// Runs the body of a method that Maschine calls. An exception, such as for want of memory, would pass through
/// Maschine's code, which does not expect one, and end it. Here it becomes the method's failure value instead.
template <class Result, class Body>
Result guarded(Result failure, Body body) noexcept
{
    try {
        return body();
    } catch (...) {
        return failure;
    }
}

template <class Body>
Steinberg::tresult guarded(Body body) noexcept
{
    return guarded<Steinberg::tresult>(Steinberg::kResultFalse, body);
}

} // namespace touchingpads
