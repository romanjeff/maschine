// What sysfs says about USB devices and the ALSA cards on them, read from files only: no device is opened and no
// USB request is made (R47). The kernel reads a device's descriptors once when it enumerates it; sysfs shows those.
//
//   <root>/class/sound/card<N>/device   -> the USB interface snd-usb-audio bound the card to, e.g.
//                                          .../usb1/1-2/1-2:1.0; its parent folder (1-2) is the USB device
//   <root>/class/sound/card<N>/id       the card's id ("bento")
//   <device>/idVendor, idProduct        hex, "368e"
//   <device>/serial, product            the string descriptors (missing if the device has none)
//   <device>/busnum, devnum, devpath    decimal; devpath is the port path ("2", "1.4")
//   <device>/<name>:<config>.<n>/bInterfaceClass, bInterfaceSubClass   hex; 01/02 is USB Audio Class streaming
//   <root>/bus/usb/devices/*            every USB device and interface (links)
//
// `root` is "/sys" in bridged; the tests build a fake tree in a temporary folder.
#pragma once

#include "daemon/Matcher.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bridge {

struct UsbSysfsDevice {
    std::string dir;   // its folder (links resolved)
    uint16_t vid = 0, pid = 0;
    std::string serial, product, devpath;
    int bus = 0, address = 0;
    bool has_audio_class = false;       // an interface of class 1
    bool has_audio_streaming = false;   // an interface of class 1, subclass 2 (audio streaming)
};

struct UsbSoundCard {
    int card = -1;    // ALSA card index: hw:<card>
    std::string id;   // the card's id
    UsbSysfsDevice usb;
};

// Every ALSA card that sits on a USB device, by card index. Cards on anything else (PCI, platform) are left out.
std::vector<UsbSoundCard> usbSoundCards(const std::string& root = "/sys");

// The card of `u` in `cards`: the one at u's bus and address with u's vid:pid; else, if u has a serial, the one with
// u's vid:pid and serial (a replug moves the address). Index into `cards`, -1 if none.
int findUsbSoundCard(const std::vector<UsbSoundCard>& cards, const UsbDeviceInfo& u);

// The USB device at bus/address (from <root>/bus/usb/devices). False if there is none.
bool usbDeviceFromSysfs(const std::string& root, int bus, int address, UsbSysfsDevice& out);

} // namespace bridge
