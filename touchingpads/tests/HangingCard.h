// A card that hangs: every file the log could open in the next seconds is a FIFO that nobody reads.
#pragma once

#include "tests/Check.h"

#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

class HangingCard {
public:
    explicit HangingCard(const std::string &dir) : dir_(dir)
    {
        const time_t now = time(nullptr);
        for (int i = 0; i < 5; ++i) {
            const time_t t = now + i;
            tm local{};
            localtime_r(&t, &local);
            char stamp[32];
            strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
            CHECK(mkfifo((dir_ + "/touchingpads-" + stamp + "-" + std::to_string(getpid()) + ".txt").c_str(), 0600) == 0);
        }
    }
    ~HangingCard()
    {
        for (const int fd : readers_)
            close(fd);
    }

    void wakeUp()
    {
        if (DIR *d = opendir(dir_.c_str())) {
            while (const dirent *e = readdir(d))
                if (e->d_name[0] != '.')
                    readers_.push_back(open((dir_ + "/" + e->d_name).c_str(), O_RDONLY | O_NONBLOCK));
            closedir(d);
        }
    }

    /// What has been written since it woke up.
    std::string read()
    {
        std::string all;
        for (const int fd : readers_) {
            std::string text(65536, '\0');
            const ssize_t n = ::read(fd, text.data(), text.size());
            all.append(text, 0, n > 0 ? static_cast<size_t>(n) : 0);
        }
        return all;
    }

private:
    std::string dir_;
    std::vector<int> readers_;
};
