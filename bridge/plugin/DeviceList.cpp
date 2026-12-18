#include "plugin/DeviceList.h"

#include "core/Layout.h"
#include "shm/Segment.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace bridge::receiver {

namespace {

constexpr char kPrefix[] = "bridge-";

// The header's name if `path` is a segment of this layout version, else "".
std::string nameIn(const std::string& path) {
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return "";
    constexpr size_t kBytes = offsetof(SegmentHeader, device_name) + sizeof(SegmentHeader::device_name);
    unsigned char head[kBytes];
    struct stat st{};
    const bool read = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && pread(fd, head, kBytes, 0) == ssize_t(kBytes);
    close(fd);
    if (!read) return "";
    uint32_t magic, version;
    std::memcpy(&magic, head + offsetof(SegmentHeader, magic), 4);
    std::memcpy(&version, head + offsetof(SegmentHeader, version), 4);
    if (magic != kMagic || version != kLayoutVersion) return "";
    const char* name = reinterpret_cast<const char*>(head + offsetof(SegmentHeader, device_name));
    return std::string(name, strnlen(name, sizeof(SegmentHeader::device_name)));
}

} // namespace

std::vector<DeviceEntry> findDevices(const std::string& shm_dir) {
    std::vector<DeviceEntry> found;
    DIR* d = opendir(shm_dir.c_str());
    if (!d) return found;
    while (const dirent* e = readdir(d)) {
        if (strncmp(e->d_name, kPrefix, sizeof kPrefix - 1) != 0) continue;
        const std::string serial = e->d_name + sizeof kPrefix - 1;
        // bridge-clock is the clock share; <name>.tmp-<pid> is a segment being made (Segment.h).
        if (serial == "clock" || serial.find(".tmp-") != std::string::npos || !shm_detail::validSerial(serial)) continue;
        found.push_back({serial, nameIn(shm_dir + "/" + e->d_name)});
    }
    closedir(d);
    std::sort(found.begin(), found.end(), [](const DeviceEntry& a, const DeviceEntry& b) { return a.serial < b.serial; });
    return found;
}

} // namespace bridge::receiver
