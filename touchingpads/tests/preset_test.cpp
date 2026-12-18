// The preset format: what is read, what is refused and with which message, and what the knobs then send.
// No plug-in and no SDK here, so the program also builds natively with an address sanitizer.
#include "core/Preset.h"
#include "core/SavedPlace.h"
#include "tests/Check.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace touchingpads;

namespace {

constexpr Destination kPlace{2, 9};

const std::string kExample = R"(name = Peak
pressure = poly            # poly, channel, or cc 74
program send = no
bank = none                # none, direct 8 (CC 0 = bank), cc32 4 (CC 0 = 0, CC 32 = bank + 1)
setup = cc 31 6            # optional, repeatable, sent when the preset loads
knob = Cutoff | cc 29 61 | 0-255
knob = Wave | cc 70 | 0-127
knob = Name | nrpn 1 20 | 0-127 | ch 14 | off, on
)";

/// The preset, or an empty one after a failed check.
Preset parsed(const std::string &text)
{
    std::string error;
    const std::optional<Preset> preset = parsePreset(text, error);
    CHECK(preset.has_value());
    if (!preset)
        printf("  %s\n", error.c_str());
    return preset.value_or(Preset{});
}

/// The text is refused, and the message begins with `start` and contains `word`.
void refused(const std::string &text, const std::string &start, const std::string &word)
{
    std::string error;
    const bool ok = !parsePreset(text, error) && error.starts_with(start) && error.find(word) != std::string::npos;
    CHECK(ok);
    if (!ok)
        printf("  expected '%s...%s', got '%s' for: %.60s\n", start.c_str(), word.c_str(), error.c_str(), text.c_str());
}

/// One line after the name, so it is line 2.
void lineRefused(const std::string &line, const std::string &word) { refused("name = X\n" + line + "\n", "line 2: ", word); }

Knob knobOf(const std::string &value)
{
    const Preset preset = parsed("name = X\nknob = " + value + "\n");
    CHECK(preset.knobs.size() == 1);
    return preset.knobs.empty() ? Knob{} : preset.knobs[0];
}

bool sends(const Knob &knob, double normalized, int channel, std::initializer_list<std::pair<int, int>> expected)
{
    std::vector<MidiMsg> out;
    knobMessages(knob, normalized, kPlace, out);
    return std::equal(out.begin(), out.end(), expected.begin(), expected.end(), [&](const MidiMsg &m, const auto &e) {
        return m.port == kPlace.port && m.status == (0xB0 | channel) && m.d1 == e.first && m.d2 == e.second;
    });
}

void readsTheExample()
{
    const Preset p = parsed(kExample);
    CHECK(p.name == "Peak" && p.pressure == Mode::Poly && !p.programSend && p.bankKind == kBankNone);
    CHECK(p.setup == (std::vector<std::array<uint8_t, 2>>{{31, 6}}));
    CHECK(p.text == kExample);
    CHECK(p.knobs.size() == 3);
    if (p.knobs.size() != 3)
        return;
    const Knob &cutoff = p.knobs[0], &wave = p.knobs[1], &last = p.knobs[2];
    CHECK(cutoff.name == "Cutoff" && cutoff.cc == 29 && cutoff.cc2 == 61 && cutoff.min == 0 && cutoff.max == 255);
    CHECK(cutoff.nrpnMsb == -1 && cutoff.nrpnLsb == -1 && cutoff.channel == -1 && cutoff.values.empty());
    CHECK(wave.name == "Wave" && wave.cc == 70 && wave.cc2 == -1 && wave.max == 127);
    CHECK(last.name == "Name" && last.cc == -1 && last.cc2 == -1 && last.nrpnMsb == 1 && last.nrpnLsb == 20);
    CHECK(last.channel == 13);  // written from 1, kept from 0
    CHECK(last.values == (std::vector<std::string>{"off", "on"}));
}

void otherKeys()
{
    const Preset least = parsed("name = X");  // no line end, and nothing else
    CHECK(least.pressure == Mode::Channel && least.pressureCc == 74 && !least.programSend);
    CHECK(least.bankKind == kBankNone && least.setup.empty() && least.knobs.empty());
    CHECK(least.programCount == 128);

    // Any order, capitals, tabs, and more or fewer spaces.
    const Preset p = parsed("\n  # a comment\nKNOB=A|CC 7|1 - 20\nBank\t=\tDirect  4\nsetup = cc 0 3\nsetup = cc 99 127\n"
                            "pressure = CC 11\nProgram Send = YES\n\nname = F# = | ok\n");
    CHECK(p.name == "F# = | ok");  // a # inside a word is part of the name
    CHECK(p.pressure == Mode::Cc && p.pressureCc == 11 && p.programSend && p.bankKind == kBankDirect && p.bankCount == 4);
    CHECK(p.setup == (std::vector<std::array<uint8_t, 2>>{{0, 3}, {99, 127}}));
    CHECK(p.knobs.size() == 1 && p.knobs[0].name == "A" && p.knobs[0].min == 1 && p.knobs[0].max == 20);
    const Preset cc32 = parsed("name = X\nbank = CC32  16\npressure = channel");
    CHECK(cc32.bankKind == kBankCc32 && cc32.bankCount == 16);
    const Preset one = parsed("name = X\nbank = direct 1");
    CHECK(one.bankKind == kBankDirect && one.bankCount == 1);
    CHECK(parsed("name = X\nbank = none").bankCount == 0);
    CHECK(parsed("name = X\nprograms = 64").programCount == 64);
    CHECK(parsed("name = X\nPrograms\t=  1\n").programCount == 1 && parsed("name = X\nprograms = 128").programCount == 128);

    // Two knobs may send the same CC.
    CHECK(parsed("name = X\nknob = A | cc 70 | 0-63\nknob = B | cc 70 | 64-127\n").knobs.size() == 2);
}

void lineEndsAndMarks()
{
    std::string windows = "\xEF\xBB\xBF";  // the mark that Notepad may put in front
    for (const char c : kExample)
        windows += c == '\n' ? std::string("\r\n") : std::string(1, c);
    const Preset p = parsed(windows);
    CHECK(p.name == "Peak" && p.knobs.size() == 3 && p.text == windows);
    CHECK(p.knobs.size() == 3 && p.knobs[2].values == (std::vector<std::string>{"off", "on"}));
    CHECK(parsed("# f\xC3\xBCr mich\nname = X\nbank = none # sch\xC3\xB6n\n").name == "X");  // comments may be in any language
    // Line ends of old Macs, and all kinds mixed.
    CHECK(parsed("# mine\rname = X\rknob = A | cc 70 | 0-127\r").knobs.size() == 1);
    refused("name = X\r\n\rbank = none\n\rbank = none", "line 5: ", "twice");
    refused(std::string("\xFF\xFEn\0a\0", 6), "", "UTF-8");  // saved as "Unicode"
}

void whatKnobsSend()
{
    const Knob cutoff = knobOf("Cutoff | cc 29 61 | 0-255");
    CHECK(sends(cutoff, 1.0, 9, {{29, 127}, {61, 64}}));
    CHECK(sends(cutoff, 0.0, 9, {{29, 0}, {61, 0}}));
    CHECK(sends(cutoff, 100.0 / 255, 9, {{29, 50}, {61, 0}}));
    CHECK(sends(cutoff, 101.0 / 255, 9, {{29, 50}, {61, 64}}));

    CHECK(sends(knobOf("N | nrpn 1 20 | 0-127"), 0.5, 9, {{99, 1}, {98, 20}, {6, 64}}));  // and never 38
    CHECK(sends(knobOf("N | nrpn 1 20 | 0-127 | ch 14"), 1.0, 13, {{99, 1}, {98, 20}, {6, 127}}));
    CHECK(sends(knobOf("N | cc 8 | 0-127 | ch 1"), 1.0, 0, {{8, 127}}));
    CHECK(sends(knobOf("N | cc 8 | 0-127 | ch 16"), 1.0, 15, {{8, 127}}));

    // Rounded, from min to max, and never outside.
    const Knob part = knobOf("N | cc 70 | 10-20");
    CHECK(sends(part, 0.0, 9, {{70, 10}}) && sends(part, 0.14, 9, {{70, 11}}) && sends(part, 0.16, 9, {{70, 12}}));
    CHECK(sends(part, 1.0, 9, {{70, 20}}) && sends(part, 7.0, 9, {{70, 20}}) && sends(part, -7.0, 9, {{70, 10}}));
    CHECK(sends(part, std::numeric_limits<double>::quiet_NaN(), 9, {{70, 10}}));

    std::vector<MidiMsg> out;
    knobMessages(part, 1.0, Destination{}, out);
    CHECK(out.empty());
    knobMessages(knobOf("N | cc 8 | 0-127 | ch 1"), 1.0, Destination{}, out);  // the port is unknown all the same
    CHECK(out.empty());
    knobMessages(part, 1.0, kPlace, out);
    knobMessages(part, 0.0, kPlace, out);
    CHECK(out.size() == 2);  // added to what is there
}

void namedValues()
{
    const Knob range = knobOf("Range | cc 37 | 63-66 | 16', 8', 4', 2'");
    CHECK(knobValue(range, 0.0) == 63 && knobText(range, 0.0) == "16'");
    CHECK(knobValue(range, 0.24) == 63 && knobText(range, 0.24) == "16'");
    CHECK(knobValue(range, 0.26) == 64 && knobText(range, 0.26) == "8'");
    CHECK(knobValue(range, 0.74) == 65 && knobText(range, 0.74) == "4'");
    CHECK(knobValue(range, 1.0) == 66 && knobText(range, 1.0) == "2'");
    CHECK(sends(range, 0.3, 9, {{37, 64}}));

    const Knob three = knobOf("Type | cc 5 | 0-127 | ch 2 | low, band, high");
    for (int i = 0; i <= 1000; ++i) {  // three equal steps, and text and value always change together
        const int step = std::min(2, i * 3 / 1000);
        CHECK(knobValue(three, i / 1000.0) == (step == 0 ? 0 : step == 1 ? 64 : 127));
        CHECK(knobText(three, i / 1000.0) == three.values[static_cast<size_t>(step)]);
    }
    // Names that look like channels.
    const Knob outputs = knobOf("Out | cc 5 | 0-1 | ch 1, ch 2");
    CHECK(outputs.channel == -1 && outputs.values.size() == 2 && knobText(outputs, 1.0) == "ch 2");

    const Knob plain = knobOf("N | cc 29 61 | 1-255");
    CHECK(knobText(plain, 0.0) == "1" && knobText(plain, 1.0) == "255");
}

void refusesWithTheLine()
{
    refused("", "", "name =");
    refused("pressure = poly\n", "", "name =");
    lineRefused("volume = 3", "'volume'");
    lineRefused("just some words", "=");
    const std::string longest(200, '\xC3');  // every message fits a log line, also with both explanations
    for (const std::string &line : {longest + " #", longest + " = 1 #", "knob = " + longest + " | cc 1 | 0-1 #",
                                    "knob = A | cc 1 | 0-1 | " + longest + " #", "knob = A | " + longest + " | 0-1 #"}) {
        std::string error;
        CHECK(!parsePreset(std::string(5000, '\n') + line, error) && error.size() <= 170);
    }
    lineRefused("name = Y", "twice");
    refused("name = X\nbank = none\n\nbank = none\n", "line 4: ", "twice");
    refused("name =\n", "line 1: ", "name");
    refused("name = " + std::string(25, 'n'), "line 1: ", "24");
    CHECK(parsed("name = " + std::string(24, 'n')).name.size() == 24);
    refused("name = Caf\xC3\xA9\n", "line 1: ", "letters");
    lineRefused("pressure = loud", "poly");
    lineRefused("pressure = cc", "poly");
    lineRefused("pressure = cc 128", "127");
    lineRefused("program send = maybe", "yes");
    for (const char *bank : {"bank = spread 8", "bank = direct", "bank = direct 0", "bank = direct 17", "bank = cc32",
                             "bank = cc32 0", "bank = cc32 17", "bank = cc32 -1", "bank = cc32 4 4", "bank = cc 32 4",
                             "bank = direct x", "bank = 4"})
        lineRefused(bank, "bank must be none, direct N or cc32 N, with N from 1 to 16 banks");
    for (const char *programs : {"programs = 0", "programs = 129", "programs = x", "programs =", "programs = 64 64",
                                 "programs = -1", "programs = 6x"})
        lineRefused(programs, "programs must be a number from 1 to 128");
    refused("name = X\nprograms = 64\nprograms = 64\n", "line 3: ", "twice");
    lineRefused("program = 3", "the keys are name, pressure, program send, programs, bank, setup and knob");
    lineRefused("setup = cc 31", "cc 31 6");
    lineRefused("setup = cc 31 128", "127");
    lineRefused("setup = cc 120 0", "120");
    CHECK(parsed("name = X\nsetup = cc 119 0\nsetup = cc 38 0\nsetup = cc 6 0").setup.size() == 3);

    lineRefused("knob = | cc 70 | 0-127", "name");
    lineRefused("knob = cc 70 | 0-127", "range");
    lineRefused("knob = Wave", "|");
    lineRefused("knob = Wave | cc 70", "range");
    lineRefused("knob = Wave | cc 70 |", "range");
    lineRefused("knob = Wave | cc | 0-127", "cc 70");
    lineRefused("knob = Wave | cc 1 2 3 | 0-127", "cc 70");
    lineRefused("knob = Wave | note 5 | 0-127", "cc 70");
    lineRefused("knob = Wave | nrpn 1 | 0-127", "nrpn 1 20");
    lineRefused("knob = Wave | nrpn 1 128 | 0-127", "127");
    lineRefused("knob = Wave | cc 128 | 0-127", "128");
    lineRefused("knob = Wave | cc 99999999999999999999 | 0-127", "127");
    lineRefused("knob = Wave | cc -5 | 0-127", "-5");
    lineRefused("knob = Wave | cc 29 29 | 0-127", "different");
    lineRefused("knob = Wave | cc 70 | 0-128", "127");
    lineRefused("knob = Wave | nrpn 1 2 | 0-255", "127");
    lineRefused("knob = Wave | cc 29 61 | 0-256", "255");
    lineRefused("knob = Wave | cc 70 | 127-0", "smaller");
    lineRefused("knob = Wave | cc 70 | 5-5", "smaller");
    lineRefused("knob = Wave | cc 70 | -5-5", "range");
    lineRefused("knob = Wave | cc 70 | 0-127 | ch 0", "16");
    lineRefused("knob = Wave | cc 70 | 0-127 | ch 17", "16");
    // Neither a channel nor names: the message shows the field and both ways to write it.
    for (const char *field : {"on", "off on", "ch14", "channel 14", "ch 1 4", ""}) {
        const std::string line = std::string("knob = Wave | cc 70 | 0-127 | ") + field;
        for (const std::string &rest : {std::string(), std::string(" | off, on")}) {
            lineRefused(line + rest, std::string("'") + field + "' ");
            lineRefused(line + rest, "'ch 14'");
            lineRefused(line + rest, "commas, as in 'off, on'");
        }
    }
    lineRefused("knob = Wave | cc 70 | 0-127 | ch 3 | on", "'on' ");
    for (const char *names : {"off,, on", "off, on,", "off,", ", on"})
        lineRefused(std::string("knob = Wave | cc 70 | 0-1 | ") + names, "comma too many");
    lineRefused("knob = Wave | cc 29,61 | 0-255", "space");
    lineRefused("knob = Wave | cc 29, 61 | 0-255", "space");
    lineRefused("knob = Wave | nrpn 1,20 | 0-127", "space");
    lineRefused("setup = cc 31,6", "space");
    for (const char *comma : {"knob = Wave | cc 70, | 0-127", "knob = Wave | cc 29,61 | 0-255", "setup = cc 31, 6"})
        lineRefused(comma, "use spaces instead of commas");
    lineRefused("= 3", "before the '='");

    // A # after a space starts a comment, also where a name was meant to go on.
    const std::string comment = "everything after ' #' is a comment";
    lineRefused("knob = Osc #1 | cc 70 | 0-127", "name");
    lineRefused("knob = Osc #1 | cc 70 | 0-127", comment);
    lineRefused("knob = Osc | cc 70 # | 0-127", comment);
    lineRefused("pressure = loud # very", comment);
    refused("name = Synth #2\n", "line 1: ", "name");
    refused("name = Synth #2\n", "line 1: ", comment);
    refused("name = # none yet\n", "line 1: ", comment);
    CHECK(parsed("name = C#2\nknob = Osc#1 | cc 70 | 0-1 | off, on # a comment\n").knobs.size() == 1);
    std::string error;
    CHECK(!parsePreset("name = X\npressure = loud\n", error) && error.find('#') == std::string::npos);
    lineRefused("knob = Wave | cc 70 | 0-1 | a, b, c", "more names");
    for (const char *names : {"ch 14 off, on", "CH 14  off, on", "ch 99 off, on"})  // a | is missing after the channel
        lineRefused(std::string("knob = Wave | cc 70 | 0-127 | ") + names, "there is a | missing after the channel");
    CHECK(knobOf("Out | cc 5 | 0-1 | off, ch 2 on").values.size() == 2);
    CHECK(knobOf("Out | cc 5 | 0-1 | ch one a, b").values.size() == 2);
    lineRefused("knob = Wave | cc 70 | 0-127 | off, on | ch 3", "order");
    lineRefused("knob = Wave | cc 70 | 0-127 | ch 3 | off, on | x", "order");
    lineRefused("knob = Fifteen letters | cc 70 | 0-127", "14");
    lineRefused("knob = W\xC3\xA4rme | cc 70 | 0-127", "letters");
    lineRefused("knob = A\tB | cc 70 | 0-127", "letters");
    lineRefused("knob = Wave | cc 70 | 0-127 | off, fifteen letters", "14");
    CHECK(knobOf("Fourteen chars | cc 70 | 0-127").name.size() == 14);

    for (const int cc : {0, 32, 38, 96, 97, 98, 99, 100, 101, 120, 123, 127}) {
        const std::string n = std::to_string(cc);
        lineRefused("knob = Wave | cc " + n + " | 0-127", "CC " + n);
        lineRefused("knob = Wave | cc 29 " + n + " | 0-255", "CC " + n);
        lineRefused("pressure = cc " + n, "CC " + n);
    }
    // CC 6 is an ordinary knob on a synth without NRPN. With an NRPN knob in the preset it is refused, in any order.
    const std::string six = "knob = Env | cc 6 | 0-127\n", nrpn = "knob = N | nrpn 1 2 | 0-127\n";
    CHECK(sends(knobOf("Env | cc 6 | 0-127"), 1.0, 9, {{6, 127}}));
    refused("name = X\n" + six + nrpn, "line 2: ", "nrpn");
    refused("name = X\n" + nrpn + "\n" + six, "line 4: ", "nrpn");
    refused("name = X\n" + six + six + nrpn, "line 2: ", "nrpn");
    lineRefused("knob = Wave | cc 6 29 | 0-255", "CC 6");
    lineRefused("knob = Wave | cc 29 6 | 0-255", "CC 6");
    lineRefused("pressure = cc 6", "CC 6");
    for (const int cc : {98, 99, 100, 101}) {  // they choose what CC 6 changes
        const std::string setup = "setup = cc " + std::to_string(cc) + " 1\n";
        refused("name = X\n" + setup + six, "line 3: ", "setup");
        refused("name = X\n" + six + setup, "line 2: ", "setup");
    }
    CHECK(parsed("name = X\nsetup = cc 97 1\n" + six).knobs.size() == 1);
    for (const int cc : {1, 5, 7, 31, 33, 37, 39, 95, 102, 119})
        CHECK(knobOf("N | cc " + std::to_string(cc) + " | 0-127").cc == cc);

    std::string many = "name = X\n";
    for (int i = 0; i < 24; ++i)
        many += "knob = K | cc 70 | 0-127\n";
    CHECK(parsed(many).knobs.size() == 24);
    refused(many + "knob = K | cc 70 | 0-127\n", "line 26: ", "24");

    std::string setups = "name = X\n";
    for (int i = 0; i < 32; ++i)
        setups += "setup = cc 31 6\n";
    CHECK(parsed(setups).setup.size() == 32);
    refused(setups + "setup = cc 31 6\n", "line 34: ", "32");

    std::string big = "name = X\n#";
    big.resize(kMaxPresetBytes, 'x');
    CHECK(parsed(big).name == "X");
    refused(big + "x", "", "64");
}

/// A file that stops anywhere. What is left of the last line may be a valid line by itself, such as 0-12 for 0-127;
/// everything else is refused with that line's number.
void cutOff()
{
    refused("name = Peak\nknob = Cutoff | cc 29 6", "line 2: ", "range");
    const std::string line = "knob = Name | nrpn 1 20 | 0-127 | ch 14 | off, on";
    for (size_t n = 1; n < line.size(); ++n) {
        const std::string cut = line.substr(0, n);
        const bool valid = cut.ends_with("| 0-1") || cut.ends_with("| 0-12") || cut.ends_with("| 0-127")
                           || cut.ends_with("| 0-127 ") || cut.ends_with("ch 1") || cut.ends_with("ch 14")
                           || cut.ends_with("ch 14 ") || cut.ends_with("off, o");
        std::string error;
        const bool read = parsePreset("name = X\n" + cut, error).has_value();
        CHECK(read == valid);
        CHECK(read || error.starts_with("line 2: "));
        if (read != valid)
            printf("  %s\n", cut.c_str());
    }
}

std::map<std::string, std::string> builtIn()
{
    std::map<std::string, std::string> files;
    for (const auto &entry : std::filesystem::directory_iterator(PRESETS)) {
        std::ifstream in(entry.path(), std::ios::binary);
        files[entry.path().filename().string()] = {std::istreambuf_iterator<char>(in), {}};
    }
    return files;
}

void builtInFiles(const std::map<std::string, std::string> &files)
{
    for (const char *name : {"peak.txt", "artemis.txt", "analog-four-mk2.txt", "syntakt.txt", "typhon.txt", "digitone-2.txt",
                             "tonverk.txt"})
        CHECK(files.contains(name));
    for (const auto &[file, text] : files) {
        printf("  %s\n", file.c_str());
        CHECK(text.find('\r') == std::string::npos);
        const Preset p = parsed(text);
        CHECK(p.knobs.size() == 24 && !p.programSend);
        std::vector<MidiMsg> out;
        for (const Knob &knob : p.knobs)
            for (int i = 0; i <= 255; ++i)
                knobMessages(knob, i / 255.0, kPlace, out);
        const bool noNrpn = file == "artemis.txt" || file == "typhon.txt";  // it would turn other knobs of the synth
        for (const MidiMsg &m : out) {
            CHECK(m.d1 < 120 && m.d2 < 128 && m.d1 != 38);
            CHECK(!noNrpn || m.d1 < 96 || m.d1 > 101);
        }
        for (const Knob &knob : p.knobs)  // it could move another synth on the same MIDI output
            CHECK(knob.channel == -1);
        // Knobs that are there as comments, to be put in by hand.
        for (size_t at = text.find("\n# knob = "); at != text.npos; at = text.find("\n# knob = ", at + 1))
            parsed("name = X\n" + text.substr(at + 3, text.find('\n', at + 1) - at - 3));
        // No knob twice.
        for (size_t a = 0; a < p.knobs.size(); ++a)
            for (size_t b = a + 1; b < p.knobs.size(); ++b)
                CHECK(p.knobs[a].name != p.knobs[b].name);
    }
    const auto preset = [&](const char *file) { return files.contains(file) ? parsed(files.at(file)) : Preset{}; };
    const auto hasHint = [&](const char *file, const char *hint) {
        return files.contains(file) && files.at(file).find(std::string("\n#   ") + hint) != std::string::npos;
    };
    CHECK(hasHint("peak.txt", "ModEnv1>Filter, LFO1>Filter: no effect in the middle"));
    CHECK(hasHint("peak.txt", "Osc1 to Osc3 Shape: neutral in the middle"));
    CHECK(hasHint("artemis.txt", "VCO Mix: both oscillators equal in the middle"));
    CHECK(hasHint("artemis.txt", "VCO2 Tune: not shifted in the middle"));
    const Preset artemis = preset("artemis.txt"), peak = preset("peak.txt");
    CHECK(artemis.pressure == Mode::Poly && artemis.bankKind == kBankDirect && artemis.bankCount == 8);
    CHECK(artemis.programCount == 64 && peak.programCount == 128);  // the Artemis ignores 64-127: tested 2026-12-17
    CHECK(artemis.setup == (std::vector<std::array<uint8_t, 2>>{{31, 6}}));
    CHECK(artemis.knobs.size() > 2 && sends(artemis.knobs[2], 1.0, 9, {{6, 127}}));  // the filter envelope amount
    CHECK(peak.pressure == Mode::Poly && peak.bankKind == kBankCc32 && peak.bankCount == 4 && peak.setup.empty());
    CHECK(!peak.knobs.empty() && sends(peak.knobs[0], 1.0, 9, {{29, 127}, {61, 64}}));
    CHECK(preset("analog-four-mk2.txt").pressure == Mode::Channel);
    const Preset syntakt = preset("syntakt.txt");
    CHECK(syntakt.pressure == Mode::Channel && syntakt.knobs.size() == 24);
    for (size_t i = 0; i < 8 && syntakt.knobs.size() == 24; ++i) {  // the row A-H, whole and on one page
        const Knob &knob = syntakt.knobs[8 + i];
        CHECK(knob.name == std::string("Syn ") + static_cast<char>('A' + i) && knob.cc == 17 + static_cast<int>(i));
    }

    // The three that follow: the numbers are written out, so a slip in the maker cannot hide in a loop.
    const auto has = [&](const char *file, const char *text) {
        return files.contains(file) && files.at(file).find(text) != std::string::npos;
    };
    const auto hasPair = [](const Preset &p) {  // a knob that is not one plain CC
        return std::any_of(p.knobs.begin(), p.knobs.end(), [](const Knob &k) { return k.cc2 != -1; });
    };
    const auto anyCc = [](const Preset &p, int cc) {
        return std::any_of(p.knobs.begin(), p.knobs.end(), [&](const Knob &k) { return k.cc == cc || k.cc2 == cc; });
    };
    const auto anyNrpn = [](const Preset &p) {
        return std::any_of(p.knobs.begin(), p.knobs.end(), [](const Knob &k) { return k.nrpnMsb != -1; });
    };

    // Each knob as the maker's own manual prints it: the name here, a CC, or an NRPN as MSB and LSB (cc = -1).
    struct Row { const char *name; int cc, msb, lsb; };
    const auto table = [&](const Preset &p, const std::vector<Row> &rows) {
        CHECK(p.knobs.size() == rows.size());
        for (size_t i = 0; i < rows.size() && i < p.knobs.size(); ++i) {
            const Knob &k = p.knobs[i];
            const bool ok = k.name == rows[i].name && k.cc == rows[i].cc && k.cc2 == -1 && k.nrpnMsb == rows[i].msb &&
                            k.nrpnLsb == rows[i].lsb && k.min == 0 && k.max == 127 && k.values.empty();
            if (!ok)
                printf("  knob %zu is %s, not %s\n", i + 1, k.name.c_str(), rows[i].name);
            CHECK(ok);
        }
    };
    const Preset typhon = preset("typhon.txt");
    table(typhon, {  // Typhon manual 4.2, p.23-24, "CC messages 4.2"
        {"Cutoff", 74, -1, -1}, {"Resonance", 71, -1, -1}, {"Filt EG Level", 6, -1, -1}, {"Filter FM", 4, -1, -1},
        {"Filt KeyTrk", 75, -1, -1}, {"Wave", 70, -1, -1}, {"Osc2 Tune", 77, -1, -1}, {"VCO Level", 76, -1, -1},
        {"Filt Attack", 8, -1, -1}, {"Filt Decay", 9, -1, -1}, {"Filt Sustain", 10, -1, -1}, {"Filt Release", 11, -1, -1},
        {"Amp Attack", 73, -1, -1}, {"Amp Decay", 80, -1, -1}, {"Amp Sustain", 79, -1, -1}, {"Amp Release", 72, -1, -1},
        {"Filt EG Time", 12, -1, -1}, {"Amp EG Time", 78, -1, -1}, {"HPF Cutoff", 81, -1, -1}, {"HPF Reso", 82, -1, -1},
        {"FX1 Mix", 85, -1, -1}, {"FX2 Mix", 91, -1, -1}, {"FX2 Feedback", 90, -1, -1}, {"Glide", 5, -1, -1}});
    CHECK(typhon.pressure == Mode::Channel && typhon.bankKind == kBankDirect && typhon.bankCount == 4 && !typhon.programSend);
    CHECK(typhon.knobs.size() == 24 && typhon.setup.empty() && !anyNrpn(typhon) && !hasPair(typhon));
    CHECK(anyCc(typhon, 6));  // CC 6 is the filter envelope level here: allowed without NRPN
    for (const int cc : {96, 97, 98, 99, 100, 101})
        CHECK(!anyCc(typhon, cc));
    CHECK(has("typhon.txt", "'VCO RESONANCE'") && has("typhon.txt", "taken as the filter's"));
    CHECK(has("typhon.txt", "Firmware 4.2") && has("typhon.txt", "older firmware has other"));
    CHECK(has("typhon.txt", "third-party information"));

    const Preset digitone = preset("digitone-2.txt");
    CHECK(digitone.pressure == Mode::Channel && digitone.bankKind == kBankNone && !digitone.programSend);
    CHECK(digitone.knobs.size() == 24 && digitone.setup.empty());
    table(digitone, {  // Digitone II manual OS 1.12, Appendix C, p.112-115: SYN page 1 is CC 40-47
        {"Cutoff", 16, -1, -1}, {"Flt F", 17, -1, -1}, {"Flt Env Depth", 24, -1, -1}, {"Overdrive", 81, -1, -1},
        {"Amp Attack", 84, -1, -1}, {"Amp Release", 88, -1, -1}, {"Delay Send", 30, -1, -1}, {"Reverb Send", 31, -1, -1},
        {"Syn A", 40, -1, -1}, {"Syn B", 41, -1, -1}, {"Syn C", 42, -1, -1}, {"Syn D", 43, -1, -1},
        {"Syn E", 44, -1, -1}, {"Syn F", 45, -1, -1}, {"Syn G", 46, -1, -1}, {"Syn H", 47, -1, -1},
        {"Flt Attack", 20, -1, -1}, {"Flt Decay", 21, -1, -1}, {"Flt Sustain", 22, -1, -1}, {"Flt Release", 23, -1, -1},
        {"Amp Decay", 86, -1, -1}, {"Amp Sustain", -1, 1, 33}, {"LFO1 Speed", 102, -1, -1}, {"LFO1 Depth", 109, -1, -1}});
    // The manual prints CC 86 for Amp Decay and Amp Sustain, and the run 84, 85, 86, _, 88 puts the misprint in the
    // Sustain row: Decay keeps CC 86, and Sustain is sent as NRPN 1/33.
    CHECK(!anyCc(digitone, 87));
    CHECK(has("digitone-2.txt", "Amp Sustain is sent as NRPN"));
    CHECK(has("digitone-2.txt", "A program change selects a pattern, not a sound"));
    CHECK(has("digitone-2.txt", "Users report that only channel pressure works"));

    const Preset tonverk = preset("tonverk.txt");
    CHECK(tonverk.pressure == Mode::Channel && tonverk.bankKind == kBankNone && !tonverk.programSend);
    CHECK(tonverk.knobs.size() == 24 && tonverk.setup.empty() && !anyNrpn(tonverk) && !hasPair(tonverk));
    // SRC 1 knobs A, B, C, E, F, G, H and SRC 2 knob A, together and in order on page 3. CC 19 (SRC 1 D) is a slot
    // on every machine, CC 27 (SRC 2 D) a slot on Wavefinder, SHAP on Grainer and A.DTN on Waveswarmer.
    table(tonverk, {  // Tonverk manual OS 1.5.1, Appendix D.1, p.131-133, the Audio tracks column
        {"Cutoff", 74, -1, -1}, {"Resonance", 75, -1, -1}, {"Flt Env Depth", 77, -1, -1}, {"Overdrive", 88, -1, -1},
        {"Amp Attack", 83, -1, -1}, {"Amp Release", 87, -1, -1}, {"Send 1", 44, -1, -1}, {"Send 2", 45, -1, -1},
        {"Src1 A", 16, -1, -1}, {"Src1 B", 17, -1, -1}, {"Src1 C", 18, -1, -1}, {"Src1 E", 20, -1, -1},
        {"Src1 F", 21, -1, -1}, {"Src1 G", 22, -1, -1}, {"Src1 H", 23, -1, -1}, {"Src2 A", 24, -1, -1},
        {"Flt Attack", 70, -1, -1}, {"Flt Decay", 71, -1, -1}, {"Flt Sustain", 72, -1, -1}, {"Flt Release", 73, -1, -1},
        {"Amp Decay", 85, -1, -1}, {"Amp Sustain", 86, -1, -1}, {"Pan", 10, -1, -1}, {"Send 3", 46, -1, -1}});
    CHECK(!anyCc(tonverk, 19) && !anyCc(tonverk, 27));
    CHECK(has("tonverk.txt", "Src2 D (CC 27)") && has("tonverk.txt", "SHAP on Grainer") &&
          has("tonverk.txt", "A.DTN on Waveswarmer") && has("tonverk.txt", "Src1 B is PLAY MODE"));
    CHECK(has("tonverk.txt", "A program change selects a pattern, not a sound"));
    CHECK(has("tonverk.txt", "Users report that only channel pressure works"));
    // Only the audio track's own knobs: no FX control channel, bus, send or mix track, and none on a channel of its own.
    for (const Preset *p : {&digitone, &tonverk})
        for (const Knob &knob : p->knobs)
            CHECK(knob.channel == -1 && knob.cc != 94);  // mute
    for (const Knob &knob : tonverk.knobs)
        CHECK(knob.cc != 47);  // FX routing (on the Digitone II, CC 47 is SYN knob H)
}

/// Damaged files in any way: no crash, and either a message or a preset within the limits.
void noMatterWhat(const std::map<std::string, std::string> &files)
{
    uint32_t seed = 12345;
    const auto next = [&] { return (seed = seed * 1664525u + 1013904223u) >> 8; };
    int read = 0, refusals = 0;
    for (int round = 0; round < 8000; ++round)
        for (const auto &[file, good] : files) {
            std::string text = good;
            for (int changes = 1 + static_cast<int>(next() % 4); changes > 0 && !text.empty(); --changes) {
                const size_t at = next() % text.size();
                switch (next() % 4) {
                case 0: text[at] = static_cast<char>(next()); break;
                case 1: text.erase(at, next() % 20); break;
                case 2: text.insert(at, text.substr(next() % text.size(), next() % 60)); break;
                default: text[at] = "|=#-, \n0"[next() % 8]; break;
                }
            }
            if (next() % 4 == 0)
                text.resize(next() % (text.size() + 1));
            std::string error;
            const std::optional<Preset> p = parsePreset(text, error);
            CHECK(p.has_value() == error.empty());
            CHECK(error.size() <= 170);  // with the file's name in front it still fits a log line of 199
            if (!p) {
                ++refusals;
                continue;
            }
            ++read;
            CHECK(!p->name.empty() && p->name.size() <= kMaxPresetName && p->knobs.size() <= kMaxKnobs);
            for (const Knob &k : p->knobs) {
                CHECK(!k.name.empty() && k.name.size() <= kMaxKnobName && k.min < k.max && k.channel < 16);
                std::vector<MidiMsg> out;
                for (const double v : {0.0, 0.3, 1.0}) {
                    knobMessages(k, v, kPlace, out);
                    CHECK(!knobText(k, v).empty());
                }
                for (const MidiMsg &m : out)
                    CHECK(m.d1 < 120 && m.d2 < 128);
            }
        }
    printf("  damaged files: %d read, %d refused\n", read, refusals);
    CHECK(read > 100 && refusals > 100);
}

} // namespace

int main()
{
    readsTheExample();
    otherKeys();
    lineEndsAndMarks();
    whatKnobsSend();
    namedValues();
    refusesWithTheLine();
    cutOff();
    const std::map<std::string, std::string> files = builtIn();
    builtInFiles(files);
    noMatterWhat(files);
    printf("preset_test: %d failed\n", checkFailures);
    return checkExit();
}
