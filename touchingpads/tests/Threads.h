// The threads of this process as the kernel shows them, by name.
#pragma once

#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <thread>

/// The folder of the thread in /proc, or "".
inline std::string folderOfThread(const std::string &name)
{
    std::error_code gone;  // threads may end while we look
    for (std::filesystem::directory_iterator task("/proc/self/task", gone), end; !gone && task != end; task.increment(gone)) {
        std::string its;
        std::getline(std::ifstream(task->path() / "comm"), its);
        if (its == name)
            return task->path();
    }
    return "";
}

inline bool hasThread(const std::string &name) { return !folderOfThread(name).empty(); }

inline bool waitForThread(const std::string &name)
{
    for (int i = 0; i < 400 && !hasThread(name); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return hasThread(name);
}

inline bool blocksAllSignals(const std::string &name)
{
    std::ifstream status(folderOfThread(name) + "/status");
    for (std::string line; std::getline(status, line);)
        if (line.starts_with("SigBlk:")) {
            const uint64_t blocked = std::stoull(line.substr(7), nullptr, 16);
            for (const int signal : {SIGHUP, SIGINT, SIGTERM, SIGUSR1, SIGUSR2, SIGCHLD, SIGALRM, SIGPROF, SIGPIPE, SIGRTMIN, SIGRTMAX})
                if (!(blocked >> (signal - 1) & 1))
                    return false;
            return true;
        }
    return false;
}
