// The log: content, size limit, and no harm from a missing or full card.
#include "io/Log.h"
#include "tests/Check.h"
#include "tests/HangingCard.h"
#include "tests/Threads.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <dlfcn.h>
#include <fstream>
#include <new>
#include <signal.h>
#include <sstream>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using touchingpads::Log;

namespace {

std::atomic<int> syncs{0};
std::atomic<bool> noMemory{false};

} // namespace

/// In place of glibc's: counts, so that the test knows when the log asks for its text to be put on the card.
extern "C" int fdatasync(int) noexcept
{
    ++syncs;
    return 0;
}
/// In place of glibc's: opening a file can be made to throw, as anything may that needs memory.
extern "C" FILE *fopen(const char *path, const char *mode)
{
    if (noMemory)
        throw std::bad_alloc();
    static const auto real = reinterpret_cast<FILE *(*)(const char *, const char *)>(dlsym(RTLD_NEXT, "fopen"));
    return real(path, mode);
}

namespace {

std::string makeFolder()
{
    char dir[] = "/tmp/tp-log-XXXXXX";
    const char *made = mkdtemp(dir);
    CHECK(made);
    setenv("TOUCHINGPADS_LOG_DIR", dir, 1);
    return dir;
}

/// All log files of the folder, one after the other; count gets their number.
std::string readAll(const std::string &dir, int &count)
{
    std::stringstream all;
    count = 0;
    if (DIR *d = opendir(dir.c_str())) {
        while (const dirent *e = readdir(d))
            if (e->d_name[0] != '.') {
                ++count;
                all << std::ifstream(dir + "/" + e->d_name).rdbuf();
            }
        closedir(d);
    }
    return all.str();
}

double msSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void hangingCard()
{
    HangingCard card(makeFolder());
    static Log log;
    log.start();
    log.line("stuck");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    auto start = std::chrono::steady_clock::now();
    log.stop();
    CHECK(msSince(start) < 300);

    start = std::chrono::steady_clock::now();  // the old thread still hangs: no log, but no wait either
    log.start();
    log.line("lost");
    log.stop();
    CHECK(msSince(start) < 50);

    card.wakeUp();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    log.start();
    log.line("works again");
    log.stop();
    const std::string text = card.read();
    CHECK(text.find("stuck\n") != std::string::npos && text.find("works again\n") != std::string::npos);
    CHECK(text.find("lost\n") == std::string::npos);
}

/// Only the lines that may be many stop first. The others are what explains a trouble, and it may come late.
void chatterStopsFirst()
{
    const std::string dir = makeFolder();
    static Log log(6000, 5000);
    for (int run = 0; run < 2; ++run) {
        log.start();
        for (int i = 0; i < 200; ++i)
            log.chatter("chatter %d that may stop", i);
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        log.line("important %d", run);
        log.stop();
    }
    int files = 0;
    const std::string text = readAll(dir, files);
    CHECK(text.size() > 4900 && text.size() < 5200);
    CHECK(text.find("important 0\n") != std::string::npos && text.find("important 1\n") != std::string::npos);
    CHECK(text.find("chatter 199") == std::string::npos);
    const size_t told = text.find("the log is long");  // and says so, once
    CHECK(told != std::string::npos && text.find("the log is long", told + 1) == std::string::npos);
    log.start();
    for (int i = 0; i < 200; ++i)
        log.line("ordinary %d, up to the second limit", i);
    log.stop();
    const std::string more = readAll(dir, files);
    CHECK(more.size() > 5900 && more.size() <= 6000);
}

/// On the card, not only in memory: at once for what matters, else every 2 s, and never for nothing.
void reachesTheCard()
{
    const auto waitFor = [](int wanted, int ms) {
        for (int i = 0; i < ms / 5 && syncs < wanted; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return syncs == wanted;
    };
    makeFolder();
    static Log log;
    syncs = 0;
    log.start();
    auto start = std::chrono::steady_clock::now();
    log.urgent("now");
    CHECK(waitFor(1, 1000));
    CHECK(msSince(start) < 150);  // it does not wait for the writer's next turn
    start = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    for (int i = 0; i < 4; ++i) {
        log.line("ordinary %d", i);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    CHECK(syncs == 1);
    CHECK(waitFor(2, 3000));
    CHECK(msSince(start) > 1700 && msSince(start) < 2600);
    std::this_thread::sleep_for(std::chrono::milliseconds(2300));
    CHECK(syncs == 2);  // nothing new
    log.line("the last one");
    log.stop();
    CHECK(syncs == 3);
}

/// An exception on the log's thread would end Maschine.
void survivesExceptions()
{
    const std::string dir = makeFolder();
    static Log log;
    noMemory = true;
    log.start();
    log.line("lost");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    log.line("lost as well");
    const auto start = std::chrono::steady_clock::now();
    log.stop();
    CHECK(msSince(start) < 150);
    noMemory = false;
    log.start();
    log.line("works again");
    log.stop();
    int files = 0;
    CHECK(readAll(dir, files).find("works again\n") != std::string::npos);
}

/// The name is for top and ps. The signals are Maschine's: its handlers must not run here.
void threadIsMarked()
{
    makeFolder();
    static Log log;
    log.start();
    CHECK(waitForThread("tp-log"));
    CHECK(blocksAllSignals("tp-log"));
    log.stop();
    CHECK(!hasThread("tp-log"));
}

} // namespace

int main()
{
    threadIsMarked();
    chatterStopsFirst();
    reachesTheCard();
    int files = 0;
    {
        const std::string dir = makeFolder();
        static Log log;
        log.start();
        log.line("first %d", 1);
        log.stop();
        log.start();  // the same process goes on in the same file
        log.line("second %s", "two");
        log.stop();
        const std::string text = readAll(dir, files);
        CHECK(files == 1);
        CHECK(text.find("first 1\n") != std::string::npos && text.find("second two\n") > text.find("first 1\n"));
        CHECK(text.find("second two\n") != std::string::npos);
    }
    {
        const std::string dir = makeFolder();
        static Log log(1000);
        for (int run = 0; run < 3; ++run) {
            log.start();
            for (int i = 0; i < 50; ++i)
                log.line("line %d of a log that must not grow for ever", i);
            log.stop();
        }
        const std::string text = readAll(dir, files);
        CHECK(text.size() > 500 && text.size() <= 1000);
    }
    {
        const std::string dir = makeFolder(), missing = dir + "/card";
        setenv("TOUCHINGPADS_LOG_DIR", missing.c_str(), 1);
        static Log log;
        const auto start = std::chrono::steady_clock::now();
        log.start();
        for (int i = 0; i < 5000; ++i)
            log.line("nowhere to go %d", i);
        log.stop();
        CHECK(msSince(start) < 300);
        CHECK(readAll(dir, files).empty() && files == 0);
        mkdir(missing.c_str(), 0700);  // the card is there at the next start
        log.start();
        log.line("found it");
        log.stop();
        CHECK(readAll(missing, files).find("found it\n") != std::string::npos && files == 1);
    }
    {
        const std::string dir = makeFolder();  // a full card: every write past 100 bytes fails
        signal(SIGXFSZ, SIG_IGN);
        rlimit limit{};
        getrlimit(RLIMIT_FSIZE, &limit);
        const rlimit full{100, limit.rlim_max};
        setrlimit(RLIMIT_FSIZE, &full);
        static Log log;
        for (int run = 0; run < 2; ++run) {
            log.start();
            for (int i = 0; i < 5000; ++i)
                log.line("no room %d", i);
            log.stop();
        }
        setrlimit(RLIMIT_FSIZE, &limit);
        const std::string text = readAll(dir, files);
        CHECK(files == 1 && !text.empty() && text.size() <= 100);
    }
    hangingCard();
    survivesExceptions();
    printf("log_test: %d failed\n", checkFailures);
    return checkExit();
}
