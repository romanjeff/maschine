// How a line of the log looks: milliseconds since the start, then the text.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace touchingpads {

constexpr size_t kMaxLogText = 200;  // with its end: what is longer is cut
using LogLine = std::array<char, kMaxLogText + 40>;

/// Returns the length, the line end included.
inline size_t formatLogLine(LogLine &line, int64_t nsSinceStart, const char *text)
{
    const int length = snprintf(line.data(), line.size(), "%.3f ms  %s\n", static_cast<double>(nsSinceStart) / 1e6, text);
    return std::min(static_cast<size_t>(std::max(length, 0)), line.size() - 1);
}

} // namespace touchingpads
