// A text log on the SD card, so that it can be read in a PC. Writing to the card can take long, so it
// has its own low-priority thread. A missing or full card only means that there is no log.
#pragma once

#include "io/Queue.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

namespace touchingpads {

class Log {
public:
    explicit Log(size_t maxBytes = 5'000'000) : maxBytes_(maxBytes) {}

    // Not from the audio thread, and not both at once. After a stop, start goes on in the same file.
    void start();
    void stop();

    /// Any thread but the audio thread (it formats text). Never waits; a line too many is dropped.
    void line(const char *format, ...) __attribute__((format(printf, 2, 3)));

private:
    struct Line {
        int64_t ns;
        std::array<char, 200> text;
    };

    void main();
    void writeQueued(FILE *&file);

    const size_t maxBytes_;
    Queue<Line, 256> queue_;
    std::atomic<uint32_t> dropped_{0};
    std::thread thread_;
    std::mutex mutex_;  // for stopping_ only
    std::condition_variable wake_;
    bool stopping_ = false;

    // Log thread only
    std::string path_;
    size_t written_ = 0;
    int64_t startNs_ = 0;
};

} // namespace touchingpads
