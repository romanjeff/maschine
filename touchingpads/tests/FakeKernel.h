// Plays the kernel and libusb's caller: answers the ioctl of the fake libusb (tests/fakeusb.cpp).
// Include it in one source file of a program linked with -rdynamic, so that the fake libusb finds this ioctl.
#pragma once

#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <dlfcn.h>
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <vector>

namespace fake {

inline thread_local usbdevfs_urb *nextUrb = nullptr;
inline int (*reapFunction)(unsigned long, usbdevfs_urb **) = nullptr;

constexpr int kErrnoOnSuccess = 1234;  // the real one may leave anything there

/// Loads a fake libusb. Returns its handle.
inline void *loadLibusb(const char *path)
{
    void *lib = dlopen(path, RTLD_NOW);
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
