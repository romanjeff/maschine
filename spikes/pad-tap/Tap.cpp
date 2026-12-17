// THROWAWAY SPIKE. See Tap.h.
#include "Tap.h"

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tap {

namespace {

constexpr unsigned char kPanelInput = 0x84;  // endpoint address, read from the device's sysfs
constexpr unsigned char kPadReport = 0x02;
constexpr size_t kMaxLogBytes = 60u * 1024 * 1024;

using IoctlFn = int (*)(int, unsigned long, void *);
std::atomic<IoctlFn> realIoctl{nullptr};

/// Runs on Maschine's USB threads in place of ioctl, for libusb only. No locks, no allocation.
extern "C" int tapIoctl(int fd, unsigned long request, void *arg)
{
    const int result = realIoctl.load(std::memory_order_acquire)(fd, request, arg);
    if (result != 0 || !arg || (request != USBDEVFS_REAPURBNDELAY && request != USBDEVFS_REAPURB))
        return result;
    const int savedErrno = errno;
    const auto *urb = *static_cast<usbdevfs_urb *const *>(arg);
    if (urb && urb->endpoint == kPanelInput && urb->status == 0 && urb->buffer && urb->actual_length > 0) {
        Tap &t = Tap::get();
        t.inputReports.fetch_add(1, std::memory_order_relaxed);
        const auto *bytes = static_cast<const uint8_t *>(urb->buffer);
        if (bytes[0] == kPadReport) {
            Record r;
            r.ns = nowNs();
            r.length = static_cast<uint8_t>(urb->actual_length < 64 ? urb->actual_length : 64);
            memcpy(r.data.data(), bytes, r.length);
            t.push(r);
        }
    }
    errno = savedErrno;
    return result;
}

struct Found { void **slot = nullptr; int matches = 0; std::string path; };

/// Looks through one loaded library for the pointer through which libusb calls ioctl.
int visit(dl_phdr_info *info, size_t, void *out)
{
    if (!info->dlpi_name || !strstr(info->dlpi_name, "libusb-1.0.so"))
        return 0;
    auto &found = *static_cast<Found *>(out);
    found.path = info->dlpi_name;
    const ElfW(Dyn) *dyn = nullptr;
    for (int i = 0; i < info->dlpi_phnum; ++i)
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC)
            dyn = reinterpret_cast<const ElfW(Dyn) *>(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
    if (!dyn)
        return 0;
    const ElfW(Sym) *symbols = nullptr;
    const char *strings = nullptr;
    const ElfW(Rela) *tables[2] = {};
    size_t bytes[2] = {};
    for (; dyn->d_tag != DT_NULL; ++dyn)
        switch (dyn->d_tag) {  // glibc has already turned these into addresses
        case DT_SYMTAB: symbols = reinterpret_cast<const ElfW(Sym) *>(dyn->d_un.d_ptr); break;
        case DT_STRTAB: strings = reinterpret_cast<const char *>(dyn->d_un.d_ptr); break;
        case DT_JMPREL: tables[0] = reinterpret_cast<const ElfW(Rela) *>(dyn->d_un.d_ptr); break;
        case DT_PLTRELSZ: bytes[0] = dyn->d_un.d_val; break;
        case DT_RELA: tables[1] = reinterpret_cast<const ElfW(Rela) *>(dyn->d_un.d_ptr); break;
        case DT_RELASZ: bytes[1] = dyn->d_un.d_val; break;
        default: break;
        }
    if (!symbols || !strings)
        return 0;
    for (int t = 0; t < 2; ++t)
        for (size_t i = 0; tables[t] && i < bytes[t] / sizeof(ElfW(Rela)); ++i) {
            const ElfW(Rela) &r = tables[t][i];
            const auto type = ELF64_R_TYPE(r.r_info);
            const auto symbol = ELF64_R_SYM(r.r_info);
            if (symbol && (type == R_X86_64_JUMP_SLOT || type == R_X86_64_GLOB_DAT)
                && strcmp(strings + symbols[symbol].st_name, "ioctl") == 0) {
                found.slot = reinterpret_cast<void **>(info->dlpi_addr + r.r_offset);
                ++found.matches;
            }
        }
    return 0;
}

/// The memory protection of the page at p, or -1.
int protectionOf(const void *p)
{
    FILE *maps = fopen("/proc/self/maps", "r");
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
    const uintptr_t size = static_cast<uintptr_t>(sysconf(_SC_PAGESIZE));
    return mprotect(reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(slot) & ~(size - 1)), size, protection) == 0;
}

std::string logDirectory()
{
    if (const char *dir = getenv("PADTAP_LOG_DIR"))
        return dir;
    const std::string card = "/run/media/mmcblk0p1";
    if (access(card.c_str(), W_OK) == 0) {
        const std::string dir = card + "/PadProbe";
        mkdir(dir.c_str(), 0770);
        if (access(dir.c_str(), W_OK) == 0)
            return dir;
    }
    return "/tmp";
}

} // namespace

int64_t nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

Tap &Tap::get()
{
    static Tap *const tap = new Tap;
    return *tap;
}

void Tap::retain()
{
    const std::lock_guard lock(control_);
    if (users_++ > 0)
        return;
    running_ = true;
    thread_ = std::thread([this] { main(); });
}

void Tap::release()
{
    const std::lock_guard lock(control_);
    if (users_ == 0 || --users_ > 0)
        return;
    running_ = false;
    thread_.join();
}

// ------------------------------------------------------------------------------------ tap thread

void Tap::main()
{
    startNs_ = nowNs();
    written_ = 0;
    failed_ = false;
    openLog();
    uint32_t seen = inputReports, droppedSeen = dropped_;
    int64_t nextFlush = startNs_, nextCount = startNs_;
    for (bool last = false; !last;) {
        last = !running_;
        const bool want = wanted_ && !last;
        if (want && !hooked_ && !failed_)
            failed_ = !install();
        else if (!want) {
            failed_ = false;
            if (hooked_)
                uninstall();
        }
        Record r;
        while (queue_.pop(r))
            write(r);
        const int64_t now = nowNs();
        if (last || now >= nextCount) {
            const uint32_t count = inputReports, drops = dropped_;
            if (count != seen || drops != droppedSeen)
                note("# input reports +" + std::to_string(count - seen) + ", dropped +" + std::to_string(drops - droppedSeen));
            seen = count;
            droppedSeen = drops;
            nextCount = now + 5'000'000'000;
        }
        if (last || now >= nextFlush) {
            flush();
            nextFlush = now + 500'000'000;
        }
        if (!last)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (file_)
        fclose(file_);
    file_ = nullptr;
}

void Tap::openLog()
{
    const time_t t = time(nullptr);
    tm local{};
    localtime_r(&t, &local);
    char stamp[32], name[96];
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
    static int run = 0;
    snprintf(name, sizeof(name), "/tap-%s-%d-%d.csv", stamp, static_cast<int>(getpid()), run++);
    file_ = fopen((logDirectory() + name).c_str(), "w");
    note("# PadTap 0.1.0");
    note("ms,kind,pad_or_pitch,type_or_offset,value");
}

void Tap::note(const std::string &line) { buffer_ += line + "\n"; }

void Tap::flush()
{
    if (file_ && !buffer_.empty() && written_ < kMaxLogBytes) {
        written_ += fwrite(buffer_.data(), 1, buffer_.size(), file_);
        fflush(file_);
    }
    buffer_.clear();
}

void Tap::write(const Record &r)
{
    char line[96];
    const double ms = static_cast<double>(r.ns - startNs_) / 1e6;
    if (r.kind != Record::Report) {
        static const char *const names[] = {"", "note_on", "note_off", "poly_pressure"};
        snprintf(line, sizeof(line), "%.3f,%s,%d,%d,%.4f", ms, names[r.kind], r.pitch, static_cast<int>(r.offset), static_cast<double>(r.value));
        note(line);
        return;
    }
    // Report id, then events of 3 bytes: pad, type << 4 | value bits 11..8, value bits 7..0; zeros end the list.
    for (int i = 1; i + 2 < r.length; i += 3) {
        const uint8_t a = r.data[i], b = r.data[i + 1], c = r.data[i + 2];
        if (!a && !b && !c)
            break;
        snprintf(line, sizeof(line), "%.3f,pad,%d,%d,%d", ms, a, b >> 4, (b & 15) << 8 | c);
        note(line);
    }
}

bool Tap::install()
{
    Found found;
    dl_iterate_phdr(visit, &found);
    if (found.matches != 1) {
        note("# NOT hooked: " + std::to_string(found.matches) + " ioctl pointers in libusb (" + found.path + ")");
        return false;
    }
    // Only replace what we understand: the pointer must lead to the process's normal ioctl.
    void *const expected = dlsym(RTLD_DEFAULT, "ioctl");
    void *const current = __atomic_load_n(found.slot, __ATOMIC_ACQUIRE);
    if (!expected || current != expected) {
        note("# NOT hooked: the pointer does not lead to the normal ioctl");
        return false;
    }
    // Keep this library in memory for good: a USB thread may be inside tapIoctl when the plug-in goes.
    Dl_info self{};
    if (!dladdr(reinterpret_cast<void *>(&tapIoctl), &self) || !self.dli_fname) {
        note("# NOT hooked: cannot find this library");
        return false;
    }
    if (!dlopen(self.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE)) {
        note("# NOT hooked: cannot keep this library loaded");
        return false;
    }
    slotProtection_ = protectionOf(found.slot);
    if (slotProtection_ < 0 || !(slotProtection_ & PROT_READ)) {
        note("# NOT hooked: unknown memory protection");
        return false;
    }
    realIoctl.store(reinterpret_cast<IoctlFn>(current), std::memory_order_release);
    if (!protect(found.slot, slotProtection_ | PROT_WRITE)) {
        note(std::string("# NOT hooked: mprotect: ") + strerror(errno));
        return false;
    }
    __atomic_store_n(found.slot, reinterpret_cast<void *>(&tapIoctl), __ATOMIC_RELEASE);
    protect(found.slot, slotProtection_);
    slot_ = found.slot;
    original_ = current;
    hooked_ = true;
    note("# hooked " + found.path);
    return true;
}

void Tap::uninstall()
{
    if (__atomic_load_n(slot_, __ATOMIC_ACQUIRE) == reinterpret_cast<void *>(&tapIoctl)
        && protect(slot_, slotProtection_ | PROT_WRITE)) {
        __atomic_store_n(slot_, original_, __ATOMIC_RELEASE);
        protect(slot_, slotProtection_);
        hooked_ = false;
        note("# unhooked");
    } else {
        note("# could not unhook; the hook stays and only passes calls on");
    }
}

} // namespace tap
