// A text log on the SD card, so that it can be read in a PC. Writing to the card can take long, so it
// has its own low-priority thread. A missing, full or hanging card only means that there is no log.
#pragma once

#include <cstdarg>
#include <cstddef>
#include <memory>
#include <thread>

namespace touchingpads {

class Log {
public:
    explicit Log(size_t maxBytes = 6'000'000, size_t maxChatter = 5'000'000)
        : maxBytes_(maxBytes), maxChatter_(maxChatter)
    {
    }

    // Not from the audio thread, and not both at once. After a stop, start goes on in the same file.
    void start();
    /// Waits 200 ms at most for the card. If it still hangs then, the log thread is left behind, and
    /// there is no log until a start finds that thread finished.
    void stop();

    /// Any thread but the audio thread (it formats text), between start and stop. Never waits; a line
    /// too many is dropped. The text reaches the card within about 2 s.
    void line(const char *format, ...) __attribute__((format(printf, 2, 3)));
    /// The same for a line that matters if Maschine or the power goes next: it is put on the card at once.
    void urgent(const char *format, ...) __attribute__((format(printf, 2, 3)));
    /// The same for a line of which there are many: those stop first when the file grows long.
    void chatter(const char *format, ...) __attribute__((format(printf, 2, 3)));

private:
    enum class Kind { Ordinary, Urgent, Chatter };
    struct Worker;  // one run of the log thread and all it touches

    void add(Kind kind, const char *format, va_list args);

    const size_t maxBytes_, maxChatter_;
    std::shared_ptr<Worker> worker_;  // the latest run; its thread keeps it alive too
    bool active_ = false;             // between start and stop, and not without a log
    std::thread thread_;
};

} // namespace touchingpads
