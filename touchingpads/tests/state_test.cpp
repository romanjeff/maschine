// What a project keeps besides the knobs: the bytes after them, and what a damaged or foreign state does to them.
// No plug-in and no SDK here, so the program also builds natively with an address sanitizer.
#include "core/SavedPlace.h"
#include "tests/Check.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace touchingpads;

namespace {

SavedTail tailOf(const char *port, int channel, const char *preset)
{
    return {{port, static_cast<uint8_t>(channel)}, preset};
}

std::vector<uint8_t> bytesOf(uint32_t portLength, const std::string &port, int channel, uint32_t presetLength,
                             const std::string &preset)
{
    std::vector<uint8_t> out;
    const auto put = [&](uint32_t n) {
        for (int shift = 0; shift < 32; shift += 8)
            out.push_back(static_cast<uint8_t>(n >> shift));
    };
    put(portLength);
    out.insert(out.end(), port.begin(), port.end());
    out.push_back(static_cast<uint8_t>(channel));
    put(presetLength);
    out.insert(out.end(), preset.begin(), preset.end());
    return out;
}

void roundTrip()
{
    const SavedTail tail = tailOf("Fake Synth", 9, "text\nof a later version");
    const std::vector<uint8_t> bytes = encodeTail(tail);
    SavedTail back = tailOf("old", 1, "old");
    CHECK(decodeTail(bytes, back));
    CHECK(back.place == tail.place && back.preset == tail.preset);

    // The layout is permanent: this is what any later version must still read.
    const std::vector<uint8_t> fixed{3, 0, 0, 0, 'A', 'B', 'C', 5, 2, 0, 0, 0, 'h', 'i'};
    CHECK(encodeTail(tailOf("ABC", 5, "hi")) == fixed);
    CHECK(encodeTail({}).size() == 9);  // no place, no text

    // Not known: no port, and then the channel means nothing.
    back = tailOf("old", 1, "old");
    CHECK(decodeTail(bytesOf(0, "", 7, 0, ""), back));
    CHECK(back.place.empty() && back.place.channel == 0 && back.preset.empty());
    SavedTail utf8 = tailOf("Synth \xC3\xA9\x01", 0, "");
    back = {};
    CHECK(decodeTail(encodeTail(utf8), back) && back.place == utf8.place);
}

void everyCutIsRefused()
{
    const std::vector<uint8_t> bytes = encodeTail(tailOf("Fake Synth", 9, "some preset text"));
    const SavedTail before = tailOf("kept", 3, "kept");
    for (size_t n = 0; n < bytes.size(); ++n) {
        SavedTail tail = before;
        CHECK(!decodeTail({bytes.data(), n}, tail));
        CHECK(tail.place == before.place && tail.preset == before.preset);
    }
    SavedTail tail;
    CHECK(decodeTail(bytes, tail));
    // Whatever follows the end is not looked at.
    std::vector<uint8_t> longer = bytes;
    longer.insert(longer.end(), {1, 2, 3, 255, 255, 255, 255});
    tail = {};
    CHECK(decodeTail(longer, tail) && tail.place.port == "Fake Synth" && tail.preset == "some preset text");
}

void limits()
{
    SavedTail tail;
    CHECK(decodeTail(bytesOf(256, std::string(256, 'p'), 15, 0, ""), tail) && tail.place.port.size() == 256);
    tail = tailOf("kept", 3, "kept");
    CHECK(!decodeTail(bytesOf(257, std::string(257, 'p'), 0, 0, ""), tail));
    CHECK(!decodeTail(bytesOf(0, "", 16, 0, ""), tail));    // not a channel
    CHECK(!decodeTail(bytesOf(1, "p", 255, 0, ""), tail));
    CHECK(tail.place.port == "kept" && tail.preset == "kept");

    CHECK(decodeTail(bytesOf(1, "p", 0, 65536, std::string(65536, 't')), tail) && tail.preset.size() == 65536);
    tail = tailOf("kept", 3, "kept");
    CHECK(!decodeTail(bytesOf(1, "p", 0, 65537, std::string(65537, 't')), tail));
    CHECK(tail.place.port == "kept" && tail.preset == "kept");

    // A length that promises more than there is, up to the most a uint32 can say.
    for (const uint32_t length : {100u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu}) {
        CHECK(!decodeTail(bytesOf(length, "ab", 0, 0, ""), tail));
        CHECK(!decodeTail(bytesOf(0, "", 0, length, "ab"), tail));
    }
    CHECK(kMaxTailBytes == encodeTail(tailOf(std::string(256, 'p').c_str(), 15, std::string(65536, 't').c_str())).size());

    // Saving never writes what cannot be loaded.
    SavedTail big = tailOf(std::string(257, 'p').c_str(), 4, "text");
    big.place.channel = 20;
    tail = {};
    CHECK(decodeTail(encodeTail(big), tail) && tail.place.empty() && tail.preset == "text");
    big = tailOf("p", 3, "");
    big.preset.assign(65537, 't');
    CHECK(decodeTail(encodeTail(big), tail) && tail.place.port == "p" && tail.preset.empty());
}

/// Damaged bytes in any way: no crash, and the answer is either a refusal or a tail within the limits.
void noMatterWhat()
{
    const std::vector<uint8_t> good = encodeTail(tailOf("Fake Synth", 9, "some preset text"));
    uint32_t seed = 12345;
    const auto next = [&] { return seed = seed * 1664525u + 1013904223u; };
    for (int round = 0; round < 20000; ++round) {
        std::vector<uint8_t> bytes = good;
        for (int changes = 1 + static_cast<int>(next() % 4); changes > 0; --changes)
            bytes[next() % bytes.size()] = static_cast<uint8_t>(next() >> 24);
        bytes.resize(next() % (bytes.size() + 1));
        SavedTail tail;
        if (decodeTail(bytes, tail))
            CHECK(tail.place.port.size() <= kMaxPortBytes && tail.place.channel < 16 && tail.preset.size() <= kMaxPresetBytes);
    }
    SavedTail tail;
    CHECK(!decodeTail({}, tail));
}

void shownText()
{
    CHECK(placeText({"Fake Synth", 7}, true) == "Fake Synth ch 8");
    CHECK(placeText({"Fake Synth", 7}, false) == "Fake Synth ch 8 (not connected)");
    CHECK(placeText({"Synth \xC3\xA9\n", 15}, true) == "Synth ??? ch 16");
    const std::string longest = placeText({std::string(256, 'p'), 15}, false);  // fits the Output knob, ending kept
    CHECK(longest.size() <= 127 && longest.ends_with("... ch 16 (not connected)"));
    CHECK(placeText({std::string(100, 'p'), 0}, true) == std::string(100, 'p') + " ch 1");
}

} // namespace

int main()
{
    roundTrip();
    everyCutIsRefused();
    limits();
    noMatterWhat();
    shownText();
    printf("state_test: %d failed\n", checkFailures);
    return checkExit();
}
