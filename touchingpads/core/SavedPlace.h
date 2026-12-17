// What a project keeps besides the knobs: where the Sound's notes went, and the text of the preset.
// No VST3 here: the plug-in hands over the bytes that follow the knobs.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace touchingpads {

/// The port is kept by name, because port numbers are only good for as long as the process lives.
struct SavedPlace {
    std::string port;      // empty: not known
    uint8_t channel = 0;   // 0-15, 0 if not known
    bool empty() const { return port.empty(); }
    bool operator==(const SavedPlace &) const = default;
};

/// The part of the state after the knobs. Version 1 of the state:
///     uint32 length, then the port name in UTF-8 | uint8 channel (0-15) | uint32 length, then the preset text
/// All numbers are little-endian. The preset text is not used yet: it is kept, so that a project saved by a later
/// plug-in of version 1 loses nothing when this one saves it again.
struct SavedTail {
    SavedPlace place;
    std::string preset;
};

constexpr size_t kMaxPortBytes = 256;
constexpr size_t kMaxPresetBytes = 64 * 1024;
constexpr size_t kMaxTailBytes = 4 + kMaxPortBytes + 1 + 4 + kMaxPresetBytes;
/// The Output knob has room for 127 characters; the name may take 100 of them.
constexpr size_t kMaxShownPort = 100;

/// A port name or preset text that is too long is left out: the state must always be one that can be loaded.
std::vector<uint8_t> encodeTail(const SavedTail &tail);

/// False if the bytes end early, a length is over its limit or the channel is over 15; `tail` is then not changed.
/// Bytes after the end are ignored.
bool decodeTail(std::span<const uint8_t> bytes, SavedTail &tail);

/// What the Output knob shows. Anything but printable ASCII in the name is shown as '?', and a long name is shortened at its end.
std::string placeText(const SavedPlace &place, bool connected);

} // namespace touchingpads
