// A log directory of a test's own: what a running Hub has written so far.
#pragma once

#include "tests/Check.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

class LogFolder {
public:
    LogFolder()
    {
        char dir[] = "/tmp/tp-logs-XXXXXX";
        CHECK(mkdtemp(dir));
        path = dir;
    }
    LogFolder(const LogFolder &) = delete;
    LogFolder &operator=(const LogFolder &) = delete;
    ~LogFolder() { std::filesystem::remove_all(path); }

    /// The next Hub to open a log opens it here.
    void use() const { setenv("TOUCHINGPADS_LOG_DIR", path.c_str(), 1); }

    std::string text() const
    {
        std::stringstream all;
        for (const auto &f : std::filesystem::directory_iterator(path))
            if (f.is_regular_file() && std::filesystem::file_size(f.path()) > 0)
                all << std::ifstream(f.path()).rdbuf();
        return all.str();
    }
    int count(const std::string &what) const
    {
        const std::string all = text();
        int n = 0;
        for (size_t p = 0; (p = all.find(what, p)) != std::string::npos; ++p)
            ++n;
        return n;
    }
    bool waitFor(const std::string &what, int times) const
    {
        for (int i = 0; i < 300 && count(what) < times; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return count(what) == times;
    }

    std::string path;
};
