// The log: content, size limit, and no harm from a missing or full card.
#include "io/Log.h"
#include "tests/Check.h"

#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <signal.h>
#include <sstream>
#include <string>
#include <sys/resource.h>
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
        setenv("TOUCHINGPADS_LOG_DIR", "/nonexistent/card", 1);
        static Log log;
        log.start();
        for (int i = 0; i < 5000; ++i)
            log.line("nowhere to go %d", i);
        log.stop();
    }
    {
        makeFolder();  // a full card: every write past 100 bytes fails
        signal(SIGXFSZ, SIG_IGN);
        rlimit limit{};
        getrlimit(RLIMIT_FSIZE, &limit);
        const rlimit full{100, limit.rlim_max};
        setrlimit(RLIMIT_FSIZE, &full);
        static Log log;
        log.start();
        for (int i = 0; i < 5000; ++i)
            log.line("no room %d", i);
        log.stop();
        setrlimit(RLIMIT_FSIZE, &limit);
    }
    printf("log_test: %d failed\n", checkFailures);
    return checkExit();
}
