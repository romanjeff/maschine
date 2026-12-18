// Plays the kernel and libusb's caller: answers the ioctl of the fake libusb (tests/fakeusb.cpp), and mprotect.
// Include it in one source file of a program linked with -rdynamic, so that the fake libusb finds this ioctl.
#pragma once

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <dlfcn.h>
#include <link.h>
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace fake {

inline thread_local usbdevfs_urb *nextUrb = nullptr;
inline std::atomic<bool> refuseReadOnly{false};  // memory cannot be made read-only
inline int (*reapFunction)(unsigned long, usbdevfs_urb **) = nullptr;

constexpr int kErrnoOnSuccess = 1234;  // the real one may leave anything there

inline void *normalIoctl() { return dlsym(RTLD_DEFAULT, "ioctl"); }

inline void **slot = nullptr;
/// The pointer through which the fake libusb calls ioctl.
inline void **slotOfIoctl() { return slot; }

/// It lies behind the dynamic section, in the same page or so. Only before anything is hooked.
inline void **findSlot(void *libusb)
{
    link_map *map = nullptr;
    dlinfo(libusb, RTLD_DI_LINKMAP, &map);
    void **at = reinterpret_cast<void **>(map->l_ld);
    for (int i = 0; i < 200; ++i, ++at)
        if (*at == normalIoctl())
            return at;
    return nullptr;
}

/// Loads a fake libusb. Returns its handle.
inline void *loadLibusb(const char *path)
{
    void *lib = dlopen(path, RTLD_NOW);
    slot = lib ? findSlot(lib) : nullptr;
    reapFunction = lib ? reinterpret_cast<int (*)(unsigned long, usbdevfs_urb **)>(dlsym(lib, "fake_reap")) : nullptr;
    return lib;
}

/// One finished transfer. True if libusb got exactly that transfer, with result and errno as the kernel gave them.
inline bool reap(std::vector<uint8_t> bytes, int endpoint = 0x84, int status = 0, unsigned long request = USBDEVFS_REAPURBNDELAY)
{
    usbdevfs_urb urb{};
    urb.endpoint = static_cast<unsigned char>(endpoint);
    urb.status = status;
    urb.buffer = bytes.data();
    urb.actual_length = static_cast<int>(bytes.size());
    const std::vector<uint8_t> before = bytes;
    nextUrb = &urb;
    usbdevfs_urb *got = nullptr;
    errno = 0;
    const int result = reapFunction(request, &got);
    return result == 0 && errno == kErrnoOnSuccess && got == &urb && bytes == before;
}

/// Nothing to collect: the error must come through unchanged.
inline bool reapNothing()
{
    usbdevfs_urb *none = nullptr;
    errno = 0;
    return reapFunction(USBDEVFS_REAPURBNDELAY, &none) == -1 && errno == EAGAIN && !none;
}

/// Two USB threads that collect the same report flat out, from construction to stop.
class Load {
public:
    explicit Load(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
    ~Load() { stop(); }
    void stop()
    {
        go_ = false;
        for (std::thread *t : {&first_, &second_})
            if (t->joinable())
                t->join();
    }
    long good() const { return good_; }  // transfers that libusb got unchanged
    long bad() const { return bad_; }

private:
    void run()
    {
        while (go_) {
            ++(reap(bytes_) ? good_ : bad_);
            std::this_thread::sleep_for(std::chrono::microseconds(20));
        }
    }
    const std::vector<uint8_t> bytes_;
    std::atomic<bool> go_{true};
    std::atomic<long> good_{0}, bad_{0};
    std::thread first_{[this] { run(); }}, second_{[this] { run(); }};  // last: they use the rest
};

} // namespace fake

extern "C" __attribute__((visibility("default"))) int ioctl(int, unsigned long request, ...) noexcept
{
    va_list args;
    va_start(args, request);
    void *p = va_arg(args, void *);
    va_end(args);
    if (request != USBDEVFS_REAPURBNDELAY && request != USBDEVFS_REAPURB) {
        errno = ENOTTY;
        return -1;
    }
    if (!fake::nextUrb) {
        errno = EAGAIN;
        return -1;
    }
    *static_cast<usbdevfs_urb **>(p) = fake::nextUrb;
    fake::nextUrb = nullptr;
    errno = fake::kErrnoOnSuccess;
    return 0;
}

/// In place of glibc's, for calls from outside glibc.
extern "C" __attribute__((visibility("default"))) int mprotect(void *start, size_t size, int protection) noexcept
{
    if (fake::refuseReadOnly && !(protection & PROT_WRITE)) {
        errno = ENOMEM;
        return -1;
    }
    return static_cast<int>(syscall(SYS_mprotect, start, size, protection));
}
