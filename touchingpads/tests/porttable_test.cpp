// Ports keep their number by name, whatever ALSA address they come back with.
#include "io/FindMaschine.h"
#include "io/PortTable.h"
#include "tests/Check.h"

#include <thread>

using namespace touchingpads;

/// Whose ports count as Maschine's.
static void whichIsMaschine()
{
    const auto all = [](bool ours) {
        return std::vector<ProgramPort>{{{128, 0}, "Maschine", false}, {{129, 0}, "Other", ours}, {{129, 1}, "Other", ours}};
    };
    using Ports = std::vector<PortAddress>;
    CHECK(findMaschine(all(true), "Maschine") == (MaschinePorts{Ports{{129, 0}, {129, 1}}, "Other", true}));
    CHECK(findMaschine(all(false), "Maschine") == (MaschinePorts{Ports{{128, 0}}, "Maschine", false}));
    CHECK(findMaschine(all(false), "Nobody") == MaschinePorts{});

    int other = 0;
    std::thread([&] {
        other = gettid();
        CHECK(other != getpid() && isOurThread(other) && isOurThread(getpid()));
    }).join();
    CHECK(!isOurThread(getppid()) && !isOurThread(0) && !isOurThread(-1));
}

int main()
{
    whichIsMaschine();
    PortTable t;
    CHECK(t.byName("DIN") == -1 && t.name(0).empty() && !t.address(0) && !t.address(-1));
    CHECK(t.update({{{16, 0}, "DIN"}, {{20, 0}, "Peak"}}).size() == 2);
    const int din = t.byName("DIN"), peak = t.byName("Peak");
    CHECK(din >= 0 && peak >= 0 && din != peak);
    CHECK(t.byAddress({20, 0}) == peak && t.byAddress({20, 1}) == -1);
    CHECK(t.update({{{16, 0}, "DIN"}, {{20, 0}, "Peak"}}).empty());

    const auto gone = t.update({{{16, 0}, "DIN"}});
    CHECK(gone.size() == 1 && gone[0].port == peak && !gone[0].present);
    CHECK(t.byName("Peak") == -1 && !t.address(peak) && t.byAddress({20, 0}) == -1);
    CHECK(t.name(peak) == "Peak");  // still known, for the screen

    // Another device takes the old address before Peak returns.
    t.update({{{16, 0}, "DIN"}, {{20, 0}, "Typhon"}});
    CHECK(t.byName("Typhon") != peak && t.byAddress({20, 0}) == t.byName("Typhon"));
    const auto back = t.update({{{16, 0}, "DIN"}, {{20, 0}, "Typhon"}, {{24, 0}, "Peak"}});
    CHECK(back.size() == 1 && back[0].port == peak && back[0].present);
    CHECK(t.byName("Peak") == peak && t.address(peak) && t.address(peak)->client == 24);

    // A replug that happens between two looks.
    t.update({{{16, 0}, "DIN"}, {{28, 0}, "Peak"}});
    CHECK(t.byName("Peak") == peak && t.address(peak)->client == 28);

    // Two devices with one name are two ports.
    t.update({{{16, 0}, "DIN"}, {{28, 0}, "Peak"}, {{29, 0}, "Peak"}});
    const int second = t.byName("Peak #2");
    CHECK(second >= 0 && second != peak && t.byAddress({29, 0}) == second && t.byAddress({28, 0}) == peak);

    t.update({});
    CHECK(t.byName("DIN") == -1);
    printf("porttable_test: %d failed\n", checkFailures);
    return checkExit();
}
