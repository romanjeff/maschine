// bridged's supervisor and workers (rulings 23, 24): real child processes, run from this test program itself (it
// is a worker when its command line says --worker, exactly as bridged is), simulated devices from a fake hotplug
// source, and temporary directories for the config, the shared memory and the log. No root, no USB.
#include "daemon/Config.h"
#include "daemon/Daemon.h"
#include "daemon/Log.h"
#include "daemon/SimBackend.h"
#include "daemon/Supervisor.h"
#include "daemon/Worker.h"
#include "shm/BridgeClient.h"
#include "shm/ClockShare.h"
#include "shm/Segment.h"
#include "tests/Check.h"
#include "tests/ShmTest.h"

#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace bridge;

namespace {

int gArgc = 0;
char** gArgv = nullptr;

// The simulated device of the sim matcher: three sources, 48 kHz, 48-frame transfers, real-time mode.
std::vector<DeviceMatcher> simMatchers() {
    DeviceMatcher m;
    m.kind = "sim";
    m.matches = [](const UsbDeviceInfo& u) { return u.vid == 0; };   // pid: the model
    m.make = [](const UsbDeviceInfo& u, const DeviceConfig&) -> std::unique_ptr<Backend> {
        DeviceDescription d;
        d.name = u.product;
        d.serial = u.serial;
        d.rate = 48000.0;
        d.sources = {sourceInfo("Main", 2), sourceInfo("Track 1", 1), sourceInfo("Track 2", 2)};
        return std::make_unique<SimBackend>(d, 30.0, 0.05, 48, 1, false);
    };
    return {m};
}

class FakeWatcher : public DeviceWatcher {
public:
    bool start(std::function<void(const std::vector<HotplugEvent>&)> cb, std::string&) override {
        cb_ = std::move(cb);
        return true;
    }
    void stop() override { cb_ = nullptr; }
    void arrive(const UsbDeviceInfo& u) { if (cb_) cb_({{true, u}}); }
    void leave(const UsbDeviceInfo& u) { if (cb_) cb_({{false, u}}); }
private:
    std::function<void(const std::vector<HotplugEvent>&)> cb_;
};

UsbDeviceInfo simDevice(const std::string& serial, const std::string& product) {
    UsbDeviceInfo u;
    u.serial = serial;
    u.product = product;
    u.bus = 1;
    u.address = 7;
    return u;
}

// The worker id (segment and log name) of a sim device (vid and pid 0) with this serial: workerId().
std::string sid(const std::string& serial) { return "0000-0000-" + serial; }

// The device name in a segment's header.
std::string segmentName(const std::string& path) {
    char raw[sizeof(SegmentHeader)] = {};
    std::ifstream f(path, std::ios::binary);
    f.read(raw, sizeof raw);
    const char* name = raw + offsetof(SegmentHeader, device_name);
    return std::string(name, strnlen(name, sizeof(SegmentHeader::device_name)));
}

double monoNow() { return double(nowNs()) * 1e-9; }

std::string readFile(const std::string& path) {
    std::ifstream f(path);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

int count(const std::string& hay, const std::string& needle) {
    int n = 0;
    for (size_t p = hay.find(needle); p != std::string::npos; p = hay.find(needle, p + 1)) ++n;
    return n;
}

bool exists(const std::string& path) { struct stat st; return stat(path.c_str(), &st) == 0; }

// Everything a test needs: temp dirs, a config, a log, a fake watcher and the supervisor.
struct Rig {
    TempDir dir;
    std::string shm, logs, config;
    FakeWatcher watcher;
    std::unique_ptr<Log> log;
    std::unique_ptr<Supervisor> sup;

    explicit Rig(const std::string& configText, Backoff::Params backoff = {}, double grace = 2.0,
                 std::vector<DeviceMatcher> matchers = simMatchers()) {
        shm = dir.file("shm");
        logs = dir.file("logs");
        config = dir.file("config.json");
        mkdir(shm.c_str(), 0755);
        std::ofstream(config) << configText;
        log = std::make_unique<Log>(Log::Options{logs, "supervisor"});
        Supervisor::Options o;
        o.paths = {config, shm, logs};
        o.worker_command = selfCommand(gArgc);
        o.backoff = backoff;
        o.term_grace_s = grace;
        sup = std::make_unique<Supervisor>(o, std::move(matchers), watcher, *log);
        std::string why;
        const bool ok = sup->start(why);
        CHECK(ok);
        if (!ok) printf("supervisor start: %s\n", why.c_str());
    }
    ~Rig() {
        sup.reset();   // stops and reaps every worker
        log.reset();
        int status;
        CHECK(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD);   // no child left behind
    }
    std::string logText() { log->flush(); return readFile(log->currentPath()); }
    // Polls the supervisor every 10 ms until `until` (monotonic seconds) or pred() is true.
    template <class Pred> bool pollUntil(double until, Pred pred) {
        while (monoNow() < until) {
            sup->poll(monoNow());
            if (pred()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        sup->poll(monoNow());
        return pred();
    }
    const WorkerRecord* rec(const std::string& id) { return sup->record(id); }
};

// Maschine's clock as the plug-ins publish it: a ClockShare of this process, one 128-frame block at 44.1 kHz every
// 2.9 ms of real time, paced by absolute deadlines.
struct ClockPump {
    ClockShare cs;
    double t0 = 0;
    int64_t k = 0;
    FrameIndex last = 0;
    bool attach(const std::string& shm) {
        std::string why;
        const bool ok = cs.attach(shm, why);
        if (!ok) printf("clock attach: %s\n", why.c_str());
        t0 = monoNow();
        return ok;
    }
    // Publishes every block due by now; sleeps until the next one is due.
    void step() {
        const double due = t0 + double(k) * 128.0 / 44100.0;
        const double now = monoNow();
        if (due > now) std::this_thread::sleep_for(std::chrono::duration<double>(due - now));
        last = cs.blockStartAt(128, 44100.0, k * 128, nowNs());
        ++k;
    }
};

std::string simEntry(const std::string& match, const std::string& extra = "") {
    return "{ \"match\": \"" + match + "\", \"enabled\": true, \"mode\": \"sim\"" + extra + " }";
}

} // namespace

// The backoff of a crashed worker: 1, 2, 4 ... 30 s, back to 1 s after 60 s of healthy running.
static void backoffDoublesAndResets() {
    Backoff b{Backoff::Params{}};
    double t = 100.0;
    std::vector<double> got;
    for (int i = 0; i < 8; ++i) {
        const double d = b.onExit(t, t + 0.5);   // started at t, crashed 0.5 s later
        got.push_back(d);
        t += 0.5 + d;
    }
    CHECK((got == std::vector<double>{1, 2, 4, 8, 16, 30, 30, 30}));
    CHECK(b.onExit(t, t + 59.0) == 30);   // 59 s is not healthy yet
    CHECK(b.onExit(t, t + 60.0) == 1);    // 60 s is
    CHECK(b.onExit(t, t + 1.0) == 2);
}

// At start the supervisor creates the clock segment (Task 4 carry); without it, start fails with the reason.
static void clockSegmentAtStart() {
    {
        Rig r("{\"devices\": []}");
        CHECK(exists(r.shm + "/bridge-clock"));
        CHECK(count(r.logText(), "no devices") == 0);
    }
    TempDir dir;
    FakeWatcher w;
    Log log({dir.file("logs"), "supervisor"});
    Supervisor::Options o;
    o.paths = {dir.file("config.json"), dir.file("no-such-dir"), dir.file("logs")};
    o.worker_command = selfCommand(gArgc);
    Supervisor sup(o, simMatchers(), w, log);
    std::string why;
    CHECK(!sup.start(why));
    printf("clockSegmentAtStart: without a shm dir: %s\n", why.c_str());
    CHECK(why.find("clock") != std::string::npos);
}

// Two devices at once, each its own worker process: the segments appear, the workers read Maschine's clock from a
// real ClockShare writer (Task 6 carry: pollClock end to end), lock and write audio a Receiver can read; profile and
// sources come from config.json. Unplugged: the worker stops cleanly (not a crash) and its segment is gone.
static void workersRunDevicesEndToEnd() {
    Rig r("{ \"devices\": [\n" +
          simEntry("Sim Box A", ", \"profile\": \"low\", \"sources\": [\"Main\", \"Track 2\"], \"name\": \"Box A\"") +
          ",\n" + simEntry("SB-0002", ", \"profile\": \"safe\"") + "\n] }\n");
    ClockPump clock;
    CHECK(clock.attach(r.shm));
    const UsbDeviceInfo a = simDevice("SB-0001", "Sim Box A"), b = simDevice("SB-0002", "Other Box");
    r.watcher.arrive(a);
    r.watcher.arrive(b);
    BridgeClient ca(r.shm, r.dir.path), cb(r.shm, r.dir.path);
    const double t0 = monoNow();
    bool okA = false, okB = false;
    int polls = 0;
    while (monoNow() < t0 + 40.0 && !(okA && okB)) {
        clock.step();
        if (++polls % 8 == 0) {
            r.sup->poll(monoNow());
            ca.attach(sid("SB-0001"));
            cb.attach(sid("SB-0002"));
        }
        okA = ca.status(nowNs()) == BridgeClient::Status::Ok;
        okB = cb.status(nowNs()) == BridgeClient::Status::Ok;
    }
    printf("workersRunDevicesEndToEnd: both running after %.1f s (A %d, B %d)\n", monoNow() - t0, okA, okB);
    CHECK(okA && okB);
    const WorkerRecord* ra = r.rec(sid("SB-0001"));
    const WorkerRecord* rb = r.rec(sid("SB-0002"));
    CHECK(ra && ra->running && ra->starts == 1 && ra->crashes == 0);
    CHECK(rb && rb->running && rb->starts == 1 && rb->crashes == 0);

    // The header: name from config, the fixed delay of each profile (see Worker.h's targetDelayFrames: low = one
    // Maschine block + one transfer = 173, safe = 2 ms more = 261; the engine adds its lookahead 19 and margin 88).
    std::vector<SourceInfo> sa = ca.sources();
    CHECK(sa.size() == 3 && std::string(sa[0].name) == "Main" && std::string(sa[2].name) == "Track 2");
    auto header = [&](const std::string& id) {   // device_name and delay_frames, at their offsets (core/Layout.h)
        char raw[sizeof(SegmentHeader)] = {};
        std::ifstream f(r.shm + "/bridge-" + id, std::ios::binary);
        f.read(raw, sizeof raw);
        int32_t delay = 0;
        memcpy(&delay, raw + offsetof(SegmentHeader, delay_frames), sizeof delay);
        const char* name = raw + offsetof(SegmentHeader, device_name);
        return std::make_pair(std::string(name, strnlen(name, 48)), int(delay));
    };
    const auto ha = header(sid("SB-0001")), hb = header(sid("SB-0002"));
    printf("workersRunDevicesEndToEnd: A \"%s\" delay %d, B \"%s\" delay %d\n", ha.first.c_str(), ha.second,
           hb.first.c_str(), hb.second);
    CHECK(ha.first == "Box A" && ha.second == 280);
    CHECK(hb.first == "Other Box" && hb.second == 368);
    CHECK(targetDelayFrames(Profile::Low, 44100.0, 48000.0, 48) == 173);
    CHECK(targetDelayFrames(Profile::Safe, 44100.0, 48000.0, 48) == 261);

    // Audio: a sine in Main and Track 2 (in use), nothing in Track 1 (not in use).
    float l[128], rr[128];
    float* out[2] = {l, rr};
    double energy0 = 0, energy1 = 0;
    int full0 = 0;
    for (int i = 0; i < 200; ++i) {
        clock.step();
        if (ca.read(0, clock.last, 0, out, 2, 128, nowNs()) == 128) ++full0;
        for (int j = 0; j < 128; ++j) energy0 += double(l[j]) * l[j];
        ca.read(1, clock.last, 0, out, 1, 128, nowNs());
        for (int j = 0; j < 128; ++j) energy1 += double(l[j]) * l[j];
        if (i % 8 == 0) r.sup->poll(monoNow());
    }
    printf("workersRunDevicesEndToEnd: %d of 200 blocks complete, energy Main %.1f, Track 1 %.3g\n", full0, energy0,
           energy1);
    CHECK(full0 >= 190 && energy0 > 100.0 && energy1 == 0.0);

    // Unplugged: SIGTERM, a clean exit, the segment removed; the other device keeps running.
    r.watcher.leave(a);
    const bool stopped = r.pollUntil(monoNow() + 5.0, [&] { return !r.rec(sid("SB-0001"))->running; });
    CHECK(stopped);
    CHECK(r.rec(sid("SB-0001"))->crashes == 0 && !exists(r.shm + "/bridge-" + sid("SB-0001")));
    CHECK(r.rec(sid("SB-0002"))->running && exists(r.shm + "/bridge-" + sid("SB-0002")));
    // Plugged in again: a new worker right away, no backoff.
    r.watcher.arrive(a);
    r.sup->poll(monoNow());
    CHECK(r.rec(sid("SB-0001"))->running && r.rec(sid("SB-0001"))->starts == 2);

    const std::string text = r.logText();
    printf("workersRunDevicesEndToEnd: log:\n%s", text.c_str());
    CHECK(count(text, " " + sid("SB-0001") + "] ") >= 2 && count(text, " " + sid("SB-0002") + "] ") >= 1 &&
          count(text, " supervisor] ") >= 2);
    CHECK(count(text, "SCHED_FIFO") >= 1);   // non-root or not: the priority outcome is logged, once per thread
}

// A worker that crashes (sim_abort_after_ms) is restarted after 1, 2, 4 ... s, here scaled down to 0.2, 0.4, 0.8 s.
static void crashedWorkerRestartsWithBackoff() {
    Rig r("{ \"devices\": [ " + simEntry("Crashy", ", \"sim_abort_after_ms\": 100") + " ] }", {0.2, 0.8, 60.0});
    r.watcher.arrive(simDevice("C-1", "Crashy Box"));
    r.pollUntil(monoNow() + 10.0, [&] { return r.rec(sid("C-1")) && r.rec(sid("C-1"))->starts >= 5; });
    const WorkerRecord* w = r.rec(sid("C-1"));
    CHECK(w != nullptr);
    if (!w) return;
    printf("crashedWorkerRestartsWithBackoff: %d starts, %d crashes; gaps", w->starts, w->crashes);
    const double expect[] = {0.2, 0.4, 0.8, 0.8};
    bool gapsOk = w->starts >= 5 && w->exitTimes.size() >= 4;
    for (size_t i = 0; i + 1 < w->startTimes.size() && i < w->exitTimes.size() && i < 4; ++i) {
        const double gap = w->startTimes[i + 1] - w->exitTimes[i];
        printf(" %.3f", gap);
        // Reaped within a poll (10 ms) of the exit, restarted at the due poll.
        if (gap < expect[i] - 0.001 || gap > expect[i] + 0.05) gapsOk = false;
    }
    printf("\n");
    CHECK(gapsOk);
    CHECK(w->crashes >= 4);
    CHECK(WIFSIGNALED(w->lastStatus) && WTERMSIG(w->lastStatus) == SIGABRT);
    const std::string text = r.logText();
    CHECK(count(text, "restart in") >= 4);

    // Unplugged while crashing: no stale segment is left, whether the worker was waiting for its restart (the
    // supervisor removes what the aborted worker left) or running (it stops and removes its own).
    r.watcher.leave(simDevice("C-1", "Crashy Box"));
    const bool gone = r.pollUntil(monoNow() + 5.0, [&] { return !r.rec(sid("C-1"))->running; });
    CHECK(gone && !exists(r.shm + "/bridge-" + sid("C-1")));
}

// Devices that are not in config.json, disabled, or whose entry has an error get no worker; each says why in the log.
static void disabledOrUnconfiguredDevicesGetNoWorker() {
    Rig r("{ \"devices\": [\n"
          "  { \"match\": \"Off Box\", \"enabled\": false, \"mode\": \"sim\" },\n"
          "  { \"match\": \"Bad Box\", \"enabled\": true, \"mode\": \"sim\", \"profile\": \"turbo\" },\n"
          "  { \"match\": \"Wrong Mode\", \"enabled\": true, \"mode\": \"overbridge\" }\n] }\n");
    r.watcher.arrive(simDevice("D-1", "Off Box"));
    r.watcher.arrive(simDevice("D-2", "Bad Box"));
    r.watcher.arrive(simDevice("D-3", "Unknown Box"));
    r.watcher.arrive(simDevice("D-4", "Wrong Mode"));   // no "overbridge" matcher takes a sim device
    r.pollUntil(monoNow() + 0.3, [] { return false; });
    for (const char* id : {"D-1", "D-2", "D-3", "D-4"}) {
        const WorkerRecord* w = r.rec(sid(id));
        CHECK(!w || w->starts == 0);
    }
    const std::string text = r.logText();
    printf("disabledOrUnconfiguredDevicesGetNoWorker: log:\n%s", text.c_str());
    CHECK(count(text, "line 3:") == 1 && count(text, "\"profile\"") == 1);   // the config error, once
    CHECK(count(text, "D-1") >= 1 && count(text, "disabled") >= 2);
    CHECK(count(text, "D-3") >= 1 && count(text, "not in") >= 1);
    CHECK(count(text, "{ \"match\": \"D-3\", \"enabled\": true, \"mode\": \"sim\" }") == 1);   // ready to paste
    CHECK(count(text, "D-4") >= 1 && count(text, "no back end") >= 1);
}

// Task 13: the Maschine+'s own audio interface (USB 17cc:1820 "Maschine Plus", port 1-2 on the device) is never
// served, whatever config.json says and whichever back end would take it: Maschine itself plays through it. One log
// line with the reason per arrival, and no config entry suggested. Another device in the same batch is served.
static void maschineOwnAudioIsNeverClaimed() {
    UsbDeviceInfo mp = simDevice("NI0001", "Maschine Plus");
    mp.vid = 0x17cc;
    mp.pid = 0x1820;
    mp.port = "1-2";
    mp.has_audio_class = mp.has_audio_streaming = true;
    UsbDeviceInfo renamed = mp;   // the same interface under another product string (an NI update): still refused
    renamed.product = "MASCHINE+";
    renamed.address = 8;
    renamed.port = "1-5";
    UsbDeviceInfo otherPid = mp;  // an NI box of another model whose product string says it is the Maschine+
    otherPid.pid = 0x1821;
    otherPid.address = 9;
    otherPid.port = "1-6";
    UsbDeviceInfo komplete = mp;  // another NI audio interface: not refused by this rule (the user may bridge it)
    komplete.pid = 0x1870;
    komplete.product = "Komplete Audio 6";
    CHECK(maschineOwnAudio(mp) && maschineOwnAudio(renamed) && maschineOwnAudio(otherPid));
    CHECK(!maschineOwnAudio(komplete));
    std::vector<DeviceMatcher> any = simMatchers();
    any[0].matches = [](const UsbDeviceInfo&) { return true; };   // a back end that would take anything
    CHECK(findMatcher(any, mp, "sim") == nullptr && findMatcher(any, otherPid, "sim") == nullptr);
    CHECK(findMatcher(any, komplete, "sim") != nullptr);

    Rig r("{ \"devices\": [ " + simEntry("Maschine Plus") + ", " + simEntry("NI0001") + ", " + simEntry("MASCHINE+") +
              ", " + simEntry("OK-1") + " ] }\n",
          {}, 2.0, any);
    UsbDeviceInfo fine = simDevice("OK-1", "Fine Box");
    fine.address = 3;
    r.watcher.arrive(mp);
    r.watcher.arrive(renamed);
    r.watcher.arrive(otherPid);
    r.watcher.arrive(fine);
    CHECK(r.pollUntil(monoNow() + 3.0, [&] { const WorkerRecord* w = r.rec(sid("OK-1")); return w && w->running; }));
    for (const UsbDeviceInfo& u : {mp, renamed, otherPid}) {
        CHECK(!r.rec(workerId(u)) && !r.rec(twinId(workerId(u), portPath(u))));
        CHECK(!exists(r.shm + "/bridge-" + workerId(u)));
    }
    r.watcher.leave(mp);
    r.watcher.arrive(mp);   // replugged (an NI update reboots it): refused again
    r.pollUntil(monoNow() + 0.2, [] { return false; });
    const std::string text = r.logText();
    printf("maschineOwnAudioIsNeverClaimed: log:\n%s", text.c_str());
    CHECK(count(text, "the Maschine+'s own audio interface") == 4);
    CHECK(count(text, "17cc:1820") >= 2 && count(text, "17cc:1821") == 1);
    CHECK(count(text, "not in ") == 0 && count(text, "plugged in: mode sim") == 1);
}

// Task 11 bug 1: the worker id (segment and log name) is the model (vid, pid) and the serial, so two models that
// report the same placeholder serial (Elektron's 000000000001 in Overbridge mode) get two ids; the same device keeps
// its id on any port. A second box of the same model and serial gets the port appended (twinId()).
static void workerIdsTellModelsAndTwinsApart() {
    UsbDeviceInfo stk;
    stk.vid = 0x1935;
    stk.pid = 0x0b4a;
    stk.serial = "000000000001";
    stk.product = "Elektron Syntakt";
    UsbDeviceInfo a4 = stk;
    a4.pid = 0x0b47;
    a4.product = "Analog Four MKII";
    CHECK(workerId(stk) == "1935-0b4a-000000000001");
    CHECK(workerId(a4) == "1935-0b47-000000000001");
    UsbDeviceInfo none = stk;
    none.serial.clear();
    CHECK(workerId(none) == "1935-0b4a");
    UsbDeviceInfo odd = stk;
    odd.serial = ".a b/" + std::string(80, 'x');
    const std::string oddId = workerId(odd);
    CHECK(oddId.size() <= 64 && shm_detail::validSerial(oddId) && oddId.rfind("1935-0b4a-_a_b_x", 0) == 0);
    CHECK(twinId(workerId(stk), "1-1.4") == "1935-0b4a-000000000001-at-1-1.4");
    const std::string longTwin = twinId(oddId, "1-1.4.3.2");
    const std::string suffix = "-at-1-1.4.3.2";
    CHECK(longTwin.size() <= 64 && shm_detail::validSerial(longTwin) && longTwin.size() > suffix.size() &&
          longTwin.compare(longTwin.size() - suffix.size(), suffix.size(), suffix) == 0);
    UsbDeviceInfo noPort = stk;
    noPort.bus = 3;
    noPort.address = 9;
    CHECK(portPath(noPort) == "3-dev9");   // sysfs had no port path: bus and address, never empty
    noPort.port = "3-2";
    CHECK(portPath(noPort) == "3-2");
    printf("workerIdsTellModelsAndTwinsApart: %s, %s, %s\n", workerId(stk).c_str(), workerId(a4).c_str(),
           longTwin.c_str());
}

// Task 11 bug 1, the supervisor: a Syntakt and an A4 with the same serial, and a second A4 (same model, same serial,
// another port), all plugged in at once: all three are served, each under its config entry's name and its own
// segment. Neither A4 gets the plain id (ruling 55: two boxes of one model and serial plugged at once both get ids that
// name their ports, whatever order they arrive in). A serial-only entry, shared by two plugged boxes, names neither (the log says to match the product name);
// an entry with "port" serves that box, under an id that names the port.
static void sameSerialBoxesAreAllServed() {
    UsbDeviceInfo stk = simDevice("000000000001", "Sim Syntakt");
    stk.pid = 0x0b4a;
    stk.address = 2;
    stk.port = "1-1";
    UsbDeviceInfo a4 = simDevice("000000000001", "Sim Four MKII");
    a4.pid = 0x0b47;
    a4.address = 4;
    a4.port = "1-2";
    UsbDeviceInfo twin = a4;
    twin.address = 5;
    twin.port = "1-3";
    const std::string idStk = "0000-0b4a-000000000001", idA4 = "0000-0b47-000000000001", idTwin = idA4 + "-at-1-3";
    const std::string idA4At = idA4 + "-at-1-2";
    {
        Rig r("{ \"devices\": [\n  " + simEntry("Sim Syntakt", ", \"name\": \"Syntakt\"") + ",\n  " +
              simEntry("Sim Four", ", \"name\": \"A4\"") + "\n] }\n");
        const auto seg = [&](const std::string& id) { return r.shm + "/bridge-" + id; };
        r.watcher.arrive(stk);
        r.watcher.arrive(twin);   // before the first A4, in the same batch
        r.watcher.arrive(a4);
        const bool up = r.pollUntil(monoNow() + 10.0, [&] {
            return exists(seg(idStk)) && exists(seg(idA4At)) && exists(seg(idTwin));
        });
        CHECK(up);
        for (const std::string& id : {idStk, idA4At, idTwin}) {
            const WorkerRecord* w = r.rec(id);
            CHECK(w && w->running && w->starts == 1);
        }
        CHECK(!r.rec(idA4) && !exists(seg(idA4)));
        printf("sameSerialBoxesAreAllServed: names \"%s\", \"%s\", \"%s\"\n", segmentName(seg(idStk)).c_str(),
               segmentName(seg(idA4At)).c_str(), segmentName(seg(idTwin)).c_str());
        CHECK(segmentName(seg(idStk)) == "Syntakt" && segmentName(seg(idA4At)) == "A4" &&
              segmentName(seg(idTwin)) == "A4");
        // The first A4 unplugged: the twin keeps running under its id; plugged in again, the A4 has its id back.
        r.watcher.leave(a4);
        const bool stopped = r.pollUntil(monoNow() + 5.0, [&] { return !r.rec(idA4At)->running; });
        CHECK(stopped && r.rec(idTwin)->running && r.rec(idStk)->running);
        r.watcher.arrive(a4);
        r.sup->poll(monoNow());
        CHECK(r.rec(idA4At)->running && r.rec(idA4At)->starts == 2 && r.rec(idTwin)->starts == 1 && !r.rec(idA4));
        const std::string text = r.logText();
        printf("sameSerialBoxesAreAllServed: log:\n%s", text.c_str());
        CHECK(count(text, "not served") == 0);
        CHECK(count(text, "port 1-3") >= 1);
    }
    {
        Rig r("{ \"devices\": [ " + simEntry("000000000001") + " ] }");
        r.watcher.arrive(stk);
        r.watcher.arrive(a4);
        r.pollUntil(monoNow() + 0.3, [] { return false; });
        for (const std::string& id : {idStk, idA4}) CHECK(!r.rec(id) || r.rec(id)->starts == 0);
        const std::string text = r.logText();
        printf("sameSerialBoxesAreAllServed: serial-only entry: log:\n%s", text.c_str());
        CHECK(count(text, "{ \"match\": \"Sim Syntakt\", \"enabled\": true, \"mode\": \"sim\" }") == 1);
        CHECK(count(text, "{ \"match\": \"Sim Four MKII\", \"enabled\": true, \"mode\": \"sim\" }") == 1);
        CHECK(count(text, "another plugged device has it too") == 2);
    }
    {
        Rig r("{ \"devices\": [\n  " + simEntry("Sim Four", ", \"port\": \"1-3\", \"name\": \"A4 right\"") + ",\n  " +
              simEntry("Sim Four", ", \"name\": \"A4\"") + "\n] }\n");
        r.watcher.arrive(twin);   // alone
        const bool up = r.pollUntil(monoNow() + 10.0, [&] { return exists(r.shm + "/bridge-" + idTwin); });
        CHECK(up && segmentName(r.shm + "/bridge-" + idTwin) == "A4 right" && !r.rec(idA4));
    }
}

// Review round 1 of ruling 54, ruling 55: an id never moves to another box while bridged runs. A4 #1 plugged in alone
// has the plain id; A4 #2 (same model and serial) plugged in next gets its port's id. From then on that model and
// serial is known to come twice: both unplugged, each box plugged in again (alone, in either order) gets its port's
// id, never the plain one, so a project saved with A4 #1 never plays A4 #2. A box with another serial is not affected.
static void twinIdsNeverMoveToTheOtherBox() {
    UsbDeviceInfo a4 = simDevice("000000000001", "Sim Four MKII");
    a4.pid = 0x0b47;
    a4.address = 4;
    a4.port = "1-2";
    UsbDeviceInfo twin = a4;
    twin.address = 5;
    twin.port = "1-3";
    UsbDeviceInfo other = a4;
    other.serial = "000000000002";
    other.address = 6;
    other.port = "1-4";
    const std::string idA4 = "0000-0b47-000000000001", idA4At = idA4 + "-at-1-2", idTwin = idA4 + "-at-1-3";
    const std::string idOther = "0000-0b47-000000000002";
    Rig r("{ \"devices\": [ " + simEntry("Sim Four", ", \"name\": \"A4\"") + " ] }\n");
    const auto running = [&](const std::string& id) { return r.rec(id) && r.rec(id)->running; };
    r.watcher.arrive(a4);
    CHECK(r.pollUntil(monoNow() + 5.0, [&] { return running(idA4); }));
    r.watcher.arrive(twin);
    CHECK(r.pollUntil(monoNow() + 5.0, [&] { return running(idTwin); }));
    CHECK(running(idA4) && !r.rec(idA4At));   // a running worker keeps its id: renaming it would cut its audio
    r.watcher.leave(a4);
    r.watcher.leave(twin);
    CHECK(r.pollUntil(monoNow() + 5.0, [&] { return !running(idA4) && !running(idTwin); }));
    r.watcher.arrive(twin);   // the reviewer's case: A4 #2 alone must not take A4 #1's id
    CHECK(r.pollUntil(monoNow() + 5.0, [&] { return running(idTwin); }));
    CHECK(!running(idA4) && r.rec(idA4)->starts == 1 && r.rec(idTwin)->starts == 2);
    r.watcher.leave(twin);
    CHECK(r.pollUntil(monoNow() + 5.0, [&] { return !running(idTwin); }));
    r.watcher.arrive(a4);     // A4 #1 alone again: its port's id now, not the plain one
    CHECK(r.pollUntil(monoNow() + 5.0, [&] { return running(idA4At); }));
    CHECK(!running(idA4) && r.rec(idA4)->starts == 1);
    r.watcher.arrive(other);  // another serial of the same model: its plain id
    CHECK(r.pollUntil(monoNow() + 5.0, [&] { return running(idOther); }));
    const std::string text = r.logText();
    printf("twinIdsNeverMoveToTheOtherBox: log:\n%s", text.c_str());
    CHECK(count(text, "not served") == 0);
}

// A segment left by a dead worker is never reused: the new worker makes a new file (new inode) for the same serial.
static void staleSegmentIsReplaced() {
    Rig r("{ \"devices\": [ " + simEntry("Stale Box") + " ] }");
    std::string why;
    SegmentLayout l = testLayout(sid("S-1"));
    std::unique_ptr<Segment> old = Segment::create(l, why, r.shm);
    CHECK(old != nullptr);
    struct stat before{}, after{};
    stat((r.shm + "/bridge-" + sid("S-1")).c_str(), &before);
    r.watcher.arrive(simDevice("S-1", "Stale Box"));
    const bool replaced = r.pollUntil(monoNow() + 5.0, [&] {
        struct stat st{};
        return stat((r.shm + "/bridge-" + sid("S-1")).c_str(), &st) == 0 && st.st_ino != before.st_ino;
    });
    CHECK(replaced);
    stat((r.shm + "/bridge-" + sid("S-1")).c_str(), &after);
    CHECK((after.st_mode & 0777) == 0660);
    old.reset();   // the old Segment's destructor must not remove the worker's file
    CHECK(exists(r.shm + "/bridge-" + sid("S-1")));
}

// Supervisor stop: SIGTERM, and SIGKILL after the grace time for a worker that ignores it (sim_ignore_sigterm).
static void stopEscalatesToSigkill() {
    double took = 0;
    int status = 0;
    {
        Rig r("{ \"devices\": [ " + simEntry("Stubborn", ", \"sim_ignore_sigterm\": true") + " ] }", {}, 0.5);
        r.watcher.arrive(simDevice("K-1", "Stubborn"));
        r.sup->poll(monoNow());
        CHECK(r.rec(sid("K-1")) && r.rec(sid("K-1"))->running);
        const bool up = r.pollUntil(monoNow() + 5.0, [&] { return exists(r.shm + "/bridge-" + sid("K-1")); });
        CHECK(up);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));   // past the worker's start: it has its handler
        const double t = monoNow();
        r.sup->stopAll();
        took = monoNow() - t;
        status = r.rec(sid("K-1"))->lastStatus;
        CHECK(!r.rec(sid("K-1"))->running);
        CHECK(!exists(r.shm + "/bridge-" + sid("K-1")));   // the killed worker could not remove it: the supervisor did
    }
    printf("stopEscalatesToSigkill: stopped in %.2f s, %s %d\n", took, WIFSIGNALED(status) ? "signal" : "exit",
           WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
    CHECK(took >= 0.5 && took < 1.5);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
}

// The clock segment missing when a worker starts (Fix round 1, minor 3): the worker's main thread opens it once it
// exists, hands it to the clock thread, and the device runs.
static void clockSegmentAppearingLaterIsPickedUp() {
    Rig r("{ \"devices\": [ " + simEntry("Late Clock") + " ] }");
    unlink((r.shm + "/bridge-clock").c_str());
    r.watcher.arrive(simDevice("L-1", "Late Clock"));
    CHECK(r.pollUntil(monoNow() + 5.0, [&] { return exists(r.shm + "/bridge-" + sid("L-1")); }));
    std::string why;
    CHECK(ClockShare::createSegment(r.shm, why));
    ClockPump clock;
    CHECK(clock.attach(r.shm));
    BridgeClient c(r.shm, r.dir.path);
    const double t0 = monoNow();
    bool ok = false;
    for (int polls = 0; monoNow() < t0 + 40.0 && !ok;) {
        clock.step();
        if (++polls % 8 == 0) { r.sup->poll(monoNow()); c.attach(sid("L-1")); }
        ok = c.status(nowNs()) == BridgeClient::Status::Ok;
    }
    printf("clockSegmentAppearingLaterIsPickedUp: running %.1f s after the clock segment appeared\n", monoNow() - t0);
    CHECK(ok);
    CHECK(count(r.logText(), "clock segment opened") == 1);
}

// The supervisor in its own process (`--test-supervisor <dir>`), for killedSupervisorTakesItsWorkersWith: serves
// one sim device and writes its worker's pid to <dir>/worker.pid; runs until killed.
static int testSupervisorMain(const std::string& dir) {
    Log log({dir + "/logs", "supervisor"});
    FakeWatcher w;
    Supervisor::Options o;
    o.paths = {dir + "/config.json", dir + "/shm", dir + "/logs"};
    o.worker_command = selfCommand(3);
    Supervisor sup(o, simMatchers(), w, log);
    std::string why;
    if (!sup.start(why)) { printf("test supervisor: %s\n", why.c_str()); return 1; }
    w.arrive(simDevice("P-1", "Orphan Box"));
    for (bool written = false;;) {
        sup.poll(monoNow());
        const WorkerRecord* r = sup.record(sid("P-1"));
        if (!written && r && r->running) {
            std::ofstream(dir + "/worker.pid.tmp") << r->pid << "\n";
            rename((dir + "/worker.pid.tmp").c_str(), (dir + "/worker.pid").c_str());
            written = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// A supervisor killed outright (SIGKILL: no stopAll) takes its workers with it: PR_SET_PDEATHSIG gives each a
// SIGTERM, and it stops cleanly within 1 s, removing its segment. The worker is this test's grandchild; as child
// subreaper this test inherits and reaps it.
static void killedSupervisorTakesItsWorkersWith() {
    TempDir dir;
    mkdir(dir.file("shm").c_str(), 0755);
    std::ofstream(dir.file("config.json")) << "{ \"devices\": [ " << simEntry("Orphan Box") << " ] }\n";
    CHECK(prctl(PR_SET_CHILD_SUBREAPER, 1) == 0);
    std::vector<std::string> args = selfCommand(gArgc);
    args.push_back("--test-supervisor");
    args.push_back(dir.path);
    std::vector<char*> argv;
    for (std::string& s : args) argv.push_back(s.data());
    argv.push_back(nullptr);
    const pid_t sup = fork();
    if (sup == 0) {
        execv("/proc/self/exe", argv.data());
        _exit(127);
    }
    pid_t worker = 0;
    const std::string segment = dir.file("shm") + "/bridge-" + sid("P-1");
    for (const double until = monoNow() + 15.0; monoNow() < until && !(worker > 0 && exists(segment));) {
        std::ifstream(dir.file("worker.pid")) >> worker;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(worker > 0 && exists(segment));
    const double t = monoNow();
    kill(sup, SIGKILL);
    int status = 0;
    CHECK(waitpid(sup, &status, 0) == sup && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    bool reaped = false;
    int ws = 0;
    while (worker > 0 && !reaped && monoNow() < t + 1.0) {
        reaped = waitpid(worker, &ws, WNOHANG) == worker;
        if (!reaped) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    printf("killedSupervisorTakesItsWorkersWith: worker %s %.3f s after the supervisor's SIGKILL (%s %d)\n",
           reaped ? "gone" : "still running", monoNow() - t, WIFSIGNALED(ws) ? "signal" : "exit",
           WIFSIGNALED(ws) ? WTERMSIG(ws) : WEXITSTATUS(ws));
    CHECK(reaped && WIFEXITED(ws) && WEXITSTATUS(ws) == 0);
    CHECK(!exists(segment));
    if (worker > 0 && !reaped) {   // do not leave it behind
        kill(worker, SIGKILL);
        while (waitpid(worker, &ws, 0) < 0 && errno == EINTR) {}
    }
    prctl(PR_SET_CHILD_SUBREAPER, 0);
    CHECK(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD);
}

int main(int argc, char** argv) {
    if (argc == 3 && strcmp(argv[1], "--test-supervisor") == 0) return testSupervisorMain(argv[2]);
    // A worker started by a supervisor of this test: the same entry as bridged's.
    if (isWorkerInvocation(argc, argv)) return daemonMain(argc, argv, simMatchers(), nullptr);
    gArgc = argc;
    gArgv = argv;
    backoffDoublesAndResets();
    clockSegmentAtStart();
    workersRunDevicesEndToEnd();
    crashedWorkerRestartsWithBackoff();
    disabledOrUnconfiguredDevicesGetNoWorker();
    maschineOwnAudioIsNeverClaimed();
    workerIdsTellModelsAndTwinsApart();
    sameSerialBoxesAreAllServed();
    twinIdsNeverMoveToTheOtherBox();
    staleSegmentIsReplaced();
    stopEscalatesToSigkill();
    clockSegmentAppearingLaterIsPickedUp();
    killedSupervisorTakesItsWorkersWith();
    printf("supervisor_test: %d failed\n", checkFailures);
    return checkExit();
}
