// See Supervisor.h.
#include "daemon/Supervisor.h"

#include "daemon/Log.h"
#include "shm/ClockShare.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <time.h>
#include <unistd.h>

namespace bridge {

namespace {

constexpr size_t kKeepTimes = 64;

void keep(std::vector<double>& v, double t) {
    if (v.size() >= kKeepTimes) v.erase(v.begin());
    v.push_back(t);
}

std::string describe(int status) {
    char b[64];
    if (WIFEXITED(status)) snprintf(b, sizeof b, "exit code %d", WEXITSTATUS(status));
    else if (WIFSIGNALED(status)) snprintf(b, sizeof b, "signal %d (%s)", WTERMSIG(status), strsignal(WTERMSIG(status)));
    else snprintf(b, sizeof b, "status 0x%x", unsigned(status));
    return b;
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    for (const char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (static_cast<unsigned char>(c) >= 0x20) out += c;
    }
    return out;
}

// The same plugged device: a bus address is unique while it is plugged in (the rest guards against a reused one).
bool sameDevice(const UsbDeviceInfo& a, const UsbDeviceInfo& b) {
    return a.bus == b.bus && a.address == b.address && a.vid == b.vid && a.pid == b.pid && a.serial == b.serial;
}

} // namespace

double monotonicSeconds() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return double(ts.tv_sec) + double(ts.tv_nsec) * 1e-9;
}

std::vector<std::string> selfCommand(int argc) {
    std::vector<std::string> parts;
    const int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        std::string all;
        char buf[4096];
        for (ssize_t n; (n = read(fd, buf, sizeof buf)) > 0;) all.append(buf, size_t(n));
        close(fd);
        for (size_t at = 0; at < all.size();) {
            const size_t end = all.find('\0', at);
            parts.push_back(all.substr(at, end == std::string::npos ? std::string::npos : end - at));
            if (end == std::string::npos) break;
            at = end + 1;
        }
    }
    const long keepN = long(parts.size()) - long(argc - 1);
    if (keepN < 1) return {"/proc/self/exe"};
    parts.resize(size_t(keepN));
    return parts;
}

Supervisor::Supervisor(Options o, std::vector<DeviceMatcher> m, DeviceWatcher& w, Log& l)
    : o_(std::move(o)), matchers_(std::move(m)), watcher_(w), log_(l) {}

Supervisor::~Supervisor() {
    if (started_) watcher_.stop();
    stopAll();
}

bool Supervisor::start(std::string& why) {
    if (!ClockShare::createSegment(o_.paths.shm_dir, why)) {
        why = "cannot create the clock segment in " + o_.paths.shm_dir + ": " + why;
        log_.line("%s", why.c_str());
        return false;
    }
    config_ = loadConfig(o_.paths.config, [this](const std::string& s) { log_.line("%s", s.c_str()); });
    log_.line("supervisor started: %zu device entries in %s", config_.devices.size(), o_.paths.config.c_str());
    if (!watcher_.start(
            [this](const std::vector<HotplugEvent>& batch) {   // a whole batch at once: one poll() sees all of it
                std::lock_guard<std::mutex> l(eventsMutex_);
                events_.insert(events_.end(), batch.begin(), batch.end());
            },
            why)) {
        why = "USB hotplug: " + why;
        log_.line("%s", why.c_str());
        return false;
    }
    started_ = true;
    return true;
}

const WorkerRecord* Supervisor::record(const std::string& id) const {
    const auto it = workers_.find(id);
    return it == workers_.end() ? nullptr : &it->second;
}

void Supervisor::run(const std::atomic<bool>& stop) {
    while (!stop.load(std::memory_order_relaxed)) {
        poll(monotonicSeconds());
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    log_.line("supervisor stopping");
    stopAll();
}

void Supervisor::poll(double now) {
    std::vector<HotplugEvent> events;
    {
        std::lock_guard<std::mutex> l(eventsMutex_);
        events.swap(events_);
    }
    // Rulings 54, 55. What is plugged in after all of these events first, so that whether a serial is shared, or a
    // box has a twin, is known before any of them is decided (at bridged's start every device comes in one batch);
    // then the removals, then the arrivals still plugged in (in port order, for a log in the same order every time).
    std::vector<UsbDeviceInfo> arrivals;
    for (const HotplugEvent& e : events) {
        if (maschineOwnAudio(e.info)) {   // Task 13: never served, whatever the config says; said at each arrival
            if (e.arrived)
                log_.line("device \"%s\" (%04x:%04x, port %s) is the Maschine+'s own audio interface, which Maschine "
                          "itself plays through: never served, whatever %s says", e.info.product.c_str(),
                          unsigned(e.info.vid), unsigned(e.info.pid), portPath(e.info).c_str(),
                          o_.paths.config.c_str());
            continue;
        }
        if (!matched(e.info)) continue;   // a device no back end takes (a keyboard, a hub): not ours, not logged
        const auto it = std::find_if(present_.begin(), present_.end(),
                                     [&](const UsbDeviceInfo& p) { return sameDevice(p, e.info); });
        if (e.arrived && it == present_.end()) present_.push_back(e.info);
        if (!e.arrived && it != present_.end()) present_.erase(it);
    }
    for (const HotplugEvent& e : events)
        if (!e.arrived) removed(e.info, now);
    for (const HotplugEvent& e : events) {
        const auto same = [&](const UsbDeviceInfo& p) { return sameDevice(p, e.info); };
        if (e.arrived && std::any_of(present_.begin(), present_.end(), same) &&
            std::none_of(arrivals.begin(), arrivals.end(), same))
            arrivals.push_back(e.info);
    }
    std::stable_sort(arrivals.begin(), arrivals.end(), [](const UsbDeviceInfo& a, const UsbDeviceInfo& b) {
        return portPath(a) < portPath(b);
    });
    for (const UsbDeviceInfo& u : arrivals) arrived(u, now);
    reap(now);
    for (auto& [id, w] : workers_) {
        if (w.running && w.stopping && !w.killed && now - w.termAt >= o_.term_grace_s) {
            log_.line("worker %s (pid %d) still running %.1f s after SIGTERM: SIGKILL", id.c_str(), int(w.pid),
                      o_.term_grace_s);
            kill(w.pid, SIGKILL);
            w.killed = true;
        }
        if (stopped_) continue;
        if (w.wanted && w.present && !w.running && now >= w.restartAt) spawn(w, id, now);
    }
}

bool Supervisor::matched(const UsbDeviceInfo& u) const {
    for (const DeviceMatcher& m : matchers_)
        if (m.matches && m.matches(u)) return true;
    return false;
}

void Supervisor::arrived(const UsbDeviceInfo& u, double now) {
    const bool shared = !u.serial.empty() && std::any_of(present_.begin(), present_.end(), [&](const UsbDeviceInfo& p) {
        return !sameDevice(p, u) && p.serial == u.serial;
    });
    const std::string port = portPath(u);
    const DeviceConfig* entry = config_.find(u.serial, u.product, u.port, shared);

    // Its id (ruling 55): the one it has (an arrival reported twice), else workerId(), unless another plugged device
    // has that workerId too or had it at some time since bridged started (an identical box: same model, same
    // serial), or its entry names its port: then twinId(). So once twins were seen, neither box takes the plain id
    // again, and an id never moves to the other box; a box already running under the plain id keeps it until it
    // is unplugged (renaming its segment would cut its audio).
    std::string id;
    for (const auto& [k, r] : workers_)
        if (r.present && sameDevice(r.info, u)) { id = k; break; }
    if (id.empty()) {
        const std::string base = workerId(u);
        if (std::any_of(present_.begin(), present_.end(),
                        [&](const UsbDeviceInfo& p) { return !sameDevice(p, u) && workerId(p) == base; }))
            twinned_.insert(base);
        id = twinned_.count(base) || (entry && !entry->port.empty()) ? twinId(base, port) : base;
        const auto t = workers_.find(id);
        if (t != workers_.end() && t->second.present) {   // two devices with one port path: cannot happen
            log_.line("device %s (\"%s\") at port %s: another device has that id (%d-%d); not served", id.c_str(),
                      u.product.c_str(), port.c_str(), t->second.info.bus, t->second.info.address);
            return;
        }
    }
    auto it = workers_.find(id);
    if (it == workers_.end()) {
        it = workers_.emplace(id, WorkerRecord{}).first;
        it->second.backoff = Backoff(o_.backoff);
    }
    WorkerRecord& w = it->second;
    w.info = u;
    w.present = true;
    w.wanted = false;
    w.serialShared = shared;
    char what[256];
    snprintf(what, sizeof what, "device %s (\"%s\", %04x:%04x, serial \"%s\", port %s)", id.c_str(),
             u.product.c_str(), unsigned(u.vid), unsigned(u.pid), u.serial.c_str(), port.c_str());

    if (!entry) {
        // A ready-to-paste entry: the serial (the product name if it has none, or if another plugged device reports
        // it too) and the first matcher's kind.
        std::string kind;
        for (const DeviceMatcher& m : matchers_)
            if (m.matches && m.matches(u)) { kind = m.kind; break; }
        if (shared)
            log_.line("%s: its serial is no use in %s, another plugged device has it too: match it by product name "
                      "(two of one model: add \"port\": \"%s\")", what, o_.paths.config.c_str(), port.c_str());
        log_.line("%s: not in %s; not served. To serve it, add to \"devices\": "
                  "{ \"match\": \"%s\", \"enabled\": true, \"mode\": \"%s\" }",
                  what, o_.paths.config.c_str(),
                  jsonEscape(u.serial.empty() || shared ? u.product : u.serial).c_str(), kind.c_str());
        return;
    }
    if (!entry->error.empty()) {
        log_.line("%s: its entry (line %d) has an error, see above; disabled", what, entry->line);
        return;
    }
    if (!entry->enabled) { log_.line("%s: disabled in config.json (line %d)", what, entry->line); return; }
    if (!findMatcher(matchers_, u, entry->mode)) {
        log_.line("%s: no back end for mode \"%s\" takes it (config.json line %d); not served", what,
                  entry->mode.c_str(), entry->line);
        return;
    }
    log_.line("%s plugged in: mode %s, config.json line %d", what, entry->mode.c_str(), entry->line);
    w.wanted = true;
    w.backoff.reset();
    w.restartAt = now;   // started by poll() right after the events
}

void Supervisor::removed(const UsbDeviceInfo& u, double now) {
    for (auto& [id, w] : workers_) {
        if (!w.present || !sameDevice(w.info, u)) continue;
        w.present = false;
        w.wanted = false;
        log_.line("device %s unplugged", id.c_str());
        if (w.running) terminate(w, now);
        else dropSegment(id);   // a crashed worker waiting for its restart left one
        return;
    }
}

void Supervisor::terminate(WorkerRecord& w, double now) {
    if (!w.running || w.stopping) return;
    kill(w.pid, SIGTERM);
    w.stopping = true;
    w.termAt = now;
}

void Supervisor::spawn(WorkerRecord& w, const std::string& id, double now) {
    const UsbDeviceInfo& u = w.info;
    char usb[64];
    snprintf(usb, sizeof usb, "%04x:%04x:%d:%d:%d", unsigned(u.vid), unsigned(u.pid), u.bus, u.address,
             (u.has_audio_class ? 1 : 0) | (u.has_audio_streaming ? 2 : 0));
    std::vector<std::string> args = o_.worker_command;
    for (const std::string& s : {std::string("--worker"), id, std::string("--serial"), u.serial,
                                 std::string("--product"), u.product, std::string("--usb"), std::string(usb),
                                 std::string("--port"), u.port, std::string("--config"), o_.paths.config,
                                 std::string("--shm-dir"), o_.paths.shm_dir, std::string("--log-dir"),
                                 o_.paths.log_dir})
        args.push_back(s);
    if (w.serialShared) args.push_back("--serial-shared");   // the worker finds the same config entry
    // Everything the child needs is made before fork(): between fork() and exec only async-signal-safe calls.
    std::vector<char*> argv;
    for (std::string& s : args) argv.push_back(s.data());
    argv.push_back(nullptr);
    const pid_t parent = getpid();

    const pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent) _exit(0);        // the supervisor died before prctl
        execv("/proc/self/exe", argv.data());     // this very program, even if its file was replaced meanwhile
        _exit(127);
    }
    if (pid < 0) {
        const double d = w.backoff.onExit(now, now);
        log_.line("worker %s: fork failed: %s; again in %.1f s", id.c_str(), strerror(errno), d);
        w.restartAt = now + d;
        return;
    }
    w.pid = pid;
    w.running = true;
    w.stopping = w.killed = false;
    ++w.starts;
    keep(w.startTimes, now);
    log_.line("worker %s started: pid %d", id.c_str(), int(pid));
}

void Supervisor::reap(double now) {
    for (auto& [id, w] : workers_) {
        if (!w.running) continue;
        int status = 0;
        const pid_t r = waitpid(w.pid, &status, WNOHANG);
        if (r == 0) continue;
        if (r < 0 && errno == EINTR) continue;
        w.running = false;
        w.lastStatus = r == w.pid ? status : 0;
        keep(w.exitTimes, now);
        const std::string how = r == w.pid ? describe(status) : std::string("lost (") + strerror(errno) + ")";
        if (w.stopping) {
            log_.line("worker %s (pid %d) stopped: %s", id.c_str(), int(w.pid), how.c_str());
            w.stopping = w.killed = false;
            w.restartAt = now;   // plugged in again meanwhile: start at once
            if (!(w.wanted && w.present)) dropSegment(id);   // a killed worker could not remove its own
        } else if (r == w.pid && WIFEXITED(status) && WEXITSTATUS(status) == kExitNothingToDo) {
            log_.line("worker %s (pid %d) has nothing to serve; not restarted", id.c_str(), int(w.pid));
            w.wanted = false;
            dropSegment(id);
        } else {
            ++w.crashes;
            const double d = w.backoff.onExit(w.startTimes.empty() ? now : w.startTimes.back(), now);
            w.restartAt = now + d;
            log_.line("worker %s (pid %d) ended: %s; restart in %.1f s", id.c_str(), int(w.pid), how.c_str(), d);
        }
    }
}

void Supervisor::dropSegment(const std::string& id) {
    // Only called with no live worker for `id` (this thread is the only one that starts them). Same rule as
    // ~Segment: unlink only the file that was looked at (inode checked again just before), a regular file of ours.
    const std::string path = o_.paths.shm_dir + "/bridge-" + id;
    struct stat a{}, b{};
    if (lstat(path.c_str(), &a) != 0 || !S_ISREG(a.st_mode) || a.st_uid != geteuid()) return;
    if (lstat(path.c_str(), &b) != 0 || a.st_dev != b.st_dev || a.st_ino != b.st_ino) return;
    if (unlink(path.c_str()) == 0) log_.line("removed the segment %s its worker left", path.c_str());
}

void Supervisor::stopAll() {
    stopped_ = true;
    double now = monotonicSeconds();
    for (auto& [id, w] : workers_) terminate(w, now);
    const double deadline = now + o_.term_grace_s;
    for (;;) {
        now = monotonicSeconds();
        reap(now);
        bool any = false;
        for (auto& [id, w] : workers_) any = any || w.running;
        if (!any) return;
        if (now >= deadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    for (auto& [id, w] : workers_) {
        if (!w.running) continue;
        log_.line("worker %s (pid %d) still running %.1f s after SIGTERM: SIGKILL", id.c_str(), int(w.pid),
                  o_.term_grace_s);
        kill(w.pid, SIGKILL);
        w.killed = true;
        int status = 0;
        while (waitpid(w.pid, &status, 0) < 0 && errno == EINTR) {}
        w.running = false;
        w.lastStatus = status;
        keep(w.exitTimes, monotonicSeconds());
        log_.line("worker %s (pid %d) stopped: %s", id.c_str(), int(w.pid), describe(status).c_str());
        w.stopping = w.killed = false;
        dropSegment(id);
    }
}

} // namespace bridge
