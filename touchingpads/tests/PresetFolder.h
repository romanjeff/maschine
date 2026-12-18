// A preset folder of a test's own, in the place of the one on the SD card.
#pragma once

#include "tests/Check.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

class PresetFolder {
public:
    PresetFolder()
    {
        char dir[] = "/tmp/tp-presets-XXXXXX";
        CHECK(mkdtemp(dir));
        path = dir;
        setenv("TOUCHINGPADS_PRESET_DIR", dir, 1);
    }
    PresetFolder(const PresetFolder &) = delete;
    PresetFolder &operator=(const PresetFolder &) = delete;
    ~PresetFolder() { std::filesystem::remove_all(path); }

    void write(const std::string &file, const std::string &text) const { std::ofstream(path + "/" + file, std::ios::binary) << text; }

    std::string path;
};
