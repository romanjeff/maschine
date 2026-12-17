#include "core/PadReport.h"
#include "tests/Check.h"

#include <array>
#include <vector>

using namespace touchingpads;

namespace {

std::array<PadEvent, kMaxPadEvents> out;

// A copy on the heap with the exact size, so that the address sanitizer sees any read past the end.
int parse(const std::vector<uint8_t> &bytes) { return parsePadReport(bytes.data(), static_cast<int>(bytes.size()), 77, out); }

bool is(const PadEvent &e, int pad, int type, int value)
{
    return e.ns == 77 && e.pad == pad && e.type == type && e.value == value;
}

} // namespace

int main()
{
    CHECK(parse({0x02, 0x05, 0x41, 0x23, 0x09, 0x4F, 0xFF, 0, 0, 0, 0x07, 0x40, 0x01}) == 2);  // zeros end the list
    CHECK(is(out[0], 5, 4, 291) && is(out[1], 9, 4, 4095));

    std::vector<uint8_t> full{0x02};
    for (int i = 0; i < 21; ++i)
        full.insert(full.end(), {static_cast<uint8_t>(i % 16), 0x17, 0x77});
    CHECK(full.size() == 64 && parse(full) == 21);
    CHECK(is(out[0], 0, 1, 1911) && is(out[20], 4, 1, 1911));
    full.insert(full.end(), {1, 0x41, 0});
    CHECK(parse(full) == 21);  // never more than fit

    CHECK(parse({0x01, 0x05, 0x41, 0x23}) == 0);  // buttons and knobs
    CHECK(parse({0x02, 0x05}) == 0);
    CHECK(parse({}) == 0);
    CHECK(parse({0x02, 0x05, 0x41, 0x23, 0x09, 0x4F}) == 1);  // cut off in the second event
    CHECK(parse({0x02, 16, 0x41, 0, 0xFF, 0x41, 0, 15, 0x20, 0}) == 1);  // no such pads
    CHECK(is(out[0], 15, 2, 0));
    CHECK(parse({0x02, 0, 0x30, 0}) == 1 && is(out[0], 0, 3, 0));  // pad 0 is not the end of the list

    printf("padreport_test: %d failed\n", checkFailures);
    return checkExit();
}
