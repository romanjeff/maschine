#include "io/Log.h"

#include "core/Events.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdlib>
#include <ctime>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace touchingpads {

namespace {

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

} // namespace

void Log::start()
{
    stopping_ = false;
    thread_ = std::thread([this] { main(); });
}

void Log::stop()
{
    if (!thread_.joinable())
        return;
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    thread_.join();
}

void Log::line(const char *format, ...)
{
    Line l;
    l.ns = nowNs();
    va_list args;
    va_start(args, format);
    vsnprintf(l.text.data(), l.text.size(), format, args);
    va_end(args);
    if (!queue_.push(l))
        dropped_.fetch_add(1, std::memory_order_relaxed);
}

void Log::main()
{
    // The thread that started this one may have real-time priority, which would be inherited.
    const sched_param normal{};
    pthread_setschedparam(pthread_self(), SCHED_OTHER, &normal);
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);

    if (path_.empty()) {
        startNs_ = nowNs();
        const time_t t = time(nullptr);
        tm local{};
        localtime_r(&t, &local);
        char stamp[32];
        strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
        path_ = logDirectory() + "/touchingpads-" + stamp + "-" + std::to_string(getpid()) + ".txt";
    }
    FILE *file = written_ < maxBytes_ ? fopen(path_.c_str(), "ae") : nullptr;
    for (bool last = false; !last;) {
        {
            std::unique_lock lock(mutex_);
            last = wake_.wait_for(lock, std::chrono::milliseconds(200), [this] { return stopping_; });
        }
        writeQueued(file);
    }
    if (file)
        fclose(file);
}

/// Empties the queue even without a file. Closes the file for good at the first error or at the size limit.
void Log::writeQueued(FILE *&file)
{
    const auto giveUp = [&] {
        fclose(file);
        file = nullptr;
        written_ = maxBytes_;
    };
    const auto put = [&](int64_t ns, const char *text) {
        if (!file)
            return;
        std::array<char, 240> full;
        const int length = snprintf(full.data(), full.size(), "%.3f ms  %s\n", static_cast<double>(ns - startNs_) / 1e6, text);
        const size_t size = std::min(static_cast<size_t>(std::max(length, 0)), full.size() - 1);
        if (written_ + size > maxBytes_ || fwrite(full.data(), 1, size, file) != size)
            giveUp();
        else
            written_ += size;
    };
    Line l;
    while (queue_.pop(l))
        put(l.ns, l.text.data());
    if (const uint32_t dropped = dropped_.exchange(0, std::memory_order_relaxed))
        put(nowNs(), ("log lines dropped: " + std::to_string(dropped)).c_str());
    if (file && fflush(file) != 0)
        giveUp();
}

} // namespace touchingpads
