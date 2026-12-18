// The Overbridge device table: which Elektron boxes bridged serves, their track layouts, and how those become a
// Backend's sources and destinations.
//
// Derived from Overwitch (https://github.com/dagargo/overwitch, commit 2412fe69497d0ded49c1536dc434df18d21be65d):
// res/devices.json and src/overwitch.{h,c}, Copyright (C) 2022 David García Goñi <dagargo@gmail.com>, GPLv3.
// The table itself is NOT retyped here: CMakeLists.txt reads the pinned devices.json (its sha256 is checked) and
// generates ObDeviceTable.inc from it at configure time, so it is exactly Overwitch's file.
//
// Names (obSources / obDestinations):
//  - runs of spaces collapse to one ("Track  1" -> "Track 1"), and a destination's " Input" is dropped;
//  - two neighbouring tracks "<X> L" and "<X> R" become one stereo source "<X>"; every other track is mono;
//  - needs_trig (core/Layout.h) is set on the destinations whose audio only sounds while the box triggers that track:
//    Analog Four MKII "Synth Track 1-4 Input" and Syntakt "Track 9-12 Input".
#pragma once

#include "core/Backend.h"
#include "daemon/Config.h"
#include "daemon/Matcher.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bridge {

constexpr uint16_t kElektronVid = 0x1935;          // Overwitch's ELEKTRON_VID
constexpr double kObRate = 48000.0;                // OB_SAMPLE_RATE

// Overwitch's ow_device_version_t: 1 isochronous 16/24-bit (not served), 2 interrupt 32-bit, 2.1 interrupt 24-bit in
// 3 or 4 bytes (Digitakt II, Digitone II), 3 isochronous 32-bit (Tonverk).
enum class ObVersion { V1, V2, V2_1, V3 };

struct ObTrack {
    const char* name;   // as in devices.json
    int size;           // bytes per sample on the wire
};

struct ObDevice {
    uint16_t pid;
    const char* name;
    ObVersion version;
    const ObTrack* inputs;    // host to device: the destinations, in frame order
    int input_count;
    const ObTrack* outputs;   // device to host: the sources, in frame order
    int output_count;
};

extern const char kObDevicesJsonSha256[];   // of the devices.json the table was generated from

int obDeviceCount();
const ObDevice& obDeviceAt(int i);
const ObDevice* obDeviceByPid(uint16_t pid);   // nullptr if not in the table

// The table entry for a USB device that bridged can serve: Elektron's vendor ID, a PID in the table, and Overbridge
// 2, 2.1 or 3. Otherwise nullptr, and `why` names the device by its product name and vid:pid.
const ObDevice* obDeviceFor(const UsbDeviceInfo&, std::string& why);
bool obServes(const UsbDeviceInfo&);   // obDeviceFor() != nullptr

std::vector<SourceInfo> obSources(const ObDevice&);
std::vector<SourceInfo> obDestinations(const ObDevice&);

// Frames per USB block: 7 for Overbridge 2 / 2.1 (OB2_FRAMES_PER_BLOCK), 6 per IN packet for 3.
int obFramesPerBlock(ObVersion);
// Blocks (v3: IN packets) per transfer for a profile (R37): v2 / 2.1 low 10, safe 24 (Overwitch's range is 6..24,
// its default 24). v3 always 24: Overwitch needs a multiple of 8 packets there (whole 48-frame OUT packets), and 24
// is the only size known to work with a Tonverk (Overwitch's USB captures).
int obBlocksPerTransfer(const ObDevice&, Profile);

// The Backend's description: name from the table, serial from the device, 48 kHz, sources and destinations as
// above, transfer_frames = blocks per transfer * frames per block (R36).
DeviceDescription obDescribe(const ObDevice&, const UsbDeviceInfo&, Profile);

} // namespace bridge
