#include "io/Log.h"

#include "core/Events.h"
#include "io/Card.h"
#include "io/LogLine.h"
#include "io/PinLibrary.h"
#include "io/Queue.h"
#include "io/ThreadSetup.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <utility>

namespace touchingpads {

namespace {

constexpr auto kMaxStopWait = std::chrono::milliseconds(200);
constexpr int64_t kSyncNs = 2'000'000'000;

struct CloseFile {
    void operator()(FILE *file) const { fclose(file); }
};
using File = std::unique_ptr<FILE, CloseFile>;

std::string logDirectory()
{
    if (const char *dir = getenv("TOUCHINGPADS_LOG_DIR"))
        return dir;
    const std::string card = kCard;
    if (access(card.c_str(), W_OK) == 0) {
        const std::string dir = ourFolder(), logs = dir + "/Logs";
        mkdir(dir.c_str(), 0770);
        mkdir(logs.c_str(), 0770);
        if (access(logs.c_str(), W_OK) == 0)
            return logs;
    }
    return "/tmp";
}

} // namespace

struct Log::Worker {
    struct Line {
        int64_t ns;
        Kind kind;
        std::array<char, kMaxLogText> text;
    };

    void main();
    void writeFile();
    void writeQueued(File &file);
    void put(File &file, Kind kind, int64_t ns, const char *text);
    void giveUp(File &file);

    Queue<Line, 256> queue;
    std::atomic<uint32_t> dropped{0};
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false, finished = false;  // guarded by mutex
    std::atomic<bool> hurry{false};           // an urgent line is in the queue

    // The log thread's own until it has finished; the next run then copies them.
    size_t maxBytes = 0, maxChatter = 0, written = 0;
    bool toldChatter = false;  // that those lines have stopped
    std::string path;
    int64_t startNs = 0;
    // Of this run only.
    bool unsynced = false, urgent = false;
    int64_t syncNs = 0;
};

void Log::start()
{
    auto next = std::make_shared<Worker>();
    next->maxBytes = maxBytes_;
    next->maxChatter = maxChatter_;
    if (worker_) {
        const std::lock_guard lock(worker_->mutex);
        if (!worker_->finished)
            return;  // the card still holds up the last run
        next->path = worker_->path;
        next->written = worker_->written;
        next->toldChatter = worker_->toldChatter;
        next->startNs = worker_->startNs;
    }
    thread_ = std::thread([next] { next->main(); });
    worker_ = std::move(next);
    active_ = true;
}

void Log::stop()
{
    if (!active_)
        return;
    active_ = false;
    bool finished;
    {
        std::unique_lock lock(worker_->mutex);
        worker_->stopping = true;
        worker_->wake.notify_all();
        finished = worker_->wake.wait_for(lock, kMaxStopWait, [this] { return worker_->finished; });
    }
    // A thread left behind must find its code when the card answers, even if the plug-in has been
    // unloaded. If that cannot be ensured, hanging here is better than a crash.
    if (!finished && pinThisLibrary())
        thread_.detach();
    else
        thread_.join();
}

void Log::line(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    add(Kind::Ordinary, format, args);
    va_end(args);
}

void Log::urgent(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    add(Kind::Urgent, format, args);
    va_end(args);
}

void Log::chatter(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    add(Kind::Chatter, format, args);
    va_end(args);
}

void Log::add(Kind kind, const char *format, va_list args)
{
    if (!active_)
        return;
    Worker::Line l;
    l.ns = nowNs();
    l.kind = kind;
    vsnprintf(l.text.data(), l.text.size(), format, args);
    if (!worker_->queue.push(l))
        worker_->dropped.fetch_add(1, std::memory_order_relaxed);
    if (kind == Kind::Urgent) {
        worker_->hurry = true;
        // Without the mutex, which this thread must not wait for. If that comes just before the log thread begins to
        // wait, it is missed, and the line goes out 200 ms later.
        worker_->wake.notify_all();
    }
}

// ------------------------------------------------------------------------------------ log thread

void Log::Worker::main()
{
    prepareThread("tp-log");
    useNormalPriority();  // the thread that started this one may have real-time priority, which is inherited
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);
    try {  // an exception that leaves a thread ends Maschine
        writeFile();
    } catch (...) {  // no memory, most likely: there is no log until the next start
    }
    const std::lock_guard lock(mutex);
    finished = true;
    wake.notify_all();
}

void Log::Worker::writeFile()
{
    if (path.empty()) {
        startNs = nowNs();
        const time_t t = time(nullptr);
        tm local{};
        localtime_r(&t, &local);
        char stamp[32];
        strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
        path = logDirectory() + "/touchingpads-" + stamp + "-" + std::to_string(getpid()) + ".txt";
    }
    File file(written < maxBytes ? fopen(path.c_str(), "ae") : nullptr);
    syncNs = nowNs();
    for (bool last = false; !last;) {
        {
            std::unique_lock lock(mutex);
            wake.wait_for(lock, std::chrono::milliseconds(200), [this] { return stopping || hurry; });
            last = stopping;
        }
        hurry = false;  // before the queue is emptied: a line that comes now is written now or at the next turn
        writeQueued(file);
        // The card may be taken or the power cut at any time, so the text must not stay in memory. An error does not
        // matter: if the card is gone, the next write fails as well.
        if (file && unsynced && (urgent || last || nowNs() - syncNs >= kSyncNs)) {
            (void)fdatasync(fileno(file.get()));
            unsynced = urgent = false;
            syncNs = nowNs();
        }
    }
}

/// No more log: after an error, or at the size limit.
void Log::Worker::giveUp(File &file)
{
    file.reset();
    written = maxBytes;
}

void Log::Worker::put(File &file, Kind kind, int64_t ns, const char *text)
{
    if (!file)
        return;
    LogLine line;
    const size_t size = formatLogLine(line, ns - startNs, text);
    if (kind == Kind::Chatter && written + size > maxChatter) {
        if (!std::exchange(toldChatter, true))
            put(file, Kind::Ordinary, ns, "the log is long: no more lines with 'notes to pads' and 'stats' from here on");
        return;
    }
    if (written + size > maxBytes || fwrite(line.data(), 1, size, file.get()) != size) {
        giveUp(file);
        return;
    }
    written += size;
    unsynced = true;
    urgent |= kind == Kind::Urgent;
}

/// Empties the queue even without a file.
void Log::Worker::writeQueued(File &file)
{
    Line l;
    while (queue.pop(l))
        put(file, l.kind, l.ns, l.text.data());
    if (const uint32_t count = dropped.exchange(0, std::memory_order_relaxed))
        put(file, Kind::Ordinary, nowNs(), ("log lines dropped: " + std::to_string(count)).c_str());
    if (file && fflush(file.get()) != 0)
        giveUp(file);
}

} // namespace touchingpads
