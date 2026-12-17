// The presets of one plug-in instance, in the order of the Preset knob: the built-in ones, then those from the SD
// card, then perhaps the one that came with the project.
#pragma once

#include "core/Preset.h"
#include "core/Settings.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace touchingpads {

/// The files in presets/, compiled in (see CMakeLists.txt).
std::span<const std::string_view> builtInPresets();

/// UI thread only.
class PresetList {
public:
    static constexpr int kMaxFiles = 64;

    /// The built-in presets. There is always at least one.
    PresetList();

    /// Once: reads TouchingPads/Presets/*.txt on the card. A file with the name of a built-in preset takes its place, the
    /// others follow, sorted by file name. Adds a line for the log for each file that cannot be used; no card or no
    /// folder is nothing to tell.
    void readCard(std::vector<std::string> &messages);

    /// Past the end of the list it is the last one.
    const PresetPtr &at(int position) const;

    /// Puts the preset that a project brought on the list, in the place of the one with its name or else at the end,
    /// and returns its position. What another project brought before goes. -1 if there is no text, or if it is not a
    /// preset; `error` then says why.
    int load(const std::string &text, std::string &error);

private:
    std::vector<PresetPtr> own_;    // without a project
    std::vector<PresetPtr> shown_;
};

} // namespace touchingpads
