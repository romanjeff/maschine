// The built plug-in in a process with a (fake) libusb: hooks, stays in memory, hooks again, refuses a second copy.
// Usage: hook_test <path to TouchingPads.so>
#include "tests/Check.h"
#include "tests/FakeKernel.h"

#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "pluginterfaces/vst/ivstcomponent.h"

#include <alsa/asoundlib.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

const std::vector<uint8_t> kPads{0x02, 5, 0x41, 0x23, 9, 0x4F, 0xFF};  // two events
constexpr const char *kOn = "pad pressure: on\n", *kOff = "no pad pressure: ";

HostApplication host;

/// One loaded file of the plug-in, with its own log directory.
struct Library {
    std::string path, logs;
    void *handle = nullptr;
    IPluginFactory *factory = nullptr;

    explicit Library(const std::string &file) : path(file)
    {
        char dir[] = "/tmp/tp-hook-XXXXXX";
        CHECK(mkdtemp(dir));
        logs = dir;
    }
    ~Library() { std::filesystem::remove_all(logs); }

    bool load()
    {
        handle = dlopen(path.c_str(), RTLD_NOW);
        if (!handle) {
            printf("%s\n", dlerror());
            return false;
        }
        reinterpret_cast<bool (*)(void *)>(dlsym(handle, "ModuleEntry"))(handle);
        factory = reinterpret_cast<IPluginFactory *(*)()>(dlsym(handle, "GetPluginFactory"))();
        return true;
    }
    void unload()
    {
        factory->release();
        reinterpret_cast<bool (*)()>(dlsym(handle, "ModuleExit"))();
        dlclose(handle);
    }
    bool isLoaded() const
    {
        void *lib = dlopen(path.c_str(), RTLD_NOW | RTLD_NOLOAD);
        if (lib)
            dlclose(lib);
        return lib != nullptr;
    }
    /// An active instance: the first one starts the Hub.
    IComponent *add() const
    {
        setenv("TOUCHINGPADS_LOG_DIR", logs.c_str(), 1);
        PClassInfo info{};
        factory->getClassInfo(0, &info);
        IComponent *c = nullptr;
        CHECK(factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void **>(&c)) == kResultOk);
        c->initialize(&host);
        CHECK(c->setActive(true) == kResultOk);
        return c;
    }
    int count(const std::string &what) const
    {
        std::stringstream all;
        for (const auto &f : std::filesystem::directory_iterator(logs))
            all << std::ifstream(f.path()).rdbuf();
        const std::string text = all.str();
        int n = 0;
        for (size_t p = 0; (p = text.find(what, p)) != std::string::npos; ++p)
            ++n;
        return n;
    }
    bool waitFor(const std::string &what, int times) const
    {
        for (int i = 0; i < 300 && count(what) < times; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return count(what) == times;
    }
};

void remove(IComponent *c)
{
    c->terminate();
    c->release();
}

void silent(const char *, int, const char *, int, const char *, ...) {}

} // namespace

int main(int, char **argv)
{
    snd_lib_error_set_handler(silent);  // no sequencer on the build PC
    if (!fake::loadLibusb(FAKEUSB)) { printf("%s\n", dlerror()); return 2; }
    Library plugin(argv[1]);
    if (!plugin.load())
        return 2;

    // Two instances share one hook; it goes with the last one.
    IComponent *a = plugin.add(), *b = plugin.add();
    CHECK(plugin.waitFor(kOn, 1));
    CHECK(fake::reap(kPads));
    remove(a);
    CHECK(fake::reap(kPads) && fake::reapNothing());

    // The same plug-in from another file, as after an update: it must not chain.
    Library copy(plugin.logs + "/Copy.so");
    std::filesystem::copy_file(plugin.path, copy.path);
    CHECK(copy.load());
    IComponent *c = copy.add();
    CHECK(copy.waitFor(kOff, 1));
    CHECK(copy.count("TouchingPads.so") == 1);  // says who is there already
    CHECK(fake::reap(kPads));
    remove(c);
    CHECK(copy.count(kOn) == 0 && copy.count("pad events: ") == 0);
    copy.unload();
    CHECK(!copy.isLoaded());  // it never hooked, so nothing keeps it
    std::filesystem::remove(copy.path);

    CHECK(fake::reap(kPads));
    remove(b);
    CHECK(plugin.count("pad events: 8, reports dropped: 0\n") == 1);
    CHECK(fake::reap(kPads));

    // Once hooked, the library stays for good, and still works when the host loads it again.
    plugin.unload();
    CHECK(plugin.isLoaded());
    CHECK(fake::reap(kPads));
    CHECK(plugin.load());
    a = plugin.add();
    CHECK(plugin.waitFor(kOn, 2));
    CHECK(fake::reap(kPads));
    remove(a);
    CHECK(plugin.count("pad events: 2, reports dropped: 0\n") == 1);

    // Instances come and go, and the plug-in is unloaded, while two USB threads run flat out.
    std::atomic<bool> go{true};
    std::atomic<long> good{0}, bad{0};
    const auto usb = [&] {
        while (go) {
            ++(fake::reap(kPads) ? good : bad);
            std::this_thread::sleep_for(std::chrono::microseconds(20));
        }
    };
    std::thread t1(usb), t2(usb);
    for (int i = 0; i < 40; ++i) {
        a = plugin.add();
        std::this_thread::sleep_for(std::chrono::milliseconds(i % 7 * 5));
        remove(a);
    }
    plugin.unload();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    go = false;
    t1.join();
    t2.join();
    printf("  %ld transfers under load\n", good.load());
    CHECK(bad == 0 && good > 1000);
    CHECK(plugin.count(kOn) == 42 && plugin.count("pad events: ") == 42);
    CHECK(plugin.count(kOff) == 0 && plugin.count("could not") == 0);

    printf("hook_test: %d failed\n", checkFailures);
    return checkExit();
}
