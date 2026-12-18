// bridged's log (ruling 26): <dir>/bridged-YYYYMMDD.log (local date), shared by the supervisor and every worker.
//
//   2026-12-17 14:03:07.412 [1234 S0042] worker started: "Syntakt", 12 sources, profile low
//
// Every line carries the writing process's pid and its tag (the worker's serial, or "supervisor").
//  - line(): any thread that may block (not a real-time one). Formats and writes before it returns.
//  - rt(): real-time threads (USB, ALSA, clock). No lock, no allocation, no system call: the text is formatted
//    into a slot of a fixed lock-free queue (several producers), and a log thread of this Log writes it within
//    about 20 ms. A full queue drops the line and counts it; the count is written as its own line later.
//    (vsnprintf with %f/%g may in principle allocate for huge precisions; keep rt() formats simple.)
//  - Size cap per file (5 MB): a line that would pass it is not written; instead one "log full" line ends the file,
//    also with several processes writing (writes are O_APPEND and under flock, which only the writer takes).
//    The next day's file starts empty. Opening a day's file deletes all but the newest keep_files (14) of
//    bridged-YYYYMMDD.log in the directory, so the logs never fill /ni.
//  - If the directory cannot be made or the file cannot be opened, lines go to stderr instead.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <ctime>
#include <mutex>
#include <string>
#include <thread>

namespace bridge {

class Log {
public:
    struct Options {
        std::string dir;              // made if missing (one level)
        std::string tag;              // "supervisor" or the worker's serial
        uint64_t cap_bytes = 5u << 20;
        bool echo_stderr = false;     // also write every line to stderr (bridged run by hand)
        int keep_files = 14;          // when a day's file is opened, older bridged-YYYYMMDD.log beyond this go
    };
    explicit Log(Options);
    ~Log();   // writes what is queued, stops the log thread
    Log(const Log&) = delete;
    Log& operator=(const Log&) = delete;

    void line(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    void rt(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    void flush();                        // returns when every rt() line queued so far is written
    std::string currentPath() const;     // the file of the last write; empty while writing to stderr
    uint64_t droppedRt() const { return dropped_.load(std::memory_order_relaxed); }

    // The process's log, for code that has no Log& at hand (back ends). Set by daemonMain; may be null.
    static void setGlobal(Log*);
    static Log* global();

private:
    static constexpr int kSlots = 256;   // a power of two
    static constexpr int kText = 240;
    struct Slot {
        std::atomic<uint64_t> seq;
        timespec when;
        char text[kText];
    };

    void vline(const timespec& when, const char* fmt, va_list ap);
    void write(const timespec& when, const char* text);   // writeMutex_ held
    void drain();                                        // writeMutex_ held
    void threadMain();
    bool openFor(const tm& local);                       // writeMutex_ held
    void prune();                                        // writeMutex_ held: retention, see keep_files

    const Options o_;
    const int pid_;

    // Vyukov's bounded multi-producer queue (one consumer: the log thread, or flush()).
    Slot* slots_;
    std::atomic<uint64_t> enqueue_{0};
    uint64_t dequeue_ = 0;                               // writeMutex_ held
    std::atomic<uint64_t> dropped_{0};
    uint64_t droppedReported_ = 0;                       // writeMutex_ held

    mutable std::mutex writeMutex_;
    int fd_ = -1;
    int day_ = -1;                                       // year*1000 + tm_yday of the open file
    bool full_ = false;                                  // this file reached the cap (this process knows)
    std::string path_;

    std::mutex wakeMutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    std::thread thread_;
};

} // namespace bridge
