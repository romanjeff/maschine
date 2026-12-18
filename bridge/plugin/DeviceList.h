// The devices bridged serves now: one segment <shm_dir>/bridge-<serial> each. Outside process() only: it reads files.
#pragma once

#include <string>
#include <vector>

namespace bridge::receiver {

struct DeviceEntry {
    std::string serial;
    std::string name;   // the header's device name; empty if the file could not be read as a segment
};

// Every bridge-<serial> in shm_dir (not bridge-clock, not a half-made one), sorted by serial. Only the first bytes
// of each header are read (magic, version, name): a segment that fails BridgeClient's full check still shows here,
// and its status then says why it does not play.
std::vector<DeviceEntry> findDevices(const std::string& shm_dir);

} // namespace bridge::receiver
