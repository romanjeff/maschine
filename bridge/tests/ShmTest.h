// Helpers for the shared-memory tests: a private temporary directory (never /dev/shm) removed with everything in
// it when the test ends, failed or not, and a small device layout.
#pragma once

#include "shm/Segment.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct TempDir {
    std::string path;
    TempDir() {
        char tmpl[] = "/tmp/bridge-shm-test-XXXXXX";
        const char* p = mkdtemp(tmpl);
        if (!p) { perror("mkdtemp"); std::abort(); }
        path = p;
    }
    ~TempDir() { removeTree(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    std::string file(const std::string& name) const { return path + "/" + name; }

    static void removeTree(const std::string& dir) {
        if (DIR* d = opendir(dir.c_str())) {
            while (dirent* e = readdir(d)) {
                const std::string name = e->d_name;
                if (name == "." || name == "..") continue;
                const std::string p = dir + "/" + name;
                struct stat st;
                if (lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) removeTree(p);
                else unlink(p.c_str());
            }
            closedir(d);
        }
        rmdir(dir.c_str());
    }
};

inline bridge::SourceInfo sourceInfo(const char* name, int channels) {
    bridge::SourceInfo s{};
    std::snprintf(s.name, sizeof s.name, "%s", name);
    s.channels = uint8_t(channels);
    return s;
}

// Three sources (stereo, mono, stereo) and one stereo destination.
inline bridge::SegmentLayout testLayout(const std::string& serial, uint32_t ring_frames = 4800) {
    bridge::SegmentLayout l;
    l.rate = 48000;
    l.device_name = "Test Box";
    l.serial = serial;
    l.sources = {sourceInfo("Main", 2), sourceInfo("Track 1", 1), sourceInfo("Track 2", 2)};
    l.destinations = {sourceInfo("Main In", 2)};
    l.ring_frames = ring_frames;
    return l;
}

inline uint64_t nowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}
