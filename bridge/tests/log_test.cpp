// bridged's log (ruling 26): /ni/bridge/logs/bridged-YYYYMMDD.log, a size cap that ends with one "log full" line,
// a lock-free path for real-time threads, every line prefixed with the pid and the worker's serial.
#include "daemon/Log.h"
#include "tests/Check.h"
#include "tests/ShmTest.h"

#include <atomic>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace bridge;

static std::string readFile(const std::string& path) {
    std::ifstream f(path);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

static std::vector<std::string> splitLines(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream in(s);
    for (std::string l; std::getline(in, l);) out.push_back(l);
    return out;
}

static int count(const std::string& hay, const std::string& needle) {
    int n = 0;
    for (size_t p = hay.find(needle); p != std::string::npos; p = hay.find(needle, p + 1)) ++n;
    return n;
}

// The file is named by today's date; each line carries the pid and the tag (the serial, or "supervisor").
static void linesArePrefixedAndFileIsDated() {
    TempDir dir;
    std::string path;
    {
        Log log({dir.path, "S0042"});
        log.line("hello %d", 7);
        log.rt("from a real-time thread %s", "ok");
        path = log.currentPath();
    }   // the destructor writes what is still queued
    char today[16];
    const time_t t = time(nullptr);
    tm local{};
    localtime_r(&t, &local);
    strftime(today, sizeof today, "%Y%m%d", &local);
    CHECK(path == dir.path + "/bridged-" + today + ".log");
    const std::vector<std::string> lines = splitLines(readFile(path));
    for (const auto& l : lines) printf("linesArePrefixedAndFileIsDated: %s\n", l.c_str());
    CHECK(lines.size() == 2);
    if (lines.size() != 2) return;
    const std::string tag = "[" + std::to_string(getpid()) + " S0042] ";
    CHECK(lines[0].find(tag + "hello 7") != std::string::npos);
    CHECK(lines[1].find(tag + "from a real-time thread ok") != std::string::npos);
    CHECK(lines[0].rfind(std::string(today, 4) + "-", 0) == 0);   // starts with the date
}

// The cap: nothing more after it but one "log full" line, also with two processes writing the same file.
static void capEndsWithOneLogFullLine() {
    TempDir dir;
    const uint64_t cap = 8192;
    std::string path;
    pid_t child = fork();
    if (child == 0) {
        {
            Log log({dir.path, "child", cap});
            for (int i = 0; i < 400; ++i) log.line("child line %d with some text to fill the file", i);
        }
        _exit(0);
    }
    {
        Log log({dir.path, "parent", cap});
        for (int i = 0; i < 400; ++i) log.line("parent line %d with some text to fill the file", i);
        path = log.currentPath();
    }
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    const std::string text = readFile(path);
    printf("capEndsWithOneLogFullLine: %zu bytes, %d lines, %d \"log full\"\n", text.size(), count(text, "\n"),
           count(text, "log full"));
    CHECK(text.size() <= cap);
    CHECK(text.size() > cap - 300);
    CHECK(count(text, "log full") == 1);
    if (count(text, "log full") != 1)
        printf("capEndsWithOneLogFullLine: the end:\n%s", text.substr(text.size() > 600 ? text.size() - 600 : 0).c_str());
    const std::vector<std::string> lines = splitLines(text);
    CHECK(!lines.empty() && lines.back().find("log full") != std::string::npos);
    CHECK(!text.empty() && text.back() == '\n');
}

// Real-time lines from several threads at once all arrive, in order per thread; on overflow they are counted, and
// the count is written, never waited for.
static void realTimeLinesFromManyThreads() {
    TempDir dir;
    std::string path;
    uint64_t dropped = 0;
    {
        Log log({dir.path, "rt"});
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t)
            threads.emplace_back([&log, t] {
                for (int i = 0; i < 200; ++i) {
                    log.rt("thread %d line %d", t, i);
                    if (i % 50 == 49) std::this_thread::sleep_for(std::chrono::milliseconds(30));
                }
            });
        for (auto& th : threads) th.join();
        log.flush();
        dropped = log.droppedRt();
        path = log.currentPath();
    }
    const std::string text = readFile(path);
    const std::vector<std::string> lines = splitLines(text);
    long got = 0;
    for (int t = 0; t < 4; ++t) {
        int last = -1;
        bool ordered = true;
        for (const auto& l : lines) {
            int tt, i;
            const size_t at = l.find("thread ");
            if (at != std::string::npos && sscanf(l.c_str() + at, "thread %d line %d", &tt, &i) == 2 && tt == t) {
                if (i <= last) ordered = false;
                last = i;
                ++got;
            }
        }
        CHECK(ordered);
    }
    printf("realTimeLinesFromManyThreads: %ld lines arrived, %llu dropped\n", got, (unsigned long long)dropped);
    CHECK(got + long(dropped) == 800);
    if (dropped) CHECK(count(text, "real-time log lines dropped") >= 1);

    // A burst far beyond the queue: the producer never blocks, the overflow is counted and reported.
    TempDir dir2;
    {
        Log log({dir2.path, "burst"});
        for (int i = 0; i < 5000; ++i) log.rt("burst %d", i);
        dropped = log.droppedRt();
        log.flush();
        path = log.currentPath();
    }
    printf("realTimeLinesFromManyThreads: burst of 5000, %llu dropped\n", (unsigned long long)dropped);
    CHECK(dropped > 0);
    CHECK(count(readFile(path), "real-time log lines dropped") >= 1);
}

// A log directory that cannot be made: lines go to stderr, nothing crashes.
static void unwritableDirFallsBackToStderr() {
    Log log({"/proc/no-such-dir/logs", "x"});
    log.line("this goes to stderr");
    log.rt("and this");
    log.flush();
    CHECK(log.currentPath().empty());
}

// Retention: opening a day's file keeps the newest 14 bridged-YYYYMMDD.log (today's among them), deletes older
// ones, and leaves every other file alone.
static void keepsTheNewest14Files() {
    TempDir dir;
    std::vector<std::string> old;
    for (int day = 1; day <= 20; ++day) {
        char name[40];
        snprintf(name, sizeof name, "bridged-202001%02d.log", day);
        std::ofstream(dir.file(name)) << "old\n";
        old.push_back(name);
    }
    std::ofstream(dir.file("notes.txt")) << "mine\n";
    std::ofstream(dir.file("bridged-2020x101.log")) << "not a dated log\n";
    std::string path;
    {
        Log log({dir.path, "keep"});
        log.line("today");
        path = log.currentPath();
    }
    auto exists = [](const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; };
    int kept = 0;
    for (int i = 0; i < 20; ++i) {
        const bool e = exists(dir.file(old[size_t(i)]));
        kept += e;
        CHECK(e == (i >= 7));   // the 13 newest old ones + today's = 14
    }
    printf("keepsTheNewest14Files: %d of 20 old files kept, today's %s\n", kept, exists(path) ? "kept" : "gone");
    CHECK(exists(path) && exists(dir.file("notes.txt")) && exists(dir.file("bridged-2020x101.log")));
}

int main() {
    keepsTheNewest14Files();
    linesArePrefixedAndFileIsDated();
    capEndsWithOneLogFullLine();
    realTimeLinesFromManyThreads();
    unwritableDirFallsBackToStderr();
    printf("log_test: %d failed\n", checkFailures);
    return checkExit();
}
