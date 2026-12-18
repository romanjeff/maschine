#include "core/SavedPlace.h"

#include <algorithm>
#include <string>
#include <utility>

namespace touchingpads {

namespace {

void putLength(std::vector<uint8_t> &out, size_t length)
{
    for (int shift = 0; shift < 32; shift += 8)
        out.push_back(static_cast<uint8_t>(length >> shift));
}

/// Reads a length and then that many bytes, if they are there and not over the limit.
bool takeText(std::span<const uint8_t> &bytes, size_t limit, std::string &text)
{
    if (bytes.size() < 4)
        return false;
    const uint32_t length = static_cast<uint32_t>(bytes[0]) | static_cast<uint32_t>(bytes[1]) << 8
                            | static_cast<uint32_t>(bytes[2]) << 16 | static_cast<uint32_t>(bytes[3]) << 24;
    bytes = bytes.subspan(4);
    if (length > limit || length > bytes.size())
        return false;
    text.assign(reinterpret_cast<const char *>(bytes.data()), length);
    bytes = bytes.subspan(length);
    return true;
}

} // namespace

std::vector<uint8_t> encodeTail(const SavedTail &tail)
{
    const bool placeFits = tail.place.port.size() <= kMaxPortBytes && tail.place.channel < 16;
    const SavedPlace place = placeFits && !tail.place.empty() ? tail.place : SavedPlace{};
    const std::string &preset = tail.preset.size() <= kMaxPresetBytes ? tail.preset : std::string();
    std::vector<uint8_t> out;
    putLength(out, place.port.size());
    out.insert(out.end(), place.port.begin(), place.port.end());
    out.push_back(place.channel);
    putLength(out, preset.size());
    out.insert(out.end(), preset.begin(), preset.end());
    return out;
}

bool decodeTail(std::span<const uint8_t> bytes, SavedTail &tail)
{
    SavedTail read;
    if (!takeText(bytes, kMaxPortBytes, read.place.port) || bytes.empty() || bytes[0] > 15)
        return false;
    read.place.channel = bytes[0];
    bytes = bytes.subspan(1);
    if (read.place.empty())
        read.place.channel = 0;
    if (!takeText(bytes, kMaxPresetBytes, read.preset))
        return false;
    tail = std::move(read);
    return true;
}

std::string placeText(const SavedPlace &place, bool connected)
{
    std::string text = place.port;
    std::replace_if(text.begin(), text.end(), [](char c) { return c < 32 || c > 126; }, '?');  // all ASCII now
    if (text.size() > kMaxShownPort)  // the end of the name goes, not the channel or the state of the port
        text = text.substr(0, kMaxShownPort - 3) + "...";
    text += " ch " + std::to_string(place.channel + 1);
    return connected ? text : text + " (not connected)";
}

} // namespace touchingpads
