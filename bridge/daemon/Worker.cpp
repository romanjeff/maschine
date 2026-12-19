// See Worker.h.
#include "daemon/Worker.h"

#include "daemon/DeviceEngine.h"
#include "daemon/Log.h"
#include "daemon/Realtime.h"
#include "shm/ClockShare.h"
#include "shm/Segment.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sys/resource.h>
#include <sys/stat.h>
#include <thread>

namespace bridge {

int targetDelayFrames(Profile profile, double maschine_rate, double device_rate, int transfer_frames) {
    const double transfer = transfer_frames > 0 ? double(transfer_frames) : device_rate / 1000.0;
    int target = kMaschineBlock + int(std::ceil(transfer * maschine_rate / device_rate - 1e-9));
    if (profile == Profile::Safe) target += int(std::lround(0.002 * maschine_rate));
    return target;
}

namespace {

void logStats(Log& log, const DeviceEngine& engine, const char* when) {
    const DeviceEngine::Stats s = engine.stats();
    log.line("%s: transfers %llu, resyncs %llu, skips %llu (%llu frames), restarts %llu, overlap %llu frames, "
             "clock samples ignored %llu, dropped %llu; frames lost before the engine %llu; delay error %.1f frames, %s",
             when, (unsigned long long)s.transfers, (unsigned long long)s.resyncs, (unsigned long long)s.skips,
             (unsigned long long)s.skippedFrames, (unsigned long long)s.restarts,
             (unsigned long long)s.overlapFrames, (unsigned long long)s.ignoredSamples,
             (unsigned long long)s.droppedSamples, (unsigned long long)s.lostFrames, s.delayError,
             s.locked ? "locked" : "not locked");
}

} // namespace

int runWorker(const WorkerOptions& o, const std::vector<DeviceMatcher>& matchers, Log& log,
              const std::atomic<bool>& stop) {
    const UsbDeviceInfo& u = o.info;
    // The supervisor already reported every problem of the file; the worker names only its own entry's.
    const Config cfg = loadConfig(o.paths.config, [](const std::string&) {});
    const DeviceConfig* e = cfg.find(u.serial, u.product, u.port, o.serial_shared);   // the supervisor's entry
    if (!e) { log.line("\"%s\" is not in %s; nothing to do", u.product.c_str(), o.paths.config.c_str()); return kExitNothingToDo; }
    if (!e->error.empty()) { log.line("config.json line %d: %s; nothing to do", e->line, e->error.c_str()); return kExitNothingToDo; }
    if (!e->enabled) { log.line("disabled in config.json (line %d); nothing to do", e->line); return kExitNothingToDo; }
    const DeviceMatcher* m = findMatcher(matchers, u, e->mode);
    if (!m || !m->make) { log.line("no back end for mode \"%s\"; nothing to do", e->mode.c_str()); return kExitNothingToDo; }

    std::unique_ptr<Backend> backend = m->make(u, *e);
    if (!backend) { log.line("the %s back end could not be made", e->mode.c_str()); return 1; }
    const DeviceDescription desc = backend->describe();

    // Sources in use, by name; in the device's order.
    std::vector<int> inUse;
    for (const std::string& name : e->sources) {
        int found = -1;
        for (size_t i = 0; i < desc.sources.size(); ++i)
            if (name == desc.sources[i].name) found = int(i);
        if (found < 0) log.line("config.json line %d: the device has no source \"%s\"; ignored", e->line, name.c_str());
        else inUse.push_back(found);
    }
    if (inUse.empty()) {
        if (!e->sources.empty()) log.line("none of the sources named in config.json exist; all are used");
        for (size_t i = 0; i < desc.sources.size(); ++i) inUse.push_back(int(i));
    }
    std::sort(inUse.begin(), inUse.end());

    // Maschine's rate, if a plug-in has published one yet.
    std::string why;
    ClockReader reader;
    bool haveClock = reader.open(o.paths.shm_dir, why);
    if (!haveClock) log.line("clock segment: %s; trying again every second", why.c_str());
    double rate = 44100.0;
    ClockReading cr{};
    if (haveClock && reader.read(cr) && (cr.rate == 44100.0 || cr.rate == 48000.0)) rate = cr.rate;

    SegmentLayout layout;
    layout.rate = rate;
    layout.device_name = e->name.empty() ? desc.name : e->name;
    if (layout.device_name.size() > 47) layout.device_name.resize(47);
    layout.serial = o.id;
    layout.sources = desc.sources;
    layout.destinations = desc.destinations;
    layout.ring_frames = kRingFrames;
    struct stat st{};
    const bool stale = stat((o.paths.shm_dir + "/bridge-" + o.id).c_str(), &st) == 0;
    // Always a new file (Segment::create renames a fresh one into place), never a stale one reused.
    std::unique_ptr<Segment> seg = Segment::create(layout, why, o.paths.shm_dir);
    if (!seg) { log.line("segment: %s", why.c_str()); return 1; }
    if (stale) log.line("replaced the segment an earlier worker left");

    const int target = targetDelayFrames(e->profile, rate, desc.rate, desc.transfer_frames);
    DeviceEngine engine(*backend, *seg, target, inUse);
    if (!engine.start(why)) { log.line("cannot start: %s", why.c_str()); return 1; }
    log.line("serving \"%s\" (%s): %zu of %zu sources, profile %s, transfers of %d frames at %.0f Hz, fixed delay "
             "%d frames (%.2f ms at %.0f Hz)",
             layout.device_name.c_str(), e->mode.c_str(), inUse.size(), desc.sources.size(),
             e->profile == Profile::Safe ? "safe" : "low", desc.transfer_frames, desc.rate, engine.fixedDelayFrames(),
             1000.0 * engine.fixedDelayFrames() / rate, rate);

    // The clock thread: every Maschine block's clock sample on to the engine.
    // The reader is opened by this (main) thread only, never by the FIFO clock thread; clockReady hands it over
    // (release here, acquire there), and from then on only the clock thread uses it.
    std::atomic<bool> clockStop{false}, clockReady{haveClock};
    std::thread clock([&] {
        // A real-time thread from here on: only rt() logging.
        std::string w;
        if (setRealtime(kClockPriority, w)) log.rt("clock thread: SCHED_FIFO %d", kClockPriority);
        else log.rt("clock thread: %s; running at normal priority", w.c_str());
        while (!clockStop.load(std::memory_order_relaxed)) {
            if (clockReady.load(std::memory_order_acquire)) engine.pollClock(reader, shm_detail::monotonicNs());
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    const double t0 = monotonicSeconds();
    double nextStats = t0 + 60.0, nextOpen = t0 + 1.0;
    while (!stop.load(std::memory_order_relaxed) || e->sim_ignore_sigterm) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const double now = monotonicSeconds();
        if (e->sim_abort_after_ms > 0 && now - t0 >= e->sim_abort_after_ms * 1e-3) {
            log.line("sim_abort_after_ms: aborting, as config.json asks");
            log.flush();
            const rlimit noCore{0, 0};
            setrlimit(RLIMIT_CORE, &noCore);   // no core file for a test's deliberate crash
            std::abort();
        }
        if (!haveClock && now >= nextOpen) {   // the clock segment was missing at start: try again every second
            std::string ignored;
            haveClock = reader.open(o.paths.shm_dir, ignored);
            if (haveClock) {
                clockReady.store(true, std::memory_order_release);
                log.line("clock segment opened");
            }
            nextOpen = now + 1.0;
        }
        if (now >= nextStats) {
            logStats(log, engine, "counters");
            const std::string usb = backend->diagnostics();
            if (!usb.empty()) log.line("usb: %s", usb.c_str());
            nextStats += 60.0;
        }
    }
    clockStop.store(true);
    clock.join();
    engine.stop();
    logStats(log, engine, "stopped");
    return 0;   // the segment is removed with `seg`
}

} // namespace bridge
