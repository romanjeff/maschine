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
    std::string port;              // the port path as sysfs names the device ("1-1.4": bus 1, hub port 1, port 4);
                                   // stays the same across replugs into the same socket. Empty if unknown.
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
    // Reports every device present now as arrived, all in the first call (ruling 55: the supervisor sees the whole
    // start-up set at once), then each change; a call may hold several events. The callback may run on the
    // watcher's own thread; it must not block for long.
    virtual bool start(std::function<void(const std::vector<HotplugEvent>&)> callback, std::string& why) = 0;
    virtual void stop() = 0;   // no callback runs after it returns
};

namespace matcher_detail {
// Every byte a file name may not hold as '_', and no leading '.' (shm_detail::validSerial()).
inline std::string fileSafe(const std::string& s) {
    std::string out;
    for (char c : s) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
                        c == '_' || c == '-';
        out += ok ? c : '_';
    }
    if (!out.empty() && out[0] == '.') out[0] = '_';
    return out;
}
} // namespace matcher_detail

// The name of a device's worker, log and segment (/dev/shm/bridge-<id>), the one a Receiver saves in a project:
// "<vid>-<pid>-<serial>" ("1935-0b4a-000000000001"), or "<vid>-<pid>" if it has no serial; at most 64 bytes.
// Task 11 bug 1, ruling 54: not the serial alone, since Elektron boxes in Overbridge mode all report 000000000001,
// and a project saved with one box must never find another model under its id. Not the port either: the same box
// keeps its id in any socket. Two boxes with the same id (same model and serial) are told apart by twinId().
inline std::string workerId(const UsbDeviceInfo& u) {
    char b[24];
    snprintf(b, sizeof b, "%04x-%04x", unsigned(u.vid), unsigned(u.pid));
    std::string id = b;
    if (!u.serial.empty()) id += "-" + matcher_detail::fileSafe(u.serial);
    if (id.size() > 64) id.resize(64);
    return id;
}

// The port path of a device: sysfs's, or "<bus>-dev<address>" if it is unknown (never empty).
inline std::string portPath(const UsbDeviceInfo& u) {
    if (!u.port.empty()) return u.port;
    return std::to_string(u.bus) + "-dev" + std::to_string(u.address);
}

// The id of a device whose workerId() another plugged device has too (an identical box; ruling 55: or had, while this
// bridged runs), or whose config entry names its port: "<id>-at-<port>", the id cut so that the whole is at most 64 bytes.
inline std::string twinId(const std::string& id, const std::string& port) {
    std::string suffix = "-at-" + matcher_detail::fileSafe(port);
    if (suffix.size() > 32) suffix.resize(32);
    return id.substr(0, 64 - suffix.size()) + suffix;
}

// The Maschine+'s own audio interface, which Maschine itself plays through (Task 13: USB 17cc:1820 "Maschine Plus" on
// internal port 1-2, class compliant, so the class-compliant back end would take it): never served, whatever
// config.json says. By id, and by product name for an NI device (another pid after an update or on another hardware
// revision). Not every NI device: a Komplete Audio interface plugged into the Maschine+ may be bridged.
constexpr uint16_t kNiVid = 0x17cc, kMaschinePlusPid = 0x1820;
inline bool maschineOwnAudio(const UsbDeviceInfo& u) {
    return u.vid == kNiVid && (u.pid == kMaschinePlusPid || u.product == "Maschine Plus");
}

// The matcher for a device and its config entry: the first whose kind is the entry's mode and that matches. None
// for the Maschine+'s own audio interface (maschineOwnAudio()), whatever the matchers say.
inline const DeviceMatcher* findMatcher(const std::vector<DeviceMatcher>& matchers, const UsbDeviceInfo& u,
                                        const std::string& mode) {
    if (maschineOwnAudio(u)) return nullptr;
    for (const DeviceMatcher& m : matchers)
        if (m.kind == mode && m.matches && m.matches(u)) return &m;
    return nullptr;
}

} // namespace bridge
