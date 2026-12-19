// /ni/bridge/config.json, the source of truth for which devices bridged serves and how (ruling 25).
//
//   { "devices": [ { "match": "Syntakt", "enabled": true, "mode": "overbridge", "profile": "low",
//                    "sources": ["Main", "Track 1", "Track 2"], "name": "Syntakt" } ] }
//
// Elektron boxes in Overbridge mode all report the serial 000000000001: match them by product name, and two of the
// same model by product name and "port" (Config::find).
//
// Read with a small JSON reader of our own (objects, arrays, strings, numbers, booleans, null; no new dependency),
// which knows the line of every value, so that every message names a line.
//  - A file that is missing or is not valid JSON: no devices, one line.
//  - A device entry with an error: that device is disabled, with ONE line naming the line and the key; the other
//    devices run (Review Focus 5).
//  - An unknown key, anywhere it is not an error: one warning line each, never fatal.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace bridge {

enum class Profile { Low, Safe };

struct DeviceConfig {
    int line = 0;                       // line of the entry's '{'
    std::string match;                  // an exact serial, or a part of the product name (case matters); required
    std::string port;                   // optional: only the device on this USB port path ("1-1.4", as sysfs and
                                        // bridged's log name it); for two boxes of one model
    bool enabled = false;               // required
    std::string mode;                   // "overbridge" | "class-compliant" | "sim" (tests); required
    Profile profile = Profile::Low;     // "low" (default) | "safe"
    std::vector<std::string> sources;   // names of the sources in use; empty (default) = all
    std::string name;                   // display name in the segment, at most 47 bytes; empty = the device's own
    // Experimental (ruling 60), mode "overbridge", Overbridge 2 / 2.1 only: interrupt transfers kept in flight per
    // direction, 1 to 4; 0 = not set: the default, 1 and 1 as Overwitch. A value out of range or not a whole number
    // is a warning (the default is used), never an error: a typo in an experiment must not silence the device.
    int usb_in_flight = 0, usb_out_flight = 0;
    // mode "sim" only, for the tests of the supervisor:
    int sim_abort_after_ms = 0;         // > 0: the worker aborts this long after it started
    bool sim_ignore_sigterm = false;    // the worker does not stop on SIGTERM (only SIGKILL ends it)
    std::string error;                  // not empty: the entry is disabled because of this (already reported)

    bool matchesSerial(const std::string& serial) const { return !match.empty() && match == serial; }
    bool matchesProduct(const std::string& product) const {
        return !match.empty() && product.find(match) != std::string::npos;
    }
};

struct Config {
    std::vector<DeviceConfig> devices;
    // The entry for a device (ruling 54), the first of
    //  1. those with "port" equal to the device's port whose match is its serial or part of its product name;
    //  2. unless serial_shared (another plugged device reports the same serial, as all Elektron boxes in Overbridge
    //     mode do: 000000000001), those without "port" whose match is its serial;
    //  3. those without "port" whose match is part of its product name.
    // Entries with an error count too (the device is then disabled, never served by another entry).
    const DeviceConfig* find(const std::string& serial, const std::string& product, const std::string& port = "",
                             bool serial_shared = false) const;
};

using Report = std::function<void(const std::string&)>;

// `origin` starts every line ("config.json line 7: ...").
Config parseConfig(const std::string& text, const Report& report, const std::string& origin = "config.json");
// Reads the file; missing or unreadable: no devices, one line.
Config loadConfig(const std::string& path, const Report& report);

} // namespace bridge
