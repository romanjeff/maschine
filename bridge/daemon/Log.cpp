// See Log.h.
#include "daemon/Log.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace bridge {

namespace {

std::atomic<Log*> gLog{nullptr};

// Room kept below the cap for the "log full" line: its prefix (time, pid, a serial of up to 64 bytes) and text.
constexpr uint64_t kFullReserve = 160;
constexpr char kFullText[] = "log full\n";

void writeAll(int fd, const char* p, size_t n) {
    while (n > 0) {
        const ssize_t w = ::write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return;
        }
        p += w;
        n -= size_t(w);
    }
}

} // namespace

Log::Log(Options o) : o_(std::move(o)), pid_(int(getpid())), slots_(new Slot[kSlots]) {
    for (int i = 0; i < kSlots; ++i) slots_[i].seq.store(uint64_t(i), std::memory_order_relaxed);
    thread_ = std::thread([this] { threadMain(); });
}

Log::~Log() {
    {
        std::lock_guard<std::mutex> l(wakeMutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    thread_.join();
    {
        std::lock_guard<std::mutex> l(writeMutex_);
        drain();
        if (fd_ >= 0) close(fd_);
        fd_ = -1;
    }
    Log* self = this;
    gLog.compare_exchange_strong(self, nullptr);
    delete[] slots_;
}

void Log::setGlobal(Log* log) { gLog.store(log, std::memory_order_release); }
Log* Log::global() { return gLog.load(std::memory_order_acquire); }

void Log::line(const char* fmt, ...) {
    timespec when{};
    clock_gettime(CLOCK_REALTIME, &when);
    va_list ap;
    va_start(ap, fmt);
    vline(when, fmt, ap);
    va_end(ap);
}

void Log::vline(const timespec& when, const char* fmt, va_list ap) {
    va_list copy;
    va_copy(copy, ap);
    const int n = vsnprintf(nullptr, 0, fmt, copy);
    va_end(copy);
    std::vector<char> text(size_t(n > 0 ? n : 0) + 1);
    vsnprintf(text.data(), text.size(), fmt, ap);
    std::lock_guard<std::mutex> l(writeMutex_);
    drain();   // real-time lines queued before this one come first
    write(when, text.data());
}

void Log::rt(const char* fmt, ...) {
    uint64_t pos = enqueue_.load(std::memory_order_relaxed);
    Slot* s;
    for (;;) {
        s = &slots_[pos & (kSlots - 1)];
        const uint64_t seq = s->seq.load(std::memory_order_acquire);
        const int64_t dif = int64_t(seq) - int64_t(pos);
        if (dif == 0) {
            if (enqueue_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) break;
        } else if (dif < 0) {
            dropped_.fetch_add(1, std::memory_order_relaxed);   // full: never wait
            return;
        } else {
            pos = enqueue_.load(std::memory_order_relaxed);
        }
    }
    clock_gettime(CLOCK_REALTIME, &s->when);   // vDSO: no system call
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->text, sizeof s->text, fmt, ap);
    va_end(ap);
    s->seq.store(pos + 1, std::memory_order_release);
}

void Log::flush() {
    std::lock_guard<std::mutex> l(writeMutex_);
    drain();
}

std::string Log::currentPath() const {
    std::lock_guard<std::mutex> l(writeMutex_);
    return fd_ >= 0 ? path_ : std::string();
}

void Log::drain() {
    for (;;) {
        Slot& s = slots_[dequeue_ & (kSlots - 1)];
        if (s.seq.load(std::memory_order_acquire) != dequeue_ + 1) break;   // empty, or a producer still writing
        write(s.when, s.text);
        s.seq.store(dequeue_ + kSlots, std::memory_order_release);
        ++dequeue_;
    }
    const uint64_t dropped = dropped_.load(std::memory_order_relaxed);
    if (dropped != droppedReported_) {
        char text[64];
        snprintf(text, sizeof text, "%llu real-time log lines dropped (queue full)",
                 (unsigned long long)(dropped - droppedReported_));
        droppedReported_ = dropped;
        timespec now{};
        clock_gettime(CLOCK_REALTIME, &now);
        write(now, text);
    }
}

void Log::threadMain() {
    std::unique_lock<std::mutex> l(wakeMutex_);
    while (!stopping_) {
        wake_.wait_for(l, std::chrono::milliseconds(20));
        l.unlock();
        {
            std::lock_guard<std::mutex> w(writeMutex_);
            drain();
        }
        l.lock();
    }
}

bool Log::openFor(const tm& local) {
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
    full_ = false;
    path_.clear();
    day_ = (local.tm_year + 1900) * 1000 + local.tm_yday;
    if (mkdir(o_.dir.c_str(), 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "bridged: cannot make the log directory %s: %s; logging to stderr\n", o_.dir.c_str(),
                strerror(errno));
        return false;
    }
    char name[64];
    snprintf(name, sizeof name, "/bridged-%04d%02d%02d.log", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    const std::string path = o_.dir + name;
    fd_ = open(path.c_str(), O_RDWR | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd_ < 0) {
        fprintf(stderr, "bridged: cannot open %s: %s; logging to stderr\n", path.c_str(), strerror(errno));
        return false;
    }
    path_ = path;
    prune();
    return true;
}

void Log::prune() {
    // Names sort by date. Several processes may prune at once: a file already gone is no error.
    DIR* d = opendir(o_.dir.c_str());
    if (!d) return;
    std::vector<std::string> logs;
    while (dirent* e = readdir(d)) {
        const char* n = e->d_name;
        if (strlen(n) != strlen("bridged-YYYYMMDD.log") || strncmp(n, "bridged-", 8) != 0 || strcmp(n + 16, ".log") != 0)
            continue;
        bool digits = true;
        for (int i = 8; i < 16; ++i) digits = digits && n[i] >= '0' && n[i] <= '9';
        if (digits) logs.push_back(n);
    }
    closedir(d);
    const size_t keep = size_t(std::max(o_.keep_files, 1));   // never today's own file
    if (logs.size() <= keep) return;
    std::sort(logs.begin(), logs.end());
    for (size_t i = 0; i + keep < logs.size(); ++i) {
        const std::string p = o_.dir + "/" + logs[i];
        if (p != path_) unlink(p.c_str());   // a file dated after today (clock set back) never costs today's
    }
}

void Log::write(const timespec& when, const char* text) {
    tm local{};
    localtime_r(&when.tv_sec, &local);
    if ((local.tm_year + 1900) * 1000 + local.tm_yday != day_) openFor(local);

    char prefix[128];
    const int p = snprintf(prefix, sizeof prefix, "%04d-%02d-%02d %02d:%02d:%02d.%03ld [%d %s] ",
                           local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min,
                           local.tm_sec, when.tv_nsec / 1000000, pid_, o_.tag.c_str());
    const size_t plen = p > 0 ? std::min(size_t(p), sizeof prefix - 1) : 0;
    std::string line(prefix, plen);
    for (const char* c = text; *c; ++c) line += (*c == '\n' || *c == '\r') ? ' ' : *c;   // one line per call
    line += '\n';

    if (fd_ < 0 || o_.echo_stderr) writeAll(2, line.data(), line.size());
    if (fd_ < 0 || full_) return;

    // The cap, across processes, under flock: a file that already ends with "log full" (another process ended it;
    // its lines may have been longer than this one) takes nothing more. Otherwise the size decides, and a line
    // that does not fit is replaced by the "log full" line. One pread per line: the log is not busy.
    if (flock(fd_, LOCK_EX) != 0) return;
    struct stat st{};
    if (fstat(fd_, &st) == 0) {
        const uint64_t size = uint64_t(st.st_size);
        char tail[sizeof kFullText - 1] = {};
        const size_t n = sizeof tail;
        const bool ended =
            size >= n && pread(fd_, tail, n, off_t(size - n)) == ssize_t(n) && memcmp(tail, kFullText, n) == 0;
        if (ended) {
            full_ = true;
        } else if (size + line.size() + kFullReserve <= o_.cap_bytes) {
            writeAll(fd_, line.data(), line.size());
        } else {
            full_ = true;
            const std::string full = std::string(prefix, plen) + kFullText;
            if (size + full.size() <= o_.cap_bytes) writeAll(fd_, full.data(), full.size());
        }
    }
    flock(fd_, LOCK_UN);
}

} // namespace bridge
