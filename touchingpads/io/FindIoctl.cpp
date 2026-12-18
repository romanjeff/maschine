#include "io/FindIoctl.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <elf.h>

namespace touchingpads {

namespace {

/// The memory of one loaded library.
class Image {
public:
    explicit Image(const dl_phdr_info &info) : info_(info) {}

    /// Whether all these bytes lie in one of its segments, and may be read.
    bool holds(uintptr_t from, size_t bytes) const
    {
        for (int i = 0; i < info_.dlpi_phnum; ++i) {
            const ElfW(Phdr) &p = info_.dlpi_phdr[i];
            const uintptr_t start = info_.dlpi_addr + p.p_vaddr;
            if (p.p_type == PT_LOAD && (p.p_flags & PF_R) && from >= start && bytes <= p.p_memsz
                && from - start <= p.p_memsz - bytes)
                return true;
        }
        return false;
    }

    /// Where a table is that the dynamic section names. glibc has turned these entries into addresses when it loaded
    /// the library; other loaders leave them as the file has them, counted from the library's start.
    uintptr_t addressOf(const ElfW(Dyn) &entry) const
    {
        const uintptr_t p = entry.d_un.d_ptr;
        return p < info_.dlpi_addr ? p + info_.dlpi_addr : p;
    }

private:
    const dl_phdr_info &info_;
};

} // namespace

IoctlPointers findIoctlPointers(const dl_phdr_info &library)
{
    constexpr char kName[] = "ioctl";
    const Image image(library);
    IoctlPointers found;
    const IoctlPointers unreadable{0, nullptr, true};

    uintptr_t symbols = 0, strings = 0, tables[2] = {};
    size_t bytes[2] = {};
    for (int i = 0; i < library.dlpi_phnum; ++i) {
        if (library.dlpi_phdr[i].p_type != PT_DYNAMIC)
            continue;
        uintptr_t at = library.dlpi_addr + library.dlpi_phdr[i].p_vaddr;
        for (;; at += sizeof(ElfW(Dyn))) {
            if (!image.holds(at, sizeof(ElfW(Dyn))))
                return unreadable;
            const auto &entry = *reinterpret_cast<const ElfW(Dyn) *>(at);
            if (entry.d_tag == DT_NULL)
                break;
            switch (entry.d_tag) {
            case DT_SYMTAB: symbols = image.addressOf(entry); break;
            case DT_STRTAB: strings = image.addressOf(entry); break;
            case DT_JMPREL: tables[0] = image.addressOf(entry); break;
            case DT_PLTRELSZ: bytes[0] = entry.d_un.d_val; break;
            case DT_RELA: tables[1] = image.addressOf(entry); break;
            case DT_RELASZ: bytes[1] = entry.d_un.d_val; break;
            default: break;
            }
        }
    }
    if (!symbols || !strings)
        return found;
    for (int t = 0; t < 2; ++t) {
        if (!tables[t] || bytes[t] == 0)
            continue;
        if (!image.holds(tables[t], bytes[t]))
            return unreadable;
        for (size_t i = 0; i < bytes[t] / sizeof(ElfW(Rela)); ++i) {
            const ElfW(Rela) &r = reinterpret_cast<const ElfW(Rela) *>(tables[t])[i];
            const auto type = ELF64_R_TYPE(r.r_info);
            const size_t number = ELF64_R_SYM(r.r_info);
            if (number == 0 || (type != R_X86_64_JUMP_SLOT && type != R_X86_64_GLOB_DAT))
                continue;
            const uintptr_t symbol = symbols + number * sizeof(ElfW(Sym));
            if (!image.holds(symbol, sizeof(ElfW(Sym))))
                return unreadable;
            const uintptr_t name = strings + reinterpret_cast<const ElfW(Sym) *>(symbol)->st_name;
            if (!image.holds(name, 1))
                return unreadable;
            // A shorter name may be the last thing in its segment.
            if (!image.holds(name, sizeof(kName)) || memcmp(reinterpret_cast<const char *>(name), kName, sizeof(kName)) != 0)
                continue;
            const uintptr_t slot = library.dlpi_addr + r.r_offset;
            if (!image.holds(slot, sizeof(void *)))
                return unreadable;
            found.slot = reinterpret_cast<void **>(slot);
            ++found.count;
        }
    }
    return found;
}

} // namespace touchingpads
