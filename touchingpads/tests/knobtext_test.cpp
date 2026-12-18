// What the plug-in's knobs show as text, without the plug-in around it.
#include "plugin/KnobText.h"
#include "tests/Check.h"

#include <cstdio>
#include <optional>
#include <string>

namespace {

namespace tp = touchingpads;

/// The Bank knob shows letters, as the synths do, up to the preset's last bank.
void bankLetters()
{
    const auto bankText = [](const char *bank, int step) {
        std::string error;
        const std::optional<tp::Preset> preset = tp::parsePreset(std::string("name = X\nbank = ") + bank + "\n", error);
        CHECK(preset.has_value());
        return preset ? tp::knobTextOf(tp::kBank, tp::normalizedOf(step, 15), *preset) : std::string("?");
    };
    CHECK(bankText("none", 0) == "-" && bankText("none", 15) == "-");
    CHECK(bankText("direct 8", 0) == "A" && bankText("direct 8", 7) == "H" && bankText("direct 8", 15) == "H");
    CHECK(bankText("cc32 4", 1) == "B" && bankText("cc32 4", 3) == "D" && bankText("cc32 4", 9) == "D");
    CHECK(bankText("cc32 16", 15) == "P" && bankText("direct 1", 15) == "A");
    CHECK(tp::specOf(tp::kBank).steps + 1 == 16);  // the knob reaches all 16 banks
}

/// The Program knob shows the program that goes out, counted from 1: past the preset's last one it stays there.
void programNumbers()
{
    const auto programText = [](const char *lines, int step) {
        std::string error;
        const std::optional<tp::Preset> preset = tp::parsePreset(std::string("name = X\n") + lines, error);
        CHECK(preset.has_value());
        return preset ? tp::knobTextOf(tp::kProgram, tp::normalizedOf(step, 127), *preset) : std::string("?");
    };
    CHECK(programText("programs = 64\n", 100) == "64" && programText("programs = 64\n", 63) == "64");
    CHECK(programText("programs = 64\n", 62) == "63" && programText("programs = 64\n", 0) == "1");
    CHECK(programText("", 100) == "101" && programText("", 127) == "128");
    CHECK(tp::specOf(tp::kProgram).steps + 1 == 128);  // the knob keeps its 128 positions for every preset
}

} // namespace

int main()
{
    bankLetters();
    programNumbers();
    printf("knobtext_test: %d failed\n", checkFailures);
    return checkExit();
}
