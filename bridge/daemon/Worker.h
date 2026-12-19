// One device's worker process (ruling 23): `bridged --worker <id> ...` (Daemon.h).
//
//  1. Reads config.json and finds the device's entry; none, disabled, an error, or no matcher for its mode:
//     exits with kExitNothingToDo (the supervisor does not restart it).
//  2. Makes the back end with the matcher, maps the entry's source names to the device's sources (unknown names:
//     one warning each, ignored; none left, or "sources" empty: all of them).
//  3. Creates its segment <shm_dir>/bridge-<id>, always a new file: a segment left by a dead worker is replaced,
//     never reused (readers re-attach). The rings run at Maschine's rate as the clock segment has it, else 44.1 kHz.
//  4. Starts the DeviceEngine with the fixed delay of the entry's profile (targetDelayFrames), then runs the clock
//     thread (SCHED_FIFO 70): pollClock() every millisecond, re-opening the clock segment if it was missing.
//  5. On SIGTERM (stop): engine.stop(), the segment removed, exit 0. Every 60 s one line of engine counters
//     ("counters:") and, if the back end has any, one of its diagnostics ("usb:", Backend::diagnostics()).
#pragma once

#include "daemon/Config.h"
#include "daemon/Matcher.h"
#include "daemon/Supervisor.h"

#include <atomic>
#include <string>
#include <vector>

namespace bridge {

class Log;

struct WorkerOptions {
    DaemonPaths paths;
    std::string id;        // segment name, see workerId() and twinId()
    UsbDeviceInfo info;
    bool serial_shared = false;   // another plugged device reports the same serial (Config::find)
};

// The caller's part of the fixed delay (DeviceEngine's target_delay_frames, in Maschine frames), per profile:
//   low  = one Maschine block (128) + one device transfer in Maschine frames: what a reader needs at least
//          (DeviceEngine.h); the engine adds its resampler lookahead and a 2 ms margin.
//   safe = low + 2 ms. With Overbridge's larger transfers in safe (Task 9: 24 blocks instead of 10, about 2 ms more)
//          this gives about 4 ms more than low in all, the spec's 7 vs 11 ms (7.3). For a class-compliant device
//          (1 ms periods in both profiles) safe is 2 ms more margin against late transfers.
// transfer_frames 0 (unknown): 1 ms of device frames.
int targetDelayFrames(Profile, double maschine_rate, double device_rate, int transfer_frames);

constexpr int kMaschineBlock = 128;          // Maschine+'s audio block
constexpr uint32_t kRingFrames = 48000;      // 1 s at 48 kHz (Segment.h)

// Runs until `stop` (or forever if the entry has sim_ignore_sigterm). Returns the process's exit code: 0 stopped,
// kExitNothingToDo, 1 a failure (the supervisor restarts it with backoff).
int runWorker(const WorkerOptions&, const std::vector<DeviceMatcher>&, Log&, const std::atomic<bool>& stop);

} // namespace bridge
