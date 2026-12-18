// On which threads the host calls the plug-in: a line for the log at the first call of each entry point and whenever
// its thread changes. How Maschine does it is not documented.
#pragma once

#include <array>
#include <cstddef>
#include <string>

namespace touchingpads {

enum class Entry {
    Initialize, Terminate, SetActive, SetState, GetState, SetParam, GetParam, GetText, GetInfo,
    Process,  // told by the others: process() itself must not log
    Count
};

/// Needs a lock around it.
class EntryThreads {
public:
    static constexpr int kMaxTold = 10;  // for each entry point: a host may take another thread each time

    /// The line, or "" if there is nothing new.
    std::string called(Entry entry, int thread)
    {
        static constexpr std::array<const char *, static_cast<size_t>(Entry::Count)> kNames{
            {"initialize", "terminate", "setActive", "setState", "getState", "setParamNormalized", "getParamNormalized",
             "getParamStringByValue", "getParameterInfo", "process"}};
        const auto i = static_cast<size_t>(entry);
        Seen &seen = seen_[i];
        if (thread == seen.thread || seen.told >= kMaxTold)
            return "";
        const bool first = seen.told++ == 0;
        seen.thread = thread;
        return std::string("host calls ") + kNames[i] + (first ? " on thread " : " now on thread ") + std::to_string(thread)
               + (seen.told == kMaxTold ? "; further changes are not told" : "");
    }

private:
    struct Seen {
        int thread = 0, told = 0;
    };
    std::array<Seen, static_cast<size_t>(Entry::Count)> seen_{};
};

} // namespace touchingpads
