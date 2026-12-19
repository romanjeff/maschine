// See ObUsbLibusb.h. Derived from Overwitch (commit 2412fe69497d0ded49c1536dc434df18d21be65d), src/engine.c.
// Copyright (C) 2019 Stefan Rehm, (C) 2021 David García Goñi, (C) 2026 Ladislav Rauch, (C) 2026 Zach Denton, under
// the MIT licence whose permission notice is in LICENSE-Overwitch-engine-MIT (it applies to the portions from
// engine.c); this file as a whole is GPLv3 as all of bridge/daemon/.
#include "daemon/ObUsbLibusb.h"

#include "daemon/Log.h"

#include <libusb-1.0/libusb.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <thread>

namespace bridge {

static_assert(LIBUSB_ERROR_NO_MEM == -11 && LIBUSB_ERROR_NO_DEVICE == -4,
              "obClassifyUsbError() spells libusb's error values out");

namespace {

constexpr int kConfiguration = 1;            // OBX_USB_CONFIGURATION
constexpr unsigned char kInEp = 0x83, kOutEp = 0x03;
constexpr unsigned kControlTimeoutMs = 1000; // Overwitch waits forever (0); a box that does not answer is a failure

struct Interfaces { int in, inAlt, out, outAlt; };
Interfaces interfacesOf(ObVersion v) {
    if (v == ObVersion::V3) return {3, 1, 4, 1};   // OB3_USB_AUDIO_{IN,OUT}_INTERFACE, alt 1
    return {1, 3, 2, 3};                            // OB2_USB_AUDIO_{IN,OUT}_INTERFACE, alt 3
}

std::string err(const char* what, int rc) { return std::string(what) + ": " + libusb_error_name(rc); }

double seconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The largest packet of an endpoint in an alternate setting, as libusb_get_max_alt_packet_size (libusb 1.0.27,
// newer than the SDK's) computes it for interrupt and isochronous endpoints: size * (1 + extra transactions).
int maxAltPacketSize(libusb_device* dev, int interface, int alt, unsigned char ep) {
    libusb_config_descriptor* cfg = nullptr;
    if (libusb_get_active_config_descriptor(dev, &cfg) != 0) return -1;
    int size = -1;
    for (int i = 0; i < cfg->bNumInterfaces; ++i)
        for (int a = 0; a < cfg->interface[i].num_altsetting; ++a) {
            const libusb_interface_descriptor& d = cfg->interface[i].altsetting[a];
            if (d.bInterfaceNumber != interface || d.bAlternateSetting != alt) continue;
            for (int e = 0; e < d.bNumEndpoints; ++e)
                if (d.endpoint[e].bEndpointAddress == ep) {
                    const int w = d.endpoint[e].wMaxPacketSize;
                    size = (w & 0x7ff) * (1 + ((w >> 11) & 3));
                }
        }
    libusb_free_config_descriptor(cfg);
    return size;
}

int interfaceClass(libusb_device* dev, int interface) {
    libusb_config_descriptor* cfg = nullptr;
    if (libusb_get_active_config_descriptor(dev, &cfg) != 0) return -1;
    int cls = -1;
    for (int i = 0; i < cfg->bNumInterfaces; ++i)
        if (cfg->interface[i].num_altsetting > 0 && cfg->interface[i].altsetting[0].bInterfaceNumber == interface)
            cls = cfg->interface[i].altsetting[0].bInterfaceClass;
    libusb_free_config_descriptor(cfg);
    return cls;
}

} // namespace

LibusbObUsb::~LibusbObUsb() { close(); }

ObUsb::Status LibusbObUsb::claim(int interface, int alt, std::string& why) {
    errno = 0;
    int rc = libusb_claim_interface(h_, interface);
    if (rc != 0) {
        const int e = errno;
        why = "claiming interface " + std::to_string(interface) + ": " + libusb_error_name(rc);
        return obClassifyUsbError(rc, e);
    }
    claimed_.push_back(interface);
    // The bus reserves the interface's periodic bandwidth here: ENOSPC is the refusal (spec 7.6).
    errno = 0;
    rc = libusb_set_interface_alt_setting(h_, interface, alt);
    if (rc != 0) {
        const int e = errno;
        why = "interface " + std::to_string(interface) + " alt setting " + std::to_string(alt) + ": " +
              libusb_error_name(rc) + (e == ENOSPC ? " (ENOSPC)" : "");
        return obClassifyUsbError(rc, e);
    }
    return Status::Ok;
}

// Overwitch's vendor IN requests before streaming (all to the device, wValue 0, wIndex 0).
bool LibusbObUsb::controlInit(std::string& why) {
    uint8_t buf[32] = {};
    // Three different libusb enums: combine them as integers (C++20 deprecates enum-enum bitwise operations).
    const uint8_t type = static_cast<uint8_t>(unsigned{LIBUSB_ENDPOINT_IN} | unsigned{LIBUSB_REQUEST_TYPE_VENDOR}
                                              | unsigned{LIBUSB_RECIPIENT_DEVICE});
    if (plan_.version == ObVersion::V3) {
        // ow_engine_init_control_v3: request 0 three times (20 and 140 ms apart), then 2, then 1, as Elektron's
        // driver does in the captures.
        const struct { uint8_t req; uint16_t len; int pause_ms; } steps[] = {
            {0, 8, 20}, {0, 8, 140}, {0, 8, 0}, {2, 16, 0}, {1, 32, 0}};
        for (const auto& s : steps) {
            const int rc = libusb_control_transfer(h_, type, s.req, 0, 0, buf, s.len, kControlTimeoutMs);
            if (rc < 0) { why = "vendor request " + std::to_string(s.req) + ": " + libusb_error_name(rc); return false; }
            if (s.pause_ms) std::this_thread::sleep_for(std::chrono::milliseconds(s.pause_ms));
        }
    } else {
        // ow_engine_load_overbridge_name: requests 1 (the Overbridge name) and 2; failures are only reported there.
        libusb_control_transfer(h_, type, 1, 0, 0, buf, sizeof buf, kControlTimeoutMs);
        libusb_control_transfer(h_, type, 2, 0, 0, buf, sizeof buf, kControlTimeoutMs);
        // "This is required to not send the next packet immediately, which can make devices crash."
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return true;
}

ObUsb::Status LibusbObUsb::open(const ObDevice& dev, const Plan& plan, Sink* sink, std::string& why) {
    close();
    if (!slots_.empty()) {
        why = "transfers of the last stream are still with libusb; this device needs a restart of bridged";
        return Status::Failed;
    }
    plan_ = plan;
    libusb_context* ctx = nullptr;
    int rc = libusb_init(&ctx);
    if (rc != 0) { why = err("libusb_init", rc); return Status::Failed; }
    {
        std::lock_guard<std::mutex> l(ctxMutex_);
        ctx_ = ctx;
    }

    // The device at the bus and address the hotplug watcher saw (Overwitch: ow_engine_init_from_device).
    libusb_device** list = nullptr;
    const ssize_t n = libusb_get_device_list(ctx_, &list);
    libusb_device* found = nullptr;
    for (ssize_t i = 0; i < n; ++i) {
        libusb_device_descriptor d{};
        if (libusb_get_device_descriptor(list[i], &d) != 0) continue;
        if (libusb_get_bus_number(list[i]) == info_.bus && libusb_get_device_address(list[i]) == info_.address &&
            d.idVendor == kElektronVid && d.idProduct == dev.pid)
            found = list[i];
    }
    int openErrno = 0;
    if (found) {
        errno = 0;
        rc = libusb_open(found, &h_);
        openErrno = errno;
    }
    if (list) libusb_free_device_list(list, 1);
    if (!found) {
        why = "no " + std::string(dev.name) + " at " + std::to_string(info_.bus) + "-" + std::to_string(info_.address);
        close();
        return Status::NoDevice;
    }
    if (rc != 0) { why = err("libusb_open", rc); close(); return obClassifyUsbError(rc, openErrno); }
    libusb_device* usbdev = libusb_get_device(h_);

    // R38: never a set_configuration that would need the MIDI interface's driver detached.
    int config = 0;
    errno = 0;
    rc = libusb_get_configuration(h_, &config);
    if (rc != 0) {
        const int e = errno;
        why = err("libusb_get_configuration", rc);
        close();
        return obClassifyUsbError(rc, e);
    }
    if (config != kConfiguration) {
        errno = 0;
        rc = libusb_set_configuration(h_, kConfiguration);
        if (rc != 0) {
            const int e = errno;
            why = err("setting configuration 1 (no kernel driver is detached for it)", rc);
            close();
            return obClassifyUsbError(rc, e);
        }
    }

    const Interfaces ifs = interfacesOf(plan.version);
    if (plan.version == ObVersion::V3) {
        // usb_init_v3 detaches whatever holds the two audio interfaces; here only if it is not an audio-class one.
        for (int i : {ifs.in, ifs.out}) {
            if (libusb_kernel_driver_active(h_, i) != 1) continue;
            if (interfaceClass(usbdev, i) == LIBUSB_CLASS_AUDIO) {
                // Unverified on hardware (nobody owns a Tonverk): if its interfaces 3/4 are audio class and bound,
                // it is never served. This line is what the Tonverk check has to look for.
                why = std::string(dev.name) + ": audio-class interface " + std::to_string(i) +
                      " is held by a kernel driver (snd-usb-audio?); not detached";
                close();
                return Status::Failed;
            }
            errno = 0;
            rc = libusb_detach_kernel_driver(h_, i);
            if (rc != 0) {
                const int e = errno;
                why = err("detaching a kernel driver", rc);
                close();
                return obClassifyUsbError(rc, e);
            }
            detached_.push_back(i);
        }
        if (!controlInit(why)) { close(); return Status::Failed; }
    }

    Status st = claim(ifs.in, ifs.inAlt, why);
    if (st == Status::Ok) st = claim(ifs.out, ifs.outAlt, why);
    if (st != Status::Ok) { close(); return st; }

    if (plan.version != ObVersion::V3) {
        for (unsigned char ep : {kInEp, kOutEp}) {
            errno = 0;
            rc = libusb_clear_halt(h_, ep);
            if (rc != 0) {
                const int e = errno;
                why = err("clearing an endpoint", rc);
                close();
                return obClassifyUsbError(rc, e);
            }
        }
        // init_mem_v2: the endpoint's packet must be exactly one block of the table's layout.
        const int inBlock = ob::v2BlockLen(dev.outputs, dev.output_count);
        const int outBlock = ob::v2BlockLen(dev.inputs, dev.input_count);
        const int inMax = maxAltPacketSize(usbdev, ifs.in, ifs.inAlt, kInEp);
        const int outMax = maxAltPacketSize(usbdev, ifs.out, ifs.outAlt, kOutEp);
        if (inMax != inBlock || outMax != outBlock) {
            why = "the device's blocks (" + std::to_string(inMax) + "/" + std::to_string(outMax) +
                  " bytes) do not match the table's layout (" + std::to_string(inBlock) + "/" +
                  std::to_string(outBlock) + " bytes); is the device table current for this OS?";
            close();
            return Status::Failed;
        }
        controlInit(why);
    }

    // The transfers and their buffers: everything a completion needs, made now.
    const int total = plan.in_transfers + plan.out_transfers;
    slots_.resize(size_t(total));
    int maxPackets = 0;
    for (int s = 0; s < total; ++s) {
        Slot& slot = slots_[size_t(s)];
        slot.self = this;
        slot.in = s < plan.in_transfers;
        slot.index = slot.in ? s : s - plan.in_transfers;
        const int packets = slot.in ? plan.in_packets : plan.out_packets;
        const int length = slot.in ? plan.in_length : plan.out_length;
        maxPackets = std::max(maxPackets, packets);
        slot.data.assign(size_t(length), 0);
        slot.xfr = libusb_alloc_transfer(packets);
        if (!slot.xfr) { why = "libusb_alloc_transfer failed"; close(); return Status::Failed; }
        const unsigned char ep = slot.in ? kInEp : kOutEp;
        if (packets > 0) {
            libusb_fill_iso_transfer(slot.xfr, h_, ep, slot.data.data(), length, packets, callback, &slot, 0);
            libusb_set_iso_packet_lengths(slot.xfr, unsigned(length / packets));
        } else {
            libusb_fill_interrupt_transfer(slot.xfr, h_, ep, slot.data.data(), length, callback, &slot,
                                           plan.timeout_ms);
        }
    }
    packetLengths_.assign(size_t(std::max(maxPackets, 1)), 0);
    sink_ = sink;
    return Status::Ok;
}

uint8_t* LibusbObUsb::buffer(bool in, int slot) {
    return slots_[size_t(in ? slot : plan_.in_transfers + slot)].data.data();
}

ObUsb::Status LibusbObUsb::submit(bool in, int slot) {
    Slot& s = slots_[size_t(in ? slot : plan_.in_transfers + slot)];
    errno = 0;
    const int rc = libusb_submit_transfer(s.xfr);
    if (rc != 0) return obClassifyUsbError(rc, errno);
    ++inFlight_;
    return Status::Ok;
}

void LibusbObUsb::callback(libusb_transfer* xfr) {
    const double now = seconds();   // CLOCK_MONOTONIC: the completion time (R36)
    Slot& s = *static_cast<Slot*>(xfr->user_data);
    LibusbObUsb& self = *s.self;
    --self.inFlight_;
    if (!self.sink_) return;   // closing
    Status st;
    switch (xfr->status) {
    case LIBUSB_TRANSFER_COMPLETED: st = Status::Ok; break;
    case LIBUSB_TRANSFER_NO_DEVICE: st = Status::NoDevice; break;
    case LIBUSB_TRANSFER_CANCELLED: st = Status::Cancelled; break;
    default: st = Status::Failed; break;   // error, timed out, stall, overflow
    }
    const int* packets = nullptr;
    if (xfr->num_iso_packets > 0) {
        for (int i = 0; i < xfr->num_iso_packets; ++i)
            self.packetLengths_[size_t(i)] = xfr->iso_packet_desc[i].status == LIBUSB_TRANSFER_COMPLETED
                                                 ? int(xfr->iso_packet_desc[i].actual_length)
                                                 : -1;
        packets = self.packetLengths_.data();
    }
    const Completion c{s.in, s.index, st, s.data.data(), xfr->actual_length, packets, now};
    self.sink_->completed(c);
}

ObUsb::Status LibusbObUsb::pump(int timeout_ms) {
    timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    errno = 0;
    const int rc = libusb_handle_events_timeout_completed(ctx_, &tv, nullptr);
    const int e = errno;
    if (rc == 0 || rc == LIBUSB_ERROR_INTERRUPTED) return Status::Ok;
    return obClassifyUsbError(rc, e);
}

void LibusbObUsb::wake() {
    std::lock_guard<std::mutex> l(ctxMutex_);
    if (ctx_) libusb_interrupt_event_handler(ctx_);
}

void LibusbObUsb::close() {
    sink_ = nullptr;
    bool leak = false;
    if (h_) {
        // Overwitch's stop_v2_v3: handle what is still in flight (here cancelled first), for up to a second.
        for (Slot& s : slots_)
            if (s.xfr) libusb_cancel_transfer(s.xfr);
        const double end = seconds() + 1.0;
        while (inFlight_ > 0 && seconds() < end) {
            timeval tv{0, 100000};
            libusb_handle_events_timeout_completed(ctx_, &tv, nullptr);
        }
        leak = inFlight_ > 0;   // a transfer libusb never gave back must not be freed under it
        if (leak)
            if (Log* l = Log::global())
                l->rt("Overbridge: %d USB transfer(s) never came back from libusb; this device cannot stream again "
                      "until bridged restarts", inFlight_);
        for (int i : claimed_) libusb_release_interface(h_, i);
        for (int i : detached_) libusb_attach_kernel_driver(h_, i);
        libusb_close(h_);
        h_ = nullptr;
    }
    claimed_.clear();
    detached_.clear();
    if (!leak) {
        for (Slot& s : slots_)
            if (s.xfr) libusb_free_transfer(s.xfr);
        slots_.clear();
    }
    inFlight_ = 0;
    std::lock_guard<std::mutex> l(ctxMutex_);
    if (ctx_ && !leak) libusb_exit(ctx_);
    ctx_ = nullptr;
}

DeviceMatcher overbridgeMatcher() {
    DeviceMatcher m;
    m.kind = "overbridge";
    m.matches = [](const UsbDeviceInfo& u) { return obServes(u); };
    m.make = [](const UsbDeviceInfo& u, const DeviceConfig& c) -> std::unique_ptr<Backend> {
        // The experimental in-flight knobs (ruling 60): 0 = not set, the back end's default.
        return makeOverbridgeBackend(u, c.profile, std::make_unique<LibusbObUsb>(u), {},
                                     ObFlight{c.usb_in_flight, c.usb_out_flight});
    };
    return m;
}

} // namespace bridge
