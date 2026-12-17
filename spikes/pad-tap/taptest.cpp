// THROWAWAY. Plays Maschine, libusb's caller and the kernel: loads the real PadTap.so, answers the fake
// libusb's ioctl, hooks and unhooks while USB threads run, unloads the plug-in, and checks the log.
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <asm/ioctl.h>
#include <linux/usbdevice_fs.h>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;
extern "C" int fake_reap(usbdevfs_urb **urb);

static thread_local usbdevfs_urb *nextUrb = nullptr;
extern "C" __attribute__((visibility("default"))) int ioctl(int, unsigned long request, ...)
{
    va_list args;
    va_start(args, request);
    void *p = va_arg(args, void *);
    va_end(args);
    if (request == USBDEVFS_REAPURBNDELAY) {
        if (!nextUrb) { errno = EAGAIN; return -1; }
        *static_cast<usbdevfs_urb **>(p) = nextUrb;
        nextUrb = nullptr;
        return 0;
    }
    errno = ENOTTY;
    return -1;
}

static int failures = 0;
static void check(bool ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); failures += !ok; }
static void ms(int n) { std::this_thread::sleep_for(std::chrono::milliseconds(n)); }

static bool reap(std::vector<uint8_t> bytes, int endpoint = 0x84, int status = 0)
{
    usbdevfs_urb urb{};
    urb.endpoint = static_cast<unsigned char>(endpoint);
    urb.status = status;
    urb.buffer = bytes.data();
    urb.actual_length = static_cast<int>(bytes.size());
    nextUrb = &urb;
    usbdevfs_urb *got = nullptr;
    const int r = fake_reap(&got);
    return r == 0 && got == &urb;
}

static std::string logs(const char *dir)
{
    std::stringstream s;
    for (auto &f : std::filesystem::directory_iterator(dir)) s << std::ifstream(f.path()).rdbuf();
    return s.str();
}
static int count(const std::string &s, const char *what)
{
    int n = 0;
    for (size_t p = 0; (p = s.find(what, p)) != std::string::npos; ++p) ++n;
    return n;
}

int main(int, char **argv)
{
    const char *dir = getenv("PADTAP_LOG_DIR");
    void *lib = dlopen(argv[1], RTLD_NOW);
    if (!lib) { printf("%s\n", dlerror()); return 2; }
    reinterpret_cast<bool (*)(void *)>(dlsym(lib, "ModuleEntry"))(lib);
    auto *factory = reinterpret_cast<IPluginFactory *(*)()>(dlsym(lib, "GetPluginFactory"))();
    PClassInfo info{};
    factory->getClassInfo(0, &info);
    HostApplication host;
    auto make = [&] {
        IComponent *c = nullptr;
        factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void **>(&c));
        c->initialize(&host);
        return c;
    };
    IComponent *a = make(), *b = make();

    const std::vector<uint8_t> pads{0x02, 5, 0x41, 0x23, 9, 0x4f, 0xff, 0, 0, 0, 7, 0x40, 1};
    check(reap(pads), "before hooking: the call works");
    a->setActive(true);
    ms(100);
    check(reap(pads), "hooked: libusb still gets its transfer");
    usbdevfs_urb *none = nullptr;
    errno = 0;
    check(fake_reap(&none) == -1 && errno == EAGAIN, "hooked: errors and errno pass through");
    reap({0x01, 5, 0x41, 0x23});         // buttons and knobs: counted, not logged
    reap(pads, 0x81);                    // another endpoint
    reap(pads, 0x84, -2);                // a cancelled transfer
    reap({});                            // empty
    reap({0x02, 3});                     // too short for an event
    std::vector<uint8_t> full{0x02};
    for (int i = 0; i < 21; ++i) { full.push_back(uint8_t(i % 16)); full.push_back(0x47); full.push_back(0x77); }
    check(reap(full), "a full 64-byte report");

    IAudioProcessor *proc = nullptr;
    a->queryInterface(IAudioProcessor::iid, reinterpret_cast<void **>(&proc));
    EventList in;
    Event on{};
    on.type = Event::kNoteOnEvent; on.sampleOffset = 17; on.noteOn.pitch = 60; on.noteOn.velocity = 0.5f;
    in.addEvent(on);
    ProcessData data{};
    data.symbolicSampleSize = kSample32; data.numSamples = 128; data.inputEvents = &in;
    proc->process(data);
    proc->release();

    b->setActive(true);
    a->setActive(false);
    ms(60);
    reap({0x02, 12, 0x41, 0x00});
    b->setActive(false);
    reap({0x02, 13, 0x41, 0x00});        // after unhooking: must not appear
    std::string log = logs(dir);
    check(count(log, "# hooked") == 1 && count(log, "# unhooked") == 1, "two instances share one hook");
    check(count(log, ",pad,5,4,291\n") == 1 && count(log, ",pad,9,4,4095\n") == 1, "values decoded");
    check(count(log, ",pad,7,4,1\n") == 0, "a zero event ends the list");
    check(count(log, ",4,1911\n") == 21, "all 21 events of a full report");
    check(count(log, ",note_on,60,17,0.5000") == 1, "notes are in the same log");
    check(count(log, ",pad,12,4,256\n") == 1 && count(log, ",pad,13,4,256\n") == 0, "stops with the last instance");
    check(count(log, ",pad,3,") == 0 || count(log, ",pad,3,4,1911") == 2, "short report ignored");

    // Two USB threads run flat out while the plug-in is switched on and off.
    std::atomic<bool> go{true};
    std::atomic<long> good{0}, bad{0};
    auto usb = [&] { while (go) { ++(reap({0x02, 1, 0x41, 0x00}) ? good : bad); std::this_thread::sleep_for(std::chrono::microseconds(20)); } };
    std::thread t1(usb), t2(usb);
    for (int i = 0; i < 40; ++i) { a->setActive(true); ms(i % 7 * 5); a->setActive(false); }
    a->setActive(true);
    ms(50);
    a->terminate(); a->release();        // removed while still active
    b->terminate(); b->release();
    factory->release();
    reinterpret_cast<bool (*)()>(dlsym(lib, "ModuleExit"))();
    dlclose(lib);
    ms(100);
    go = false;
    t1.join(); t2.join();
    printf("      %ld transfers under load\n", good.load());
    check(bad == 0 && good > 1000, "no transfer lost while switching and unloading");
    log = logs(dir);
    check(count(log, "# hooked") == count(log, "# unhooked"), "every hook was taken back");
    check(count(log, "NOT hooked") == 0 && count(log, "could not") == 0, "no hook problems");
    printf("%d failures\n", failures);
    return failures != 0;
}
