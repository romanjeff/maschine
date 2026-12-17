#include "io/Log.h"

#include "core/Events.h"
#include "io/Queue.h"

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
#include <dlfcn.h>
#include <link.h>
#include <mutex>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace touchingpads {

namespace {

constexpr auto kMaxStopWait = std::chrono::milliseconds(200);

std::string logDirectory()
{
    if (const char *dir = getenv("TOUCHINGPADS_LOG_DIR"))
        return dir;
    const std::string card = "/run/media/mmcblk0p1";
    if (access(card.c_str(), W_OK) == 0) {
        const std::string dir = card + "/TouchingPads", logs = dir + "/Logs";
        mkdir(dir.c_str(), 0770);
        mkdir(logs.c_str(), 0770);
        if (access(logs.c_str(), W_OK) == 0)
            return logs;
    }
    return "/tmp";
}

/// Keeps the library this code is in loaded until the process ends. False if that cannot be done.
bool pinThisLibrary()
{
    Dl_info info{};
    link_map *self = nullptr, *program = nullptr;
    if (!dladdr1(reinterpret_cast<void *>(&pinThisLibrary), &info, reinterpret_cast<void **>(&self), RTLD_DL_LINKMAP) || !self)
        return false;
    if (void *handle = dlopen(nullptr, RTLD_NOW)) {
        dlinfo(handle, RTLD_DI_LINKMAP, &program);
        dlclose(handle);
    }
    if (self == program)  // linked into the program itself, as in the tests: never unloaded
        return true;
    return dlopen(self->l_name, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE) != nullptr;
}

} // namespace

struct Log::Worker {
    struct Line {
        int64_t ns;
        std::array<char, 200> text;
    };

    void main();
    void writeFile();
    void writeQueued(FILE *&file);

    Queue<Line, 256> queue;
    std::atomic<uint32_t> dropped{0};
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false, finished = false;  // guarded by mutex

    // The log thread's own until it has finished; the next run then copies them.
    size_t maxBytes = 0, written = 0;
    std::string path;
    int64_t startNs = 0;
};

void Log::start()
{
    auto next = std::make_shared<Worker>();
    next->maxBytes = maxBytes_;
    if (worker_) {
        const std::lock_guard lock(worker_->mutex);
        if (!worker_->finished)
            return;  // the card still holds up the last run
        next->path = worker_->path;
        next->written = worker_->written;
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
    if (!active_)
        return;
    Worker::Line l;
    l.ns = nowNs();
    va_list args;
    va_start(args, format);
    vsnprintf(l.text.data(), l.text.size(), format, args);
    va_end(args);
    if (!worker_->queue.push(l))
        worker_->dropped.fetch_add(1, std::memory_order_relaxed);
}

// ------------------------------------------------------------------------------------ log thread

void Log::Worker::main()
{
    // The thread that started this one may have real-time priority, which would be inherited.
    const sched_param normal{};
    pthread_setschedparam(pthread_self(), SCHED_OTHER, &normal);
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);
    writeFile();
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
    FILE *file = written < maxBytes ? fopen(path.c_str(), "ae") : nullptr;
    for (bool last = false; !last;) {
        {
            std::unique_lock lock(mutex);
            last = wake.wait_for(lock, std::chrono::milliseconds(200), [this] { return stopping; });
        }
        writeQueued(file);
    }
    if (file)
        fclose(file);
}

/// Empties the queue even without a file. Closes the file for good at the first error or at the size limit.
void Log::Worker::writeQueued(FILE *&file)
{
    const auto giveUp = [&] {
        fclose(file);
        file = nullptr;
        written = maxBytes;
    };
    const auto put = [&](int64_t ns, const char *text) {
        if (!file)
            return;
        std::array<char, 240> full;
        const int length = snprintf(full.data(), full.size(), "%.3f ms  %s\n", static_cast<double>(ns - startNs) / 1e6, text);
        const size_t size = std::min(static_cast<size_t>(std::max(length, 0)), full.size() - 1);
        if (written + size > maxBytes || fwrite(full.data(), 1, size, file) != size)
            giveUp();
        else
            written += size;
    };
    Line l;
    while (queue.pop(l))
        put(l.ns, l.text.data());
    if (const uint32_t count = dropped.exchange(0, std::memory_order_relaxed))
        put(nowNs(), ("log lines dropped: " + std::to_string(count)).c_str());
    if (file && fflush(file) != 0)
        giveUp();
}

} // namespace touchingpads
