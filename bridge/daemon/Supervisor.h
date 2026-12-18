// bridged's supervisor (ruling 23): the root process systemd runs (bridged.service). It creates the clock segment,
// reads config.json, watches USB hotplug, and runs one worker process per enabled device that is plugged in:
// `bridged --worker <id> ...` (Daemon.h), a fork and exec of its own command, so a fault in one device's code can
// silence only that device.
//
//  - A worker that ends without being asked to (a crash, an exit code other than 0 and kExitNothingToDo) is started
//    again after 1, 2, 4 ... 30 s; the delay is back to 1 s after a worker ran 60 s (Backoff).
//  - A device unplugged: its worker gets SIGTERM (it stops cleanly and removes its segment). Plugged in again: a new
//    worker at once.
//  - stopAll() (SIGTERM to bridged): SIGTERM to every worker, SIGKILL to those still running 2 s later, all reaped.
//  - A worker that ends and is not started again (device gone, stop asked, SIGKILLed, nothing to do) has its
//    segment removed by the supervisor if the worker could not remove it itself, so no stale segment stays.
//  - Workers get PR_SET_PDEATHSIG SIGTERM, so a supervisor killed outright takes them with it.
//  - Config is read at start (and by each worker when it starts); a change takes effect with the next worker start
//    of that device (replug) or a restart of bridged.
//  - Ids (rulings 54, 55): a device's worker, log and segment are named workerId() (model and serial). Once two
//    plugged devices had the same workerId() (identical boxes: same model, same serial) at some time since bridged
//    started, every box with that workerId() arriving later gets twinId() (the id and its port), and so does a
//    device whose config entry names its port; a box already running under the plain id keeps it until unplugged.
//    So an id never moves to the other box while bridged runs; the plain id names a box only while it is the only
//    one of its model and serial seen. The devices present at start come in one batch (DeviceWatcher), so twins
//    plugged in then both get twinId(), whatever order they are reported in. To keep a twin's id across restarts
//    of bridged even when it is plugged in alone, give it a "port" entry. A serial picks a config entry only while
//    no other plugged device reports it (Config::find's serial_shared): Elektron boxes all report 000000000001.
//
// Single-threaded: start(), poll(), stopAll() and record() from one thread. Hotplug events may arrive on the
// watcher's thread; they are queued and handled in poll().
#pragma once

#include "daemon/Config.h"
#include "daemon/Matcher.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <sys/types.h>
#include <vector>

namespace bridge {

class Log;

struct DaemonPaths {
    std::string config = "/ni/bridge/config.json";
    std::string shm_dir = "/dev/shm";
    std::string log_dir = "/ni/bridge/logs";
};

// A worker's exit code when its device is not to be served (disabled, not in config, no back end): not restarted.
constexpr int kExitNothingToDo = 3;

class Backoff {
public:
    struct Params {
        double first_s = 1.0, max_s = 30.0, healthy_s = 60.0;
    };
    explicit Backoff(Params p) : p_(p), next_(p.first_s) {}
    // A worker started at `started` ended (unasked) at `ended`: the delay before the next start.
    double onExit(double started, double ended) {
        if (ended - started >= p_.healthy_s) next_ = p_.first_s;
        const double d = next_;
        next_ = std::min(next_ * 2.0, p_.max_s);
        return d;
    }
    void reset() { next_ = p_.first_s; }

private:
    Params p_;
    double next_;
};

struct WorkerRecord {
    UsbDeviceInfo info;
    bool present = false;            // plugged in
    bool wanted = false;             // to be served (config, matcher)
    bool serialShared = false;       // another plugged device reported the same serial when this one arrived
    pid_t pid = 0;
    bool running = false;
    bool stopping = false;           // SIGTERM sent by the supervisor: the exit is not a crash
    bool killed = false;             // SIGKILL sent
    double termAt = 0;
    double restartAt = 0;            // wanted and not running: when to start again
    int starts = 0, crashes = 0;
    int lastStatus = 0;              // waitpid status of the last exit
    std::vector<double> startTimes, exitTimes;   // monotonic seconds (the last 64 kept)
    Backoff backoff{Backoff::Params{}};
};

class Supervisor {
public:
    struct Options {
        DaemonPaths paths;
        std::vector<std::string> worker_command;   // the program and its leading arguments (selfCommand())
        Backoff::Params backoff;
        double term_grace_s = 2.0;
    };
    Supervisor(Options, std::vector<DeviceMatcher>, DeviceWatcher&, Log&);
    ~Supervisor();   // stopAll()
    Supervisor(const Supervisor&) = delete;
    Supervisor& operator=(const Supervisor&) = delete;

    // Creates <shm_dir>/bridge-clock (Task 4: a failure here is fatal, systemd starts bridged again), reads
    // config.json, starts the watcher.
    bool start(std::string& why);
    void poll(double now);                          // now: CLOCK_MONOTONIC seconds
    void run(const std::atomic<bool>& stop);        // poll() every 20 ms until stop, then stopAll()
    void stopAll();
    const WorkerRecord* record(const std::string& id) const;

private:
    bool matched(const UsbDeviceInfo&) const;   // some back end takes it
    void arrived(const UsbDeviceInfo&, double now);
    void removed(const UsbDeviceInfo&, double now);
    void spawn(WorkerRecord&, const std::string& id, double now);
    void terminate(WorkerRecord&, double now);
    void reap(double now);
    void dropSegment(const std::string& id);   // a dead worker's /dev/shm/bridge-<id>, see Supervisor.cpp

    const Options o_;
    const std::vector<DeviceMatcher> matchers_;
    DeviceWatcher& watcher_;
    Log& log_;
    Config config_;
    bool started_ = false;
    bool stopped_ = false;   // stopAll() was called: no worker starts again
    std::map<std::string, WorkerRecord> workers_;
    std::vector<UsbDeviceInfo> present_;   // every plugged device a matcher takes, as of the events handled
    std::set<std::string> twinned_;        // workerId()s two plugged devices had at once (ruling 55); never shrinks

    std::mutex eventsMutex_;
    std::vector<HotplugEvent> events_;
};

// The command that runs this program again: the leading part of /proc/self/cmdline before main's own arguments
// (argc - 1 of them). Run under a loader (ld-linux.so --library-path ... prog), it keeps the loader and its options.
std::vector<std::string> selfCommand(int argc);

double monotonicSeconds();

} // namespace bridge
