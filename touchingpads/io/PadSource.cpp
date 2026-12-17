#include "io/PadSource.h"

#include "io/FindIoctl.h"
#include "io/PinLibrary.h"
#include "io/Queue.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <link.h>
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <type_traits>
#include <unistd.h>

namespace touchingpads {

namespace {

constexpr unsigned char kPanelInput = 0x84;  // endpoint address, from the device's sysfs

struct Report {
    int64_t ns;
    uint8_t length;
    std::array<uint8_t, kMaxPadReport> data;
};

// What the hook uses. A USB thread may be inside it at any time, even while the process ends, so none of
// this is ever destroyed.
using IoctlFunction = int (*)(int, unsigned long, ...);
std::atomic<IoctlFunction> realIoctl{nullptr};
std::atomic<bool> capturing{false};
std::atomic<uint32_t> droppedReports{0};
Queue<Report, 1024> reports;  // a second or more; the Hub empties it every 2 ms
static_assert(std::is_trivially_destructible_v<decltype(reports)>);

/// Runs on Maschine's USB thread in place of ioctl, for libusb only. That thread also serves the display
/// and the buttons: no locks, no allocation, no files. Returns what the real ioctl returned, errno included.
int hookedIoctl(int fd, unsigned long request, void *arg)
{
    const int result = realIoctl.load(std::memory_order_acquire)(fd, request, arg);
    if (result != 0 || !arg || (request != USBDEVFS_REAPURBNDELAY && request != USBDEVFS_REAPURB)
        || !capturing.load(std::memory_order_relaxed))
        return result;
    const int savedErrno = errno;
    const auto *urb = *static_cast<usbdevfs_urb *const *>(arg);
    if (urb && urb->endpoint == kPanelInput && urb->status == 0 && urb->buffer && urb->actual_length > 0) {
        const auto *bytes = static_cast<const uint8_t *>(urb->buffer);
        if (bytes[0] == kPadReportId) {
            Report r;
            r.ns = nowNs();
            r.length = static_cast<uint8_t>(std::min(urb->actual_length, kMaxPadReport));
            memcpy(r.data.data(), bytes, r.length);
            if (!reports.push(r))
                droppedReports.fetch_add(1, std::memory_order_relaxed);
        }
    }
    errno = savedErrno;
    return result;
}

void *hookAddress() { return reinterpret_cast<void *>(&hookedIoctl); }

struct Found {
    int libraries = 0;
    IoctlPointers pointers;
    std::string path;
};

int visit(dl_phdr_info *info, size_t, void *out)
{
    if (!info->dlpi_name || !strstr(info->dlpi_name, "libusb-1.0.so"))
        return 0;
    auto &found = *static_cast<Found *>(out);
    ++found.libraries;
    found.path = info->dlpi_name;
    found.pointers = findIoctlPointers(*info);
    return 0;
}

/// The memory protection of the page at p, or -1.
int protectionOf(const void *p)
{
    FILE *maps = fopen("/proc/self/maps", "re");
    if (!maps)
        return -1;
    char line[512];
    int result = -1;
    while (fgets(line, sizeof(line), maps)) {
        unsigned long from = 0, to = 0;
        char mode[5] = {};
        if (sscanf(line, "%lx-%lx %4s", &from, &to, mode) == 3 && reinterpret_cast<uintptr_t>(p) >= from
            && reinterpret_cast<uintptr_t>(p) < to) {
            result = (mode[0] == 'r' ? PROT_READ : 0) | (mode[1] == 'w' ? PROT_WRITE : 0) | (mode[2] == 'x' ? PROT_EXEC : 0);
            break;
        }
    }
    fclose(maps);
    return result;
}

bool protect(void **slot, int protection)
{
    const auto size = static_cast<uintptr_t>(sysconf(_SC_PAGESIZE));
    return mprotect(reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(slot) & ~(size - 1)), size, protection) == 0;
}

void *read(void **slot) { return __atomic_load_n(slot, __ATOMIC_ACQUIRE); }

/// Changes the pointer only if it still is what it was found to be.
bool replace(void **slot, void *from, void *to)
{
    return __atomic_compare_exchange_n(slot, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

} // namespace

bool PadSource::start(std::string &why)
{
    if (libusb_)
        return true;
    Found found;
    dl_iterate_phdr(visit, &found);
    if (found.libraries == 0) {
        why = "libusb is not loaded";
        return false;
    }
    if (found.libraries != 1) {
        why = std::to_string(found.libraries) + " libusbs are loaded, not 1 (one is " + found.path + ")";
        return false;
    }
    if (found.pointers.unreadable) {
        why = "the tables of libusb are not where they should be (" + found.path + ")";
        return false;
    }
    if (found.pointers.count != 1) {
        why = std::to_string(found.pointers.count) + " ioctl pointers in libusb, not 1 (" + found.path + ")";
        return false;
    }
    void *const libusb = dlopen(found.path.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (!libusb) {
        why = "cannot keep libusb loaded (" + found.path + ")";
        return false;
    }
    Report old;
    while (reports.pop(old)) {}
    count_ = next_ = 0;
    taken_ = 0;
    droppedReports = 0;
    capturing = true;
    if (!hook(found.pointers.slot, why)) {
        capturing = false;
        dlclose(libusb);
        return false;
    }
    libusb_ = libusb;
    slot_ = found.pointers.slot;
    hooked_ = true;
    return true;
}

bool PadSource::hook(void **slot, std::string &why)
{
    slotProtection_ = protectionOf(slot);
    if (slotProtection_ < 0 || !(slotProtection_ & PROT_READ)) {
        why = "unknown memory protection of libusb's table";
        return false;
    }
    void *const current = read(slot);
    if (current == hookAddress())  // an earlier stop could not take it back
        return true;
    // Only replace what we understand: the pointer must lead to the process's normal ioctl.
    void *const expected = dlsym(RTLD_DEFAULT, "ioctl");
    if (!expected || current != expected) {
        Dl_info owner{};
        why = "libusb's pointer does not lead to the normal ioctl, but into ";
        why += dladdr(current, &owner) && owner.dli_fname ? owner.dli_fname : "an unknown place";
        return false;
    }
    if (!pinThisLibrary()) {
        why = "cannot keep this library loaded";
        return false;
    }
    realIoctl.store(reinterpret_cast<IoctlFunction>(current), std::memory_order_release);
    if (!protect(slot, slotProtection_ | PROT_WRITE)) {
        why = std::string("mprotect: ") + strerror(errno);
        return false;
    }
    const bool replaced = replace(slot, current, hookAddress());
    leftWritable_ = !protect(slot, slotProtection_);
    if (!replaced)
        why = "someone else has just changed libusb's pointer";
    return replaced;
}

void PadSource::stop()
{
    if (!libusb_)
        return;
    capturing = false;
    // If someone else has hooked libusb since, our function stays in their chain.
    if (read(slot_) == hookAddress() && protect(slot_, slotProtection_ | PROT_WRITE)) {
        hooked_ = !replace(slot_, hookAddress(), reinterpret_cast<void *>(realIoctl.load()));
        leftWritable_ = !protect(slot_, slotProtection_);
    }
    slot_ = nullptr;
    dlclose(libusb_);
    libusb_ = nullptr;
}

bool PadSource::pop(PadEvent &event)
{
    while (next_ == count_) {
        Report r;
        if (!reports.pop(r))
            return false;
        ++taken_;
        count_ = parsePadReport(r.data.data(), r.length, r.ns, events_);
        next_ = 0;
    }
    event = events_[next_++];
    return true;
}

uint32_t PadSource::dropped() const { return droppedReports; }

} // namespace touchingpads
