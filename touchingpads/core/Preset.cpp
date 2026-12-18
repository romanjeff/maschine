#include "core/Preset.h"

#include "core/SavedPlace.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <utility>

namespace touchingpads {

namespace {

// The functions that read a part of the file return what is wrong with it, or "" if nothing is.

constexpr std::string_view kSpaces = " \t";
constexpr char kChannelOrNames[] = " is neither a channel, as in 'ch 14', nor names with commas, as in 'off, on'";
constexpr int kDataEntry = 6;  // the CC that carries the value of an NRPN
constexpr size_t kMaxSetup = 32;
constexpr char kSpaceNotComma[] = ": use spaces instead of commas";
constexpr char kTargets[] = "write what the knob sends as in 'cc 70', 'cc 29 61' or 'nrpn 1 20'";

std::string_view trim(std::string_view s)
{
    const size_t first = s.find_first_not_of(kSpaces);
    return first == s.npos ? std::string_view() : s.substr(first, s.find_last_not_of(kSpaces) - first + 1);
}

/// The parts between the separators, trimmed; at least one.
std::vector<std::string_view> split(std::string_view s, char separator)
{
    std::vector<std::string_view> parts;
    for (;;) {
        const size_t end = s.find(separator);
        parts.push_back(trim(s.substr(0, end)));
        if (end == s.npos)
            return parts;
        s.remove_prefix(end + 1);
    }
}

/// The words, in small letters.
std::vector<std::string> wordsOf(std::string_view s)
{
    std::vector<std::string> words;
    for (s = trim(s); !s.empty(); s = trim(s)) {
        const size_t end = std::min(s.find_first_of(kSpaces), s.size());
        std::string &word = words.emplace_back(s.substr(0, end));
        for (char &c : word)
            c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        s.remove_prefix(end);
    }
    return words;
}

/// A piece of the file for a message: short, and safe to print.
std::string shown(std::string_view s)
{
    std::string text(s.substr(0, 30));
    std::replace_if(text.begin(), text.end(), [](char c) { return c < 32 || c > 126; }, '?');
    return "'" + text + (s.size() > 30 ? "..." : "") + "'";
}

/// -1 if the text is not a whole number from 0 up, or has more digits than any number here needs.
int numberOf(std::string_view s)
{
    int n = 0;
    const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), n);
    return !s.empty() && s[0] != '-' && error == std::errc() && end == s.data() + s.size() ? n : -1;
}

std::string read7bit(std::string_view word, int &n)
{
    n = numberOf(word);
    return n >= 0 && n <= 127 ? "" : shown(word) + " is not a number from 0 to 127";
}

std::string readName(std::string_view text, const char *what, size_t limit, std::string &name)
{
    if (text.empty())
        return std::string("the name of the ") + what + " is missing";
    if (std::any_of(text.begin(), text.end(), [](char c) { return c < 32 || c > 126; }))
        return shown(text) + ": names can only have plain letters (no accents), digits, signs and spaces";
    if (text.size() > limit)
        return shown(text) + " is too long: the name of a " + what + " has at most " + std::to_string(limit)
               + " characters, this one has " + std::to_string(text.size());
    name = text;
    return "";
}

/// A CC that a knob or the pressure sends: none that has another meaning for the plug-in or for every synth.
std::string readCc(std::string_view word, int &cc)
{
    if (std::string wrong = read7bit(word, cc); !wrong.empty())
        return wrong;
    const std::string start = "CC " + std::to_string(cc);
    if (cc >= 120)
        return start + " is not a knob: 120 to 127 are commands such as All Notes Off";
    if (cc == 0 || cc == 32)
        return start + " cannot be used here: it selects banks";
    if (cc == kDataEntry || cc == 38 || (cc >= 96 && cc <= 101))
        return start + " cannot be used here: it is a part of NRPN messages";
    return "";
}

std::string readTarget(std::string_view text, Knob &knob)
{
    if (text.find(',') != text.npos)
        return shown(text) + kSpaceNotComma;
    const std::vector<std::string> words = wordsOf(text);
    std::string wrong;
    if (words.size() == 3 && words[0] == "nrpn") {
        if (wrong = read7bit(words[1], knob.nrpnMsb); wrong.empty())
            wrong = read7bit(words[2], knob.nrpnLsb);
        return wrong;
    }
    if (words.size() < 2 || words.size() > 3 || words[0] != "cc")
        return shown(text) + " is not clear: " + kTargets;
    if (words.size() == 2 && numberOf(words[1]) == kDataEntry) {  // parsePreset looks whether the preset has NRPNs
        knob.cc = kDataEntry;
        return "";
    }
    wrong = readCc(words[1], knob.cc);
    if (!wrong.empty() || words.size() == 2)
        return wrong;
    wrong = readCc(words[2], knob.cc2);
    return wrong.empty() && knob.cc == knob.cc2 ? "the two CCs of a pair must be different" : wrong;
}

std::string readRange(std::string_view text, Knob &knob)
{
    const std::vector<std::string_view> ends = split(text, '-');
    knob.min = numberOf(ends.front());
    knob.max = numberOf(ends.back());
    if (ends.size() != 2 || knob.min < 0 || knob.max < 0)
        return "the range " + shown(text) + " is not clear: write it as in '0-127'";
    if (knob.min >= knob.max)
        return "the range must start with the smaller number, as in '0-127'";
    if (knob.max > 255)
        return "a range goes up to 127, or up to 255 for a pair of CCs";
    if (knob.max > 127 && knob.cc2 < 0)
        return "the range goes up to 127 here; only a pair of CCs, as in 'cc 29 61', can go up to 255";
    return "";
}

/// A field with at least one comma.
std::string readValues(std::string_view text, Knob &knob)
{
    const std::vector<std::string_view> names = split(text, ',');
    if (std::any_of(names.begin(), names.end(), [](std::string_view name) { return name.empty(); }))
        return shown(text) + ": there is a comma too many, or a name is missing";
    if (names.size() > static_cast<size_t>(knob.max - knob.min + 1))
        return "there are more names than values in the range";
    if (const std::vector<std::string> first = wordsOf(names[0]);
        first.size() > 2 && first[0] == "ch" && numberOf(first[1]) >= 0)
        return shown(text) + ": there is a | missing after the channel, as in 'ch 14 | off, on'";
    for (const std::string_view name : names)
        if (std::string wrong = readName(name, "value", kMaxKnobName, knob.values.emplace_back()); !wrong.empty())
            return wrong;
    return "";
}

std::string readKnob(std::string_view text, Knob &knob)
{
    const std::vector<std::string_view> fields = split(text, '|');
    if (fields.size() < 3)
        return "a knob needs a name, what it sends and its range, with | between them, as in 'Wave | cc 70 | 0-127'";
    std::string wrong = readName(fields[0], "knob", kMaxKnobName, knob.name);
    if (wrong.empty())
        wrong = readTarget(fields[1], knob);
    if (wrong.empty())
        wrong = readRange(fields[2], knob);
    if (!wrong.empty())
        return wrong;
    const auto hasComma = [&](size_t i) { return fields[i].find(',') != std::string_view::npos; };
    size_t next = 3;
    if (next < fields.size() && !hasComma(next)) {
        const std::vector<std::string> words = wordsOf(fields[next]);
        if (words.size() != 2 || words[0] != "ch")
            return shown(fields[next]) + kChannelOrNames;
        const int channel = numberOf(words[1]);
        if (channel < 1 || channel > 16)
            return shown(words[1]) + " is not a channel from 1 to 16";
        knob.channel = channel - 1;
        ++next;
    }
    if (fields.size() > next + 1)
        return "there is too much in this line; the order is: name | cc | range | ch | names of the values";
    if (next == fields.size())
        return "";
    return hasComma(next) ? readValues(fields[next], knob) : shown(fields[next]) + kChannelOrNames;
}

std::string readPressure(std::string_view text, Preset &preset)
{
    const std::vector<std::string> words = wordsOf(text);
    if (words.size() == 2 && words[0] == "cc") {
        preset.pressure = Mode::Cc;
        return readCc(words[1], preset.pressureCc);
    }
    if (words.size() != 1 || (words[0] != "poly" && words[0] != "channel"))
        return "pressure must be poly, channel, or a CC as in 'cc 74'";
    preset.pressure = words[0] == "poly" ? Mode::Poly : Mode::Channel;
    return "";
}

std::string readProgramSend(std::string_view text, Preset &preset)
{
    const std::vector<std::string> words = wordsOf(text);
    if (words.size() != 1 || (words[0] != "yes" && words[0] != "no"))
        return "program send must be yes or no";
    preset.programSend = words[0] == "yes";
    return "";
}

std::string readBank(std::string_view text, Preset &preset)
{
    const std::vector<std::string> words = wordsOf(text);
    if (words == std::vector<std::string>{"none"}) {
        preset.bankKind = kBankNone;
        preset.bankCount = 0;
        return "";
    }
    const int count = words.size() == 2 ? numberOf(words[1]) : -1;
    if (count < 1 || count > kMaxBanks || (words[0] != "direct" && words[0] != "cc32"))
        return "bank must be none, direct N or cc32 N, with N from 1 to 16 banks";
    preset.bankKind = words[0] == "direct" ? kBankDirect : kBankCc32;
    preset.bankCount = count;
    return "";
}

std::string readPrograms(std::string_view text, Preset &preset)
{
    const std::vector<std::string> words = wordsOf(text);
    const int count = words.size() == 1 ? numberOf(words[0]) : -1;
    if (count < 1 || count > kMaxPrograms)
        return "programs must be a number from 1 to 128, the programs in one bank";
    preset.programCount = count;
    return "";
}

std::string readSetup(std::string_view text, Preset &preset)
{
    if (preset.setup.size() == kMaxSetup)
        return "this is one setup line too many: there is room for " + std::to_string(kMaxSetup);
    if (text.find(',') != text.npos)
        return shown(text) + kSpaceNotComma;
    const std::vector<std::string> words = wordsOf(text);
    if (words.size() != 3 || words[0] != "cc")
        return "write a setup message as a CC and its value, as in 'cc 31 6'";
    int cc = 0, value = 0;
    std::string wrong = read7bit(words[1], cc);
    if (wrong.empty())
        wrong = read7bit(words[2], value);
    if (wrong.empty() && cc >= 120)
        wrong = "CC " + std::to_string(cc) + " cannot be used: 120 to 127 are commands such as All Notes Off";
    if (wrong.empty())
        preset.setup.push_back({static_cast<uint8_t>(cc), static_cast<uint8_t>(value)});
    return wrong;
}

/// The line without its comment: from a # at the beginning or after a space.
std::string_view withoutComment(std::string_view line)
{
    for (size_t at = line.find('#'); at != line.npos; at = line.find('#', at + 1))
        if (at == 0 || kSpaces.find(line[at - 1]) != kSpaces.npos)
            return line.substr(0, at);
    return line;
}

/// Reads one line without its comment; `seen` has the keys of the lines before.
std::string readLine(std::string_view line, bool hadComment, Preset &preset, std::vector<std::string> &seen)
{
    line = trim(line);
    if (line.empty())
        return "";
    const size_t equals = line.find('=');
    if (equals == line.npos)
        return shown(line) + " has no '=': every line is written as 'key = value'";
    std::string key;
    for (const std::string &word : wordsOf(line.substr(0, equals)))
        key += (key.empty() ? "" : " ") + word;
    if (key.empty())
        return "there is nothing before the '='; every line is written as 'key = value'";
    const std::string_view value = trim(line.substr(equals + 1));
    // Perhaps the # was meant to be in the name: never take the rest of it for the whole.
    const char *const commentInName = "a name cannot have a # after a space, nor a comment behind it";

    if (key == "knob") {
        if (preset.knobs.size() == kMaxKnobs)
            return "this is one knob too many: there is room for " + std::to_string(kMaxKnobs);
        if (hadComment && value.find('|') == value.npos)
            return commentInName;
        return readKnob(value, preset.knobs.emplace_back());
    }
    if (key == "setup")
        return readSetup(value, preset);
    if (std::find(seen.begin(), seen.end(), key) != seen.end())
        return shown(key) + " is there twice";
    seen.push_back(key);
    if (key == "name")
        return hadComment ? commentInName : readName(value, "preset", kMaxPresetName, preset.name);
    if (key == "pressure")
        return readPressure(value, preset);
    if (key == "program send")
        return readProgramSend(value, preset);
    if (key == "bank")
        return readBank(value, preset);
    if (key == "programs")
        return readPrograms(value, preset);
    return shown(trim(line.substr(0, equals)))
           + " is unknown; the keys are name, pressure, program send, programs, bank, setup and knob";
}

/// Which of its equal steps the knob is in: one for each name, or without names one for each value from min.
int positionOf(const Knob &knob, double normalized)
{
    return knob.values.empty() ? static_cast<int>(std::lround(clampUnit(normalized) * (knob.max - knob.min)))
                               : stepOf(normalized, static_cast<int>(knob.values.size()) - 1);
}

} // namespace

std::optional<Preset> parsePreset(std::string_view text, std::string &error)
{
    error.clear();
    if (text.size() > kMaxPresetBytes) {
        error = "the file is too big: at most 64 KiB";
        return {};
    }
    if (text.find('\0') != text.npos) {
        error = "this is not a plain text file; save it as UTF-8 text";
        return {};
    }
    Preset preset;
    preset.text = text;
    if (text.starts_with("\xEF\xBB\xBF"))
        text.remove_prefix(3);
    std::vector<std::string> seen;
    int dataEntryLine = 0;  // the first knob that sends CC 6
    for (int number = 1; !text.empty(); ++number) {
        const size_t end = std::min(text.find_first_of("\r\n"), text.size());
        const std::string_view line = text.substr(0, end), body = withoutComment(line);
        text.remove_prefix(end);
        text.remove_prefix(text.starts_with("\r\n") ? 2 : text.empty() ? 0 : 1);
        const bool hadComment = body.size() < line.size();
        if (const std::string wrong = readLine(body, hadComment, preset, seen); !wrong.empty()) {
            error = "line " + std::to_string(number) + ": " + wrong;
            if (hadComment)
                error += "; everything after ' #' is a comment";
            return {};
        }
        if (dataEntryLine == 0 && !preset.knobs.empty() && preset.knobs.back().cc == kDataEntry)
            dataEntryLine = number;
    }
    const bool nrpn = std::any_of(preset.knobs.begin(), preset.knobs.end(),
                                  [](const Knob &knob) { return knob.nrpnMsb >= 0; });
    const bool selects = std::any_of(preset.setup.begin(), preset.setup.end(),
                                     [](const auto &message) { return message[0] >= 98 && message[0] <= 101; });
    if (dataEntryLine > 0 && (nrpn || selects)) {
        error = "line " + std::to_string(dataEntryLine) + ": CC 6 cannot be used in a preset with "
                + (nrpn ? "nrpn knobs" : "CC 98 to 101 as setup") + ": it would change what was chosen there";
        return {};
    }
    if (preset.name.empty()) {
        error = "the preset has no name; add a line such as 'name = My synth'";
        return {};
    }
    return preset;
}

int knobValue(const Knob &knob, double normalized)
{
    const int position = positionOf(knob, normalized);
    if (knob.values.empty())
        return knob.min + position;
    const int last = static_cast<int>(knob.values.size()) - 1;
    return knob.min + static_cast<int>(std::lround(static_cast<double>(position) * (knob.max - knob.min) / last));
}

std::string knobText(const Knob &knob, double normalized)
{
    const int position = positionOf(knob, normalized);
    return knob.values.empty() ? std::to_string(knob.min + position) : knob.values[static_cast<size_t>(position)];
}

void knobMessages(const Knob &knob, double normalized, Destination destination, std::vector<MidiMsg> &out)
{
    if (!destination.known())
        return;
    const int value = knobValue(knob, normalized);
    const int channel = knob.channel >= 0 ? knob.channel : destination.channel;
    const auto send = [&](int cc, int v) {
        out.push_back({destination.port, static_cast<uint8_t>(0xB0 | channel), static_cast<uint8_t>(cc),
                       static_cast<uint8_t>(v)});
    };
    if (knob.nrpnMsb >= 0) {  // never CC 38: on Peak, for one, it is a sound parameter
        send(99, knob.nrpnMsb);
        send(98, knob.nrpnLsb);
        send(kDataEntry, value);
    } else if (knob.cc2 >= 0) {
        send(knob.cc, value >> 1);
        send(knob.cc2, (value & 1) * 64);
    } else if (knob.cc >= 0)
        send(knob.cc, value);
}

} // namespace touchingpads
