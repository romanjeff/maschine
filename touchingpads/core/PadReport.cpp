#include "core/PadReport.h"

namespace touchingpads {

// Report ID, then events of 3 bytes: pad, type << 4 | value bits 11..8, value bits 7..0. Zeros end the list.
int parsePadReport(const uint8_t *data, int length, int64_t ns, std::span<PadEvent, kMaxPadEvents> out)
{
    if (length < 1 || data[0] != kPadReportId)
        return 0;
    int count = 0;
    for (int i = 1; i + 2 < length && count < kMaxPadEvents; i += 3) {
        const uint8_t pad = data[i], high = data[i + 1], low = data[i + 2];
        if (!pad && !high && !low)
            break;
        if (pad < 16)
            out[count++] = {ns, pad, static_cast<uint8_t>(high >> 4), static_cast<uint16_t>((high & 15) << 8 | low)};
    }
    return count;
}

} // namespace touchingpads
