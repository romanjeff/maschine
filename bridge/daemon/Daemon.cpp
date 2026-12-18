// See Daemon.h.
#include "daemon/Daemon.h"

#include "core/Frames.h"
#include "daemon/Log.h"
#include "daemon/Supervisor.h"
#include "daemon/Worker.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace bridge {

namespace {

std::atomic<bool> gStop{false};

void onSignal(int) { gStop.store(true); }

void usage() {
    fprintf(stderr,
            "usage: bridged [--config FILE] [--shm-dir DIR] [--log-dir DIR] [--stderr]\n"
            "       bridged --worker ID --serial S --product P --usb VID:PID:BUS:ADDRESS:AUDIO [--port PATH]\n"
            "               [--serial-shared] [the same options]\n"
            "         (AUDIO: 1 = an audio interface, + 2 = an audio streaming interface; PATH: the USB port path;\n"
            "          --serial-shared: another plugged device reports the same serial)\n"
            "       bridged --version\n");
}

bool parseUsb(const std::string& s, UsbDeviceInfo& u) {
    unsigned vid, pid;
    int bus, address, audio;
    char end;
    if (sscanf(s.c_str(), "%x:%x:%d:%d:%d%c", &vid, &pid, &bus, &address, &audio, &end) != 5) return false;
    if (vid > 0xffff || pid > 0xffff) return false;
    u.vid = uint16_t(vid);
    u.pid = uint16_t(pid);
    u.bus = bus;
    u.address = address;
    u.has_audio_class = (audio & 1) != 0;       // bit 0: an audio interface
    u.has_audio_streaming = (audio & 2) != 0;   // bit 1: an audio streaming interface
    return true;
}

} // namespace

bool isWorkerInvocation(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (strcmp(argv[i], "--worker") == 0) return true;
    return false;
}

int daemonMain(int argc, char** argv, const std::vector<DeviceMatcher>& matchers,
               const std::function<std::unique_ptr<DeviceWatcher>()>& makeWatcher) {
    DaemonPaths paths;
    WorkerOptions w;
    bool worker = false, haveUsb = false, echo = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](std::string& out) {
            if (i + 1 >= argc) return false;
            out = argv[++i];
            return true;
        };
        std::string v;
        if (a == "--version") { printf("bridged %s\n", coreVersion()); return 0; }
        else if (a == "--stderr") echo = true;
        else if (a == "--config" && next(v)) paths.config = v;
        else if (a == "--shm-dir" && next(v)) paths.shm_dir = v;
        else if (a == "--log-dir" && next(v)) paths.log_dir = v;
        else if (a == "--worker" && next(v)) { worker = true; w.id = v; }
        else if (a == "--serial" && next(v)) w.info.serial = v;
        else if (a == "--product" && next(v)) w.info.product = v;
        else if (a == "--usb" && next(v) && parseUsb(v, w.info)) haveUsb = true;
        else if (a == "--port" && next(v)) w.info.port = v;
        else if (a == "--serial-shared") w.serial_shared = true;
        else { fprintf(stderr, "bridged: bad argument \"%s\"\n", a.c_str()); usage(); return 2; }
    }
    if (worker && !haveUsb) { fprintf(stderr, "bridged: --worker needs --usb\n"); usage(); return 2; }

    struct sigaction sa{};
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);
    signal(SIGPIPE, SIG_IGN);

    Log log({paths.log_dir, worker ? w.id : std::string("supervisor"), 5u << 20, echo});
    Log::setGlobal(&log);
    int rc;
    if (worker) {
        w.paths = paths;
        log.line("worker for \"%s\" (serial \"%s\"%s, %04x:%04x, port %s), bridged %s", w.info.product.c_str(),
                 w.info.serial.c_str(), w.serial_shared ? ", shared with another device" : "", unsigned(w.info.vid),
                 unsigned(w.info.pid), portPath(w.info).c_str(), coreVersion());
        rc = runWorker(w, matchers, log, gStop);
    } else {
        log.line("bridged %s starting", coreVersion());
        std::unique_ptr<DeviceWatcher> watcher = makeWatcher ? makeWatcher() : nullptr;
        if (!watcher) { log.line("no USB hotplug watcher"); Log::setGlobal(nullptr); return 1; }
        Supervisor::Options o;
        o.paths = paths;
        o.worker_command = selfCommand(argc);
        Supervisor sup(o, matchers, *watcher, log);
        std::string why;
        if (!sup.start(why)) { Log::setGlobal(nullptr); return 1; }   // logged; systemd starts bridged again
        sup.run(gStop);
        log.line("bridged stopped");
        rc = 0;
    }
    Log::setGlobal(nullptr);
    return rc;
}

} // namespace bridge
