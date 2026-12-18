// See UsbWatcher.h.
#include "daemon/UsbWatcher.h"

#include "daemon/UsbSysfs.h"

#include <libusb-1.0/libusb.h>

#include <string>

namespace bridge {

UsbWatcher::~UsbWatcher() { stop(); }

int UsbWatcher::onHotplug(libusb_context*, libusb_device* dev, int event, void* self) {
    auto* w = static_cast<UsbWatcher*>(self);
    std::lock_guard<std::mutex> l(w->pendingMutex_);
    w->pending_.emplace_back(event == LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED, libusb_ref_device(dev));
    return 0;   // stay registered
}

bool UsbWatcher::start(std::function<void(const std::vector<HotplugEvent>&)> callback, std::string& why) {
    if (ctx_) { why = "already started"; return false; }
    int rc = libusb_init(&ctx_);
    if (rc != 0) { why = std::string("libusb_init: ") + libusb_error_name(rc); ctx_ = nullptr; return false; }
    if (!libusb_has_capability(LIBUSB_CAP_HAS_HOTPLUG)) {
        why = "this libusb has no hotplug support";
        libusb_exit(ctx_);
        ctx_ = nullptr;
        return false;
    }
    cb_ = std::move(callback);
    stop_ = false;
    libusb_hotplug_callback_handle h = 0;
    rc = libusb_hotplug_register_callback(
        ctx_, libusb_hotplug_event(LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED | LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT),
        LIBUSB_HOTPLUG_ENUMERATE, LIBUSB_HOTPLUG_MATCH_ANY, LIBUSB_HOTPLUG_MATCH_ANY, LIBUSB_HOTPLUG_MATCH_ANY,
        [](libusb_context* c, libusb_device* d, libusb_hotplug_event e, void* self) {
            return onHotplug(c, d, int(e), self);
        },
        this, &h);
    if (rc != LIBUSB_SUCCESS) {
        why = std::string("libusb_hotplug_register_callback: ") + libusb_error_name(rc);
        libusb_exit(ctx_);
        ctx_ = nullptr;
        return false;
    }
    handle_ = h;
    registered_ = true;
    thread_ = std::thread([this] { threadMain(); });
    return true;
}

void UsbWatcher::stop() {
    if (!ctx_) return;
    stop_ = true;
    if (registered_) libusb_hotplug_deregister_callback(ctx_, handle_);   // also wakes the event handling
    registered_ = false;
    if (thread_.joinable()) thread_.join();
    for (auto& [arrived, dev] : pending_) libusb_unref_device(dev);
    pending_.clear();
    for (auto& [dev, info] : known_) libusb_unref_device(dev);
    known_.clear();
    libusb_exit(ctx_);
    ctx_ = nullptr;
    cb_ = nullptr;
}

void UsbWatcher::threadMain() {
    while (!stop_.load()) {
        timeval tv{0, 100000};
        libusb_handle_events_timeout_completed(ctx_, &tv, nullptr);
        std::vector<std::pair<bool, libusb_device*>> todo;
        {
            std::lock_guard<std::mutex> l(pendingMutex_);
            todo.swap(pending_);
        }
        std::vector<HotplugEvent> batch;
        for (auto& [arrived, dev] : todo) handle(arrived, dev, batch);
        if (!batch.empty() && cb_) cb_(batch);
    }
}

void UsbWatcher::handle(bool arrived, libusb_device* dev, std::vector<HotplugEvent>& out) {
    if (arrived) {
        if (known_.count(dev)) { libusb_unref_device(dev); return; }   // enumerated and announced both
        const UsbDeviceInfo info = read(dev);
        known_.emplace(dev, info);                                     // keeps the reference
        out.push_back({true, info});
        return;
    }
    const auto it = known_.find(dev);
    if (it != known_.end()) {
        out.push_back({false, it->second});
        libusb_unref_device(it->first);
        known_.erase(it);
    }
    libusb_unref_device(dev);
}

UsbDeviceInfo UsbWatcher::read(libusb_device* dev) {
    UsbDeviceInfo u;
    u.bus = libusb_get_bus_number(dev);
    u.address = libusb_get_device_address(dev);
    libusb_device_descriptor d{};
    if (libusb_get_device_descriptor(dev, &d) != 0) return u;
    u.vid = d.idVendor;
    u.pid = d.idProduct;
    // The descriptors libusb keeps (read from sysfs/usbfs at enumeration): no request to the device.
    for (uint8_t c = 0; c < d.bNumConfigurations && !u.has_audio_streaming; ++c) {
        libusb_config_descriptor* cfg = nullptr;
        if (libusb_get_config_descriptor(dev, c, &cfg) != 0 || !cfg) continue;
        for (int i = 0; i < cfg->bNumInterfaces; ++i)
            for (int a = 0; a < cfg->interface[i].num_altsetting; ++a) {
                const libusb_interface_descriptor& itf = cfg->interface[i].altsetting[a];
                if (itf.bInterfaceClass != LIBUSB_CLASS_AUDIO) continue;
                u.has_audio_class = true;
                if (itf.bInterfaceSubClass == 2) u.has_audio_streaming = true;   // audio streaming
            }
        libusb_free_config_descriptor(cfg);
    }
    // The strings from sysfs (R47): the kernel read them when it enumerated the device, so nothing is opened and no
    // request reaches the device (an Overbridge box or a busy interface is left alone). Only if sysfs has no entry
    // for the device (not mounted) is it opened to ask, as before.
    // The port path (ruling 54: tells two boxes of one model and serial apart): sysfs's folder name, "1-1.4", which
    // is "<bus>-<devpath>"; from libusb's port numbers if sysfs has no entry.
    uint8_t ports[8];
    const int depth = libusb_get_port_numbers(dev, ports, int(sizeof ports));
    if (depth > 0) {
        u.port = std::to_string(u.bus) + "-";
        for (int i = 0; i < depth; ++i) u.port += (i ? "." : "") + std::to_string(ports[i]);
    }
    UsbSysfsDevice s;
    if (usbDeviceFromSysfs("/sys", u.bus, u.address, s) && s.vid == u.vid && s.pid == u.pid) {
        u.serial = s.serial;
        u.product = s.product;
        if (!s.devpath.empty()) u.port = std::to_string(u.bus) + "-" + s.devpath;
        return u;
    }
    libusb_device_handle* h = nullptr;
    if (libusb_open(dev, &h) == 0) {
        unsigned char buf[256];
        if (d.iSerialNumber && libusb_get_string_descriptor_ascii(h, d.iSerialNumber, buf, sizeof buf) > 0)
            u.serial = reinterpret_cast<char*>(buf);
        if (d.iProduct && libusb_get_string_descriptor_ascii(h, d.iProduct, buf, sizeof buf) > 0)
            u.product = reinterpret_cast<char*>(buf);
        libusb_close(h);
    }
    return u;
}

} // namespace bridge
