#include "io/PresetList.h"

#include "core/SavedPlace.h"
#include "io/Card.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <system_error>
#include <utility>

namespace touchingpads {

namespace {

namespace fs = std::filesystem;

std::string lowered(std::string text)  // file names may have other letters than ASCII: those stay as they are
{
    for (char &c : text)
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    return text;
}

/// Where the preset of this name is, whatever its capitals, or the end.
std::vector<PresetPtr>::iterator find(std::vector<PresetPtr> &presets, const std::string &name)
{
    return std::find_if(presets.begin(), presets.end(),
                        [wanted = lowered(name)](const PresetPtr &p) { return lowered(p->name) == wanted; });
}

/// The text of a whole file, or a little more than a preset may have of a longer one.
std::optional<std::string> textOf(const fs::path &path)
{
    std::error_code error;
    if (!fs::is_regular_file(path, error))  // opening anything else might wait for ever
        return {};
    std::ifstream in(path, std::ios::binary);
    std::string text(kMaxPresetBytes + 1, '\0');
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (!in.is_open() || in.bad())
        return {};
    text.resize(static_cast<size_t>(in.gcount()));
    return text;
}

/// A line for the log, which holds 199 characters: a long file name gives way to what is wrong.
std::string aboutFile(const std::string &file, const std::string &what)
{
    const std::string start = "preset file '", end = "': ";
    const size_t room = 199 - std::min<size_t>(180, start.size() + end.size() + what.size());
    return start + (file.size() <= room ? file : file.substr(0, room - 3) + "...") + end + what;
}

} // namespace

PresetList::PresetList()
{
    std::string error;
    for (const std::string_view text : builtInPresets())
        if (std::optional<Preset> preset = parsePreset(text, error))  // presetlist_test: they all are
            own_.push_back(std::make_shared<const Preset>(std::move(*preset)));
    shown_ = own_;
}

void PresetList::readCard(std::vector<std::string> &messages)
{
    const char *const dir = getenv("TOUCHINGPADS_PRESET_DIR");
    const fs::path folder = dir ? dir : std::string(kCard) + "/TouchingPads/Presets";
    std::error_code error;
    std::vector<std::string> files;
    for (fs::directory_iterator entry(folder, error), end; !error && entry != end; entry.increment(error)) {
        const std::string name = entry->path().filename().string();
        if (lowered(name).ends_with(".txt") && name[0] != '.')  // a Mac leaves "._name.txt" beside each file
            files.push_back(name);
    }
    if (error && error != std::errc::no_such_file_or_directory)
        messages.push_back("the folder of the presets cannot be read: " + error.message().substr(0, 100));
    std::sort(files.begin(), files.end(), [](const std::string &a, const std::string &b) {
        return std::pair(lowered(a), a) < std::pair(lowered(b), b);
    });
    if (files.size() > kMaxFiles) {
        messages.push_back(std::to_string(files.size() - kMaxFiles) + " preset files are not read: at most "
                           + std::to_string(kMaxFiles) + " are");
        files.resize(kMaxFiles);
    }

    std::vector<std::string> sources(own_.size());  // the file of each preset on the list
    size_t noRoom = 0;
    for (const std::string &file : files) {
        const std::optional<std::string> text = textOf(folder / file);
        std::string wrong = "it cannot be read";
        std::optional<Preset> preset = text ? parsePreset(*text, wrong) : std::nullopt;
        if (!preset) {
            messages.push_back(aboutFile(file, wrong));
            continue;
        }
        const auto same = find(own_, preset->name);
        const auto position = static_cast<size_t>(same - own_.begin());
        if (same != own_.end() && !sources[position].empty()) {
            messages.push_back(aboutFile(file, "not used, " + aboutFile(sources[position].substr(0, 60), "has the same name")));
        } else if (same != own_.end()) {
            *same = std::make_shared<const Preset>(std::move(*preset));
            sources[position] = file;
        } else if (own_.size() < static_cast<size_t>(kPresetPositions)) {
            own_.push_back(std::make_shared<const Preset>(std::move(*preset)));
            sources.push_back(file);
        } else
            ++noRoom;
    }
    if (noRoom > 0)
        messages.push_back(std::to_string(noRoom) + " preset files have no room: the Preset knob has "
                           + std::to_string(kPresetPositions) + " positions");
    shown_ = own_;
}

const PresetPtr &PresetList::at(int position) const
{
    return shown_[std::min(static_cast<size_t>(std::max(position, 0)), shown_.size() - 1)];
}

int PresetList::load(const std::string &text, std::string &error)
{
    shown_ = own_;
    error.clear();
    if (text.empty())
        return -1;
    std::optional<Preset> preset = parsePreset(text, error);
    if (!preset)
        return -1;
    auto place = find(shown_, preset->name);
    if (place == shown_.end()) {
        if (shown_.size() == static_cast<size_t>(kPresetPositions))
            shown_.pop_back();
        place = shown_.insert(shown_.end(), nullptr);
    }
    if (!*place || (*place)->text != text)
        *place = std::make_shared<const Preset>(std::move(*preset));
    return static_cast<int>(place - shown_.begin());
}

} // namespace touchingpads
