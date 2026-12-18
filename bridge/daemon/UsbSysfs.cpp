// See UsbSysfs.h.
#include "daemon/UsbSysfs.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>

namespace bridge {

namespace {

// The first line of a small sysfs file, without the newline; false if it cannot be read.
bool readLine(const std::string& path, std::string& out) {
    FILE* f = fopen(path.c_str(), "re");
    if (!f) return false;
    char buf[256];
    const bool ok = fgets(buf, sizeof buf, f) != nullptr;
    fclose(f);
    if (!ok) return false;
    out = buf;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return true;
}

bool readNumber(const std::string& path, int base, long& out) {
    std::string s;
    if (!readLine(path, s) || s.empty()) return false;
    char* end = nullptr;
    out = strtol(s.c_str(), &end, base);
    return end && *end == '\0';
}

std::string realPath(const std::string& path) {
    char buf[PATH_MAX];
    return realpath(path.c_str(), buf) ? std::string(buf) : std::string();
}

std::vector<std::string> entries(const std::string& dir) {
    std::vector<std::string> out;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d))
            if (e->d_name[0] != '.') out.push_back(e->d_name);
        closedir(d);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// A USB device's folder (it has idVendor and busnum) into `out`.
bool readDevice(const std::string& dir, UsbSysfsDevice& out) {
    long vid, pid, bus, dev;
    if (!readNumber(dir + "/idVendor", 16, vid) || !readNumber(dir + "/idProduct", 16, pid) ||
        !readNumber(dir + "/busnum", 10, bus) || !readNumber(dir + "/devnum", 10, dev))
        return false;
    UsbSysfsDevice d;
    d.dir = dir;
    d.vid = uint16_t(vid);
    d.pid = uint16_t(pid);
    d.bus = int(bus);
    d.address = int(dev);
    readLine(dir + "/serial", d.serial);
    readLine(dir + "/product", d.product);
    readLine(dir + "/devpath", d.devpath);
    // Its interfaces: the sub-folders "<name>:<config>.<n>".
    const std::string name = dir.substr(dir.find_last_of('/') + 1) + ":";
    for (const std::string& e : entries(dir)) {
        if (e.compare(0, name.size(), name) != 0) continue;
        long cls, sub;
        if (!readNumber(dir + "/" + e + "/bInterfaceClass", 16, cls)) continue;
        if (cls != 1) continue;
        d.has_audio_class = true;
        if (readNumber(dir + "/" + e + "/bInterfaceSubClass", 16, sub) && sub == 2) d.has_audio_streaming = true;
    }
    out = d;
    return true;
}

} // namespace

std::vector<UsbSoundCard> usbSoundCards(const std::string& root) {
    std::vector<UsbSoundCard> cards;
    const std::string cls = root + "/class/sound";
    for (const std::string& e : entries(cls)) {
        if (e.compare(0, 4, "card") != 0 || e.size() == 4) continue;
        char* end = nullptr;
        const long n = strtol(e.c_str() + 4, &end, 10);
        if (!end || *end != '\0' || n < 0) continue;
        // device -> the USB interface the card was bound to; its parent is the USB device.
        const std::string itf = realPath(cls + "/" + e + "/device");
        if (itf.empty()) continue;
        std::string ignored;
        if (!readLine(itf + "/bInterfaceClass", ignored)) continue;   // not a USB interface (PCI, platform)
        UsbSoundCard c;
        c.card = int(n);
        if (!readDevice(itf.substr(0, itf.find_last_of('/')), c.usb)) continue;
        readLine(cls + "/" + e + "/id", c.id);
        cards.push_back(c);
    }
    std::sort(cards.begin(), cards.end(), [](const UsbSoundCard& a, const UsbSoundCard& b) { return a.card < b.card; });
    return cards;
}

int findUsbSoundCard(const std::vector<UsbSoundCard>& cards, const UsbDeviceInfo& u) {
    for (size_t i = 0; i < cards.size(); ++i) {
        const UsbSysfsDevice& d = cards[i].usb;
        if (u.bus > 0 && d.bus == u.bus && d.address == u.address && d.vid == u.vid && d.pid == u.pid) return int(i);
    }
    if (u.serial.empty()) return -1;
    for (size_t i = 0; i < cards.size(); ++i) {
        const UsbSysfsDevice& d = cards[i].usb;
        if (d.vid == u.vid && d.pid == u.pid && d.serial == u.serial) return int(i);
    }
    return -1;
}

bool usbDeviceFromSysfs(const std::string& root, int bus, int address, UsbSysfsDevice& out) {
    const std::string dir = root + "/bus/usb/devices";
    for (const std::string& e : entries(dir)) {
        if (e.find(':') != std::string::npos) continue;   // an interface
        const std::string real = realPath(dir + "/" + e);
        UsbSysfsDevice d;
        if (real.empty() || !readDevice(real, d)) continue;
        if (d.bus == bus && d.address == address) {
            out = d;
            return true;
        }
    }
    return false;
}

} // namespace bridge
