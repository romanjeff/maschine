// The supervisor's hotplug source on the device: libusb's hotplug callbacks (the SDK's libusb, in bridged only;
// no test links libusb). Reports every USB device; the supervisor keeps those a matcher takes.
//
// libusb calls the hotplug callback inside its event handling (and, for the devices present at start, inside
// register); there it only takes a reference to the device. The watcher's own thread then reads the descriptors
// (vid, pid, bus, address, an audio-class and an audio-streaming interface from libusb's cached descriptors; the
// serial and product strings from sysfs (UsbSysfs.h), so no device is opened; only without a sysfs entry is the
// device opened briefly to ask for them) and calls the supervisor's callback once for all it took: the devices
// present at start (LIBUSB_HOTPLUG_ENUMERATE reports them inside register, before the thread runs) come as one batch
// (ruling 55).
// Untested here beyond compiling (ruling R3); Tasks 9 and 10 exercise it with real devices.
#pragma once

#include "daemon/Matcher.h"

#include <atomic>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

struct libusb_context;
struct libusb_device;

namespace bridge {

class UsbWatcher : public DeviceWatcher {
public:
    UsbWatcher() = default;
    ~UsbWatcher() override;   // stop()
    bool start(std::function<void(const std::vector<HotplugEvent>&)> callback, std::string& why) override;
    void stop() override;

private:
    static int onHotplug(libusb_context*, libusb_device*, int event, void* self);
    void threadMain();
    void handle(bool arrived, libusb_device*, std::vector<HotplugEvent>& out);
    static UsbDeviceInfo read(libusb_device*);

    libusb_context* ctx_ = nullptr;
    int handle_ = 0;
    bool registered_ = false;
    std::function<void(const std::vector<HotplugEvent>&)> cb_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    std::mutex pendingMutex_;
    std::vector<std::pair<bool, libusb_device*>> pending_;   // each holds a reference
    std::map<libusb_device*, UsbDeviceInfo> known_;           // thread only; each holds a reference
};

} // namespace bridge
