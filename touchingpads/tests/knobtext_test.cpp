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

} // namespace

int main()
{
    bankLetters();
    printf("knobtext_test: %d failed\n", checkFailures);
    return checkExit();
}
