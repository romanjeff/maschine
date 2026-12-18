// The libusb side of the Overbridge back end, and its DeviceMatcher. In bridged only (the tests have no libusb).
//
// Derived from Overwitch (https://github.com/dagargo/overwitch, commit 2412fe69497d0ded49c1536dc434df18d21be65d),
// src/engine.c: usb_init_v2, usb_init_v3, ow_engine_init_control_v3, ow_engine_load_overbridge_name,
// usb_shutdown_v2/v3. Copyright (C) 2019 Stefan Rehm, (C) 2021 David García Goñi, (C) 2026 Ladislav Rauch,
// (C) 2026 Zach Denton, under the MIT licence whose permission notice is in LICENSE-Overwitch-engine-MIT (it applies
// to the portions from engine.c); this file as a whole is GPLv3 as all of bridge/daemon/.
//
// Interfaces (R38): only the two Overbridge audio interfaces are claimed (v2 / 2.1: 1 alt 3 IN, 2 alt 3 OUT; v3: 3 and
// 4, alt 1). Unlike Overwitch's v2 path, nothing is detached for libusb_set_configuration(): the configuration is
// set only if it is not 1 already (Overwitch's own v3 rule), so the boxes' MIDI interface, which snd-usb-audio holds
// for Maschine, is never touched. A v3 audio interface held by a kernel driver is detached only if it is not of the
// audio class (a MIDI or audio interface is refused instead), and given back on close().
#pragma once

#include "daemon/Matcher.h"
#include "daemon/OverbridgeBackend.h"

#include <atomic>
#include <mutex>
#include <vector>

struct libusb_context;
struct libusb_device_handle;
struct libusb_transfer;

namespace bridge {

class LibusbObUsb : public ObUsb {
public:
    explicit LibusbObUsb(const UsbDeviceInfo& u) : info_(u) {}
    ~LibusbObUsb() override;

    Status open(const ObDevice&, const Plan&, Sink*, std::string& why) override;
    uint8_t* buffer(bool in, int slot) override;
    Status submit(bool in, int slot) override;
    Status pump(int timeout_ms) override;
    void wake() override;
    void close() override;

private:
    struct Slot {
        LibusbObUsb* self;
        bool in;
        int index;
        libusb_transfer* xfr = nullptr;
        std::vector<uint8_t> data;
    };
    static void callback(libusb_transfer*);
    Status claim(int interface, int alt, std::string& why);
    bool controlInit(std::string& why);

    const UsbDeviceInfo info_;
    Plan plan_;
    Sink* sink_ = nullptr;
    libusb_context* ctx_ = nullptr;
    libusb_device_handle* h_ = nullptr;
    std::mutex ctxMutex_;                 // wake() against close(): the context lives until close() is done
    std::vector<Slot> slots_;             // IN slots first, then OUT
    std::vector<int> packetLengths_;      // scratch for a completion (callbacks run one at a time)
    std::vector<int> claimed_, detached_;
    int inFlight_ = 0;
};

// kind "overbridge": Elektron devices in the table with Overbridge 2, 2.1 or 3 (ObDevices.h).
DeviceMatcher overbridgeMatcher();

} // namespace bridge
