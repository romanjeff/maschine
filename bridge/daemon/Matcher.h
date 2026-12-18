// What bridged knows of a USB device, how a back end claims it (ruling 3/R3), and where hotplug events come from.
// Task 7 registers only the tests' sim matcher; Task 9 adds Overbridge (vendor 0x1935), Task 10 class-compliant
// audio. The supervisor and the worker pick the matcher whose kind is the device's config "mode".
#pragma once

#include "core/Backend.h"
#include "daemon/Config.h"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace bridge {

struct UsbDeviceInfo {
    uint16_t vid = 0, pid = 0;
    std::string serial, product;   // the device's string descriptors; may be empty
    int bus = 0, address = 0;
    bool has_audio_class = false;  // an interface of class 1 (audio)
    bool has_audio_streaming = false;   // an interface of class 1, subclass 2 (audio streaming; Task 10)
};

struct DeviceMatcher {
    std::string kind;   // a config "mode": "overbridge", "class-compliant", "sim"
    std::function<bool(const UsbDeviceInfo&)> matches;
    // Worker side: the back end for the device, set up for the entry (profile: transfer size). nullptr = failed.
    std::function<std::unique_ptr<Backend>(const UsbDeviceInfo&, const DeviceConfig&)> make;
};

struct HotplugEvent {
    bool arrived;   // false: removed
    UsbDeviceInfo info;
};

// The supervisor's hotplug source: libusb's in bridged (UsbWatcher.h), a fake in the tests.
class DeviceWatcher {
public:
    virtual ~DeviceWatcher() = default;
    // Reports every device present now as arrived, then each change. The callback may run on the watcher's own
    // thread; it must not block for long.
    virtual bool start(std::function<void(const HotplugEvent&)> callback, std::string& why) = 0;
    virtual void stop() = 0;   // no callback runs after it returns
};

// The name of a device's worker and segment (/dev/shm/bridge-<id>): its serial, with every byte a file name may
// not hold replaced by '_'; "usb-<vid>-<pid>" if it has none.
inline std::string workerId(const UsbDeviceInfo& u) {
    std::string id;
    for (char c : u.serial) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
                        c == '_' || c == '-';
        id += ok ? c : '_';
    }
    if (id.size() > 64) id.resize(64);
    if (!id.empty() && id[0] == '.') id[0] = '_';
    if (id.empty()) {
        char b[24];
        snprintf(b, sizeof b, "usb-%04x-%04x", unsigned(u.vid), unsigned(u.pid));
        id = b;
    }
    return id;
}

// The matcher for a device and its config entry: the first whose kind is the entry's mode and that matches.
inline const DeviceMatcher* findMatcher(const std::vector<DeviceMatcher>& matchers, const UsbDeviceInfo& u,
                                        const std::string& mode) {
    for (const DeviceMatcher& m : matchers)
        if (m.kind == mode && m.matches && m.matches(u)) return &m;
    return nullptr;
}

} // namespace bridge
