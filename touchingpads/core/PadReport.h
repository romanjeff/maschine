// Decodes the pad reports that the Maschine+'s panel sends over USB.
#pragma once

#include "core/Events.h"

#include <cstdint>
#include <span>

namespace touchingpads {

inline constexpr uint8_t kPadReportId = 0x02;
inline constexpr int kMaxPadReport = 64;   // bytes
inline constexpr int kMaxPadEvents = 21;   // in one report

/// Returns how many events the report holds; 0 if it is not a pad report. All get the time ns.
int parsePadReport(const uint8_t *data, int length, int64_t ns, std::span<PadEvent, kMaxPadEvents> out);

} // namespace touchingpads
