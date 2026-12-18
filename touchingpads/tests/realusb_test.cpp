// PadSource with the libusb of the Maschine+ itself. That file is NI's and not in the repository, so the
// test is skipped where it is missing.
#include "io/PadSource.h"
#include "tests/Check.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <link.h>
#include <string>
#include <unistd.h>

using namespace touchingpads;

namespace {

constexpr const char *kLibusb = "/root/maschine-img/rootfs/lib/libusb-1.0.so.0.2.0";
constexpr const char *kLibudev = "/root/maschine-img/rootfs/lib/libudev.so.1";  // which libusb needs
constexpr uintptr_t kIoctlPointer = 0x1bd08;  // where objdump -R shows it in that file

std::string protectionOf(const void *p)
{
    FILE *maps = fopen("/proc/self/maps", "r");
    if (!maps)
        return "";
    char line[512];
    std::string result;
    while (fgets(line, sizeof(line), maps)) {
        unsigned long from = 0, to = 0;
        char mode[5] = {};
        if (sscanf(line, "%lx-%lx %4s", &from, &to, mode) == 3 && reinterpret_cast<uintptr_t>(p) >= from
            && reinterpret_cast<uintptr_t>(p) < to)
            result = mode;
    }
    fclose(maps);
    return result;
}

} // namespace

int main()
{
    if (access(kLibusb, R_OK) != 0 || access(kLibudev, R_OK) != 0) {
        printf("realusb_test: SKIPPED, the device's own libusb is not on this PC (%s)\n", kLibusb);
        return 0;
    }
    void *udev = dlopen(kLibudev, RTLD_NOW);
    void *libusb = udev ? dlopen(kLibusb, RTLD_NOW) : nullptr;
    if (!libusb) { printf("%s\n", dlerror()); return 2; }
    link_map *map = nullptr;
    dlinfo(libusb, RTLD_DI_LINKMAP, &map);
    void *const *slot = reinterpret_cast<void *const *>(map->l_addr + kIoctlPointer);
    const auto pointer = [&] { return __atomic_load_n(slot, __ATOMIC_ACQUIRE); };

    void *const before = pointer();
    const std::string protection = protectionOf(slot);
    CHECK(before == dlsym(RTLD_DEFAULT, "ioctl"));
    CHECK(protection == "r--p");

    for (int round = 0; round < 2; ++round) {
        PadSource source;
        std::string why;
        CHECK(source.start(why));
        if (!why.empty())
            printf("  %s\n", why.c_str());
        CHECK(pointer() != before);
        CHECK(protectionOf(slot) == protection);

        void *context = nullptr;  // libusb works through the hook
        CHECK(reinterpret_cast<int (*)(void **)>(dlsym(libusb, "libusb_init"))(&context) == 0);
        reinterpret_cast<void (*)(void *)>(dlsym(libusb, "libusb_exit"))(context);

        source.stop();
        CHECK(pointer() == before);
        CHECK(protectionOf(slot) == protection);
    }
    printf("realusb_test: %d failed\n", checkFailures);
    return checkExit();
}
