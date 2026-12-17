// The log: content, size limit, and no harm from a missing or full card.
#include "io/Log.h"
#include "tests/Check.h"
#include "tests/HangingCard.h"

#include <chrono>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <signal.h>
#include <sstream>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using touchingpads::Log;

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

} // namespace

int main()
{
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
    printf("log_test: %d failed\n", checkFailures);
    return checkExit();
}
