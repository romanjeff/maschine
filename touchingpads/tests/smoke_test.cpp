// Proves that the test runner builds, runs and reports.
#include "core/Events.h"
#include "tests/Check.h"

using namespace touchingpads;

int main()
{
    Destination none;
    CHECK(!none.known());
    Destination d;
    d.port = 0;
    d.channel = 9;
    CHECK(d.known());
    CHECK(sizeof(MidiMsg) == 8);
    printf("smoke_test: %d failed\n", checkFailures);
    return checkFailures;
}
