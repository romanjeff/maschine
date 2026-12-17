// PadSource with a fake libusb and a fake kernel: what it reads, when it refuses, and that libusb never notices.
#include "io/PadSource.h"
#include "tests/Check.h"
#include "tests/FakeKernel.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <link.h>
#include <string>
#include <sys/mman.h>
#include <thread>
#include <vector>

using namespace touchingpads;

namespace {

const std::vector<uint8_t> kPads{0x02, 5, 0x41, 0x23, 9, 0x4F, 0xFF, 0, 0, 0, 7, 0x40, 1};

std::vector<PadEvent> popAll(PadSource &source)
{
    std::vector<PadEvent> all;
    for (PadEvent e; source.pop(e);)
        all.push_back(e);
    return all;
}

bool refuses(const char *reason)
{
    PadSource source;
    std::string why;
    const bool refused = !source.start(why) && !source.hooked() && why.find(reason) != std::string::npos;
    if (!refused)
        printf("  expected '%s', got '%s'\n", reason, why.c_str());
    return refused;
}

void refusesUnknownLibusb()
{
    CHECK(refuses("not loaded"));

    void *strange = dlopen(FAKEUSB_WITHOUT_IOCTL, RTLD_NOW);
    CHECK(strange);
    CHECK(refuses("0 ioctl pointers"));

    // A second one is in the way even if it has no such pointer: it shows that this is not the setup we know.
    void *known = dlopen(FAKEUSB, RTLD_NOW);
    CHECK(known && known != strange);
    CHECK(refuses("2 libusbs"));
    dlclose(known);
    dlclose(strange);

    // Two copies of libusb: which one reads the panel?
    char dir[] = "/tmp/tp-usb-XXXXXX";
    CHECK(mkdtemp(dir));
    const std::string copy = std::string(dir) + "/libusb-1.0.so.0";
    std::filesystem::copy_file(FAKEUSB, copy);
    void *first = dlopen(FAKEUSB, RTLD_NOW), *second = dlopen(copy.c_str(), RTLD_NOW);
    CHECK(first && second && first != second);
    CHECK(refuses("2 libusbs"));
    dlclose(second);
    dlclose(first);
    std::filesystem::remove_all(dir);
    CHECK(refuses("not loaded"));
}

void readsPads()
{
    PadSource source;
    std::string why;
    CHECK(fake::reap(kPads));  // before start: not seen
    const int64_t before = nowNs();
    CHECK(source.start(why));
    CHECK(why.empty() && source.hooked());
    CHECK(source.start(why));  // already on

    CHECK(fake::reap(kPads));
    CHECK(fake::reapNothing());
    std::vector<PadEvent> got = popAll(source);
    CHECK(got.size() == 2);
    if (got.size() == 2) {
        CHECK(got[0].pad == 5 && got[0].type == 4 && got[0].value == 291);
        CHECK(got[1].pad == 9 && got[1].type == 4 && got[1].value == 4095);
        CHECK(got[0].ns >= before && got[0].ns <= nowNs() && got[1].ns == got[0].ns);
    }
    CHECK(fake::reap(kPads, 0x84, 0, USBDEVFS_REAPURB));  // the call that waits
    CHECK(popAll(source).size() == 2);

    CHECK(fake::reap({0x01, 5, 0x41, 0x23}));  // buttons and knobs
    CHECK(fake::reap(kPads, 0x81));            // another endpoint
    CHECK(fake::reap(kPads, 0x84, -2));        // a cancelled transfer
    CHECK(fake::reap({}));
    CHECK(fake::reap({0x02, 3}));              // too short for an event
    CHECK(popAll(source).empty());

    std::vector<uint8_t> full{0x02};
    for (int i = 0; i < 21; ++i)
        full.insert(full.end(), {static_cast<uint8_t>(i % 16), 0x47, 0x77});
    CHECK(fake::reap(full));
    full.resize(512, 0x11);                    // longer than any report: cut, not overrun
    CHECK(fake::reap(full));
    got = popAll(source);
    CHECK(got.size() == 42);
    for (size_t i = 0; i < got.size(); ++i)
        CHECK(got[i].pad == i % 21 % 16 && got[i].value == 1911);

    CHECK(fake::reap(kPads));
    source.stop();
    CHECK(!source.hooked());
    CHECK(fake::reap(kPads));                  // after stop: not seen
    CHECK(popAll(source).size() == 2);
    source.stop();
}

void fullQueue()
{
    PadSource source;
    std::string why;
    CHECK(source.start(why));
    constexpr int kReports = 5000;
    for (int i = 0; i < kReports; ++i)
        CHECK(fake::reap({0x02, static_cast<uint8_t>(i % 16), 0x41, 0}));
    const uint32_t dropped = source.dropped();
    CHECK(dropped > 0 && dropped < kReports);
    CHECK(popAll(source).size() == kReports - dropped);
    CHECK(fake::reap(kPads));
    CHECK(popAll(source).size() == 2 && source.dropped() == dropped);

    // What nobody popped does not turn up in the next run.
    CHECK(fake::reap(kPads));
    source.stop();
    CHECK(source.start(why));
    CHECK(source.dropped() == 0 && popAll(source).empty());
    source.stop();
}

int (*strangersNext)(int, unsigned long, void *) = nullptr;
int strangersIoctl(int fd, unsigned long request, void *arg) { return strangersNext(fd, request, arg); }

/// Another program part hooks the same pointer, before us or after us.
void someoneElseHooks(void *libusb)
{
    // The pointer lies behind the dynamic section, in the same page or so. Make it writable for the test.
    link_map *map = nullptr;
    dlinfo(libusb, RTLD_DI_LINKMAP, &map);
    void **slot = reinterpret_cast<void **>(map->l_ld);
    void *const normal = dlsym(RTLD_DEFAULT, "ioctl");
    for (int i = 0; i < 200 && *slot != normal; ++i)
        ++slot;
    CHECK(*slot == normal);
    if (*slot != normal)
        return;
    CHECK(mprotect(reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(slot) & ~uintptr_t{4095}), 4096, PROT_READ | PROT_WRITE) == 0);
    const auto strangerHooks = [&] {
        strangersNext = reinterpret_cast<int (*)(int, unsigned long, void *)>(*slot);
        __atomic_store_n(slot, reinterpret_cast<void *>(&strangersIoctl), __ATOMIC_RELEASE);
    };
    const auto strangerLeaves = [&] { __atomic_store_n(slot, reinterpret_cast<void *>(strangersNext), __ATOMIC_RELEASE); };

    strangerHooks();
    CHECK(refuses("does not lead to the normal ioctl"));
    CHECK(fake::reap(kPads));
    strangerLeaves();

    PadSource source;
    std::string why;
    CHECK(source.start(why));
    void *const ours = *slot;
    strangerHooks();
    source.stop();
    CHECK(source.hooked() && *slot == reinterpret_cast<void *>(&strangersIoctl));  // not torn out of the chain
    CHECK(fake::reap(kPads) && popAll(source).empty());                            // only passes calls on
    strangerLeaves();
    CHECK(*slot == ours && source.start(why));  // our own hook, left behind: used again
    CHECK(fake::reap(kPads) && popAll(source).size() == 2);
    source.stop();
    CHECK(!source.hooked() && *slot == normal);
    CHECK(fake::reap(kPads));
}

/// The page with libusb's pointer cannot be made read-only again: everything works, but it is reported.
void protectionNotRestored()
{
    PadSource source;
    std::string why;
    CHECK(source.start(why) && !source.leftWritable());
    source.stop();
    CHECK(!source.leftWritable());

    fake::refuseReadOnly = true;
    CHECK(source.start(why) && source.hooked() && source.leftWritable());
    CHECK(fake::reap(kPads) && popAll(source).size() == 2);
    fake::refuseReadOnly = false;
    source.stop();
    CHECK(!source.hooked() && !source.leftWritable());  // stop has put it right

    CHECK(source.start(why) && !source.leftWritable());
    fake::refuseReadOnly = true;
    source.stop();
    CHECK(!source.hooked() && source.leftWritable());
    fake::refuseReadOnly = false;
}

/// Two USB threads run flat out while the source is switched on and off.
void switchesUnderLoad()
{
    fake::Load load({0x02, 1, 0x41, 0x00});
    size_t seen = 0;
    for (int i = 0; i < 40; ++i) {
        PadSource source;
        std::string why;
        CHECK(source.start(why));
        for (int wait = 0; wait <= i % 7 * 5; ++wait) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            for (const PadEvent &e : popAll(source)) {
                CHECK(e.pad == 1 && e.type == 4 && e.value == 256);
                ++seen;
            }
        }
        source.stop();
        CHECK(!source.hooked());
    }
    load.stop();
    printf("  %ld transfers under load, %zu pad events seen\n", load.good(), seen);
    CHECK(load.bad() == 0 && load.good() > 1000 && seen > 500);
}

} // namespace

int main()
{
    refusesUnknownLibusb();
    void *libusb = fake::loadLibusb(FAKEUSB);
    if (!libusb) { printf("%s\n", dlerror()); return 2; }
    readsPads();
    fullQueue();
    protectionNotRestored();
    someoneElseHooks(libusb);
    switchesUnderLoad();

    // While it is on, libusb cannot be unloaded under it; afterwards it can.
    {
        PadSource source;
        std::string why;
        CHECK(source.start(why));
        dlclose(libusb);
        CHECK(fake::reap(kPads) && popAll(source).size() == 2);
    }
    CHECK(refuses("not loaded"));

    printf("padsource_test: %d failed\n", checkFailures);
    return checkExit();
}
