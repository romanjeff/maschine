#include "core/Backend.h"
#include "daemon/SimBackend.h"
#include "tests/Check.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

using namespace bridge;

static DeviceDescription twoChannelDevice() {
    DeviceDescription d;
    d.name = "Sim";
    d.serial = "0001";
    d.rate = 48000.0;
    SourceInfo in{};
    snprintf(in.name, sizeof in.name, "Main");
    in.channels = 2;
    d.sources.push_back(in);
    SourceInfo out = in;
    d.destinations.push_back(out);
    return d;
}

struct Report { double now; long frames; };  // frames delivered so far, including this report's

// 60 s of simulated time at +100 ppm with 0.2 ms jitter on the reported time: regressing frames against the
// reported time must give the device's own rate, to within 2 ppm.
static void simDeliversAtItsOwnClock() {
    SimBackend sim(twoChannelDevice(), 100.0, 0.2, 48, 1, true);
    std::vector<Report> reports;
    long total = 0;
    int badCount = 0;
    Backend::Callbacks cb;
    cb.captured = [&](const float *, int count, double now) {
        if (count != 48) ++badCount;
        total += count;
        reports.push_back({now, total});
    };
    std::string why;
    CHECK(sim.start(cb, why));
    for (double t = 0.01; t <= 60.0 + 1e-9; t += 0.01) sim.advanceTo(t);
    CHECK(badCount == 0);
    CHECK(reports.size() > 59000 && reports.size() < 61000);

    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    const double n = double(reports.size());
    for (const Report &r : reports) { sx += r.now; sy += double(r.frames); sxx += r.now * r.now; sxy += r.now * double(r.frames); }
    const double slope = (n * sxy - sx * sy) / (n * sxx - sx * sx);
    const double ppm = (slope / 48000.0 - 1.0) * 1e6;
    printf("measured %.3f ppm\n", ppm);
    CHECK(std::fabs(ppm - 100.0) < 2.0);
    sim.stop();
}

// Each channel is a sine at its own frequency and its phase continues across transfers.
static void sinePhaseIsContinuous() {
    SimBackend sim(twoChannelDevice(), 0.0, 0.0, 48, 1, true);
    std::vector<float> all;
    Backend::Callbacks cb;
    cb.captured = [&](const float *f, int count, double) { all.insert(all.end(), f, f + 2 * count); };
    std::string why;
    CHECK(sim.start(cb, why));
    sim.advanceTo(0.1);
    const long n = long(all.size() / 2);
    CHECK(n >= 4700);
    double worst = 0;
    for (long i = 0; i < n; ++i)
        for (int c = 0; c < 2; ++c) {
            const double want = 0.5 * std::sin(2.0 * M_PI * sim.channelFrequency(c) * double(i) / 48000.0);
            worst = std::fmax(worst, std::fabs(want - double(all[size_t(2 * i + c)])));
        }
    CHECK(worst < 1e-5);
    CHECK(sim.channelFrequency(0) != sim.channelFrequency(1));
    sim.stop();
}

// unplug() stops the reports and says so once; replug() says so once and the reports resume. The device clock ran on
// while it was unplugged, so the frames of that time are gone.
static void unplugStopsCallbacksAndReports() {
    SimBackend sim(twoChannelDevice(), 0.0, 0.0, 48, 1, true);
    int reports = 0, down = 0, up = 0;
    double lastNow = 0, firstAfter = 0;
    bool afterReplug = false;
    Backend::Callbacks cb;
    cb.captured = [&](const float *, int, double now) {
        ++reports;
        if (afterReplug && firstAfter == 0) firstAfter = now;
        lastNow = now;
    };
    cb.connection = [&](bool c) { (c ? up : down)++; };
    std::string why;
    CHECK(sim.start(cb, why));
    sim.advanceTo(1.0);
    const int before = reports;
    CHECK(before > 900);
    const double lastBefore = lastNow;

    sim.unplug();
    CHECK(down == 0);   // takes effect at the next advanceTo
    sim.advanceTo(2.0);
    CHECK(down == 1);
    CHECK(reports == before);
    sim.advanceTo(3.0);
    CHECK(down == 1 && reports == before);
    sim.unplug();       // already unplugged: no second report
    sim.advanceTo(3.5);
    CHECK(down == 1);

    sim.replug();
    afterReplug = true;
    sim.advanceTo(4.0);
    CHECK(up == 1);
    CHECK(reports > before);
    CHECK(firstAfter - lastBefore > 2.4);   // advanceTo(3.5) was the last while unplugged: those frames were lost, not delayed
    sim.stop();
}

// wantPlayback is asked once per transfer for transfer_frames frames; the last frames played are kept.
static void playbackIsRequestedPerTransfer() {
    SimBackend sim(twoChannelDevice(), 0.0, 0.0, 48, 1, true);
    int captured = 0, asked = 0;
    Backend::Callbacks cb;
    cb.captured = [&](const float *, int, double) { ++captured; };
    cb.wantPlayback = [&](float *f, int count, double) {
        ++asked;
        for (int i = 0; i < 2 * count; ++i) f[i] = float(asked);
        return count;
    };
    std::string why;
    CHECK(sim.start(cb, why));
    sim.advanceTo(0.1);
    CHECK(asked == captured && asked > 90);
    const std::vector<float> last = sim.lastPlayback();
    CHECK(last.size() == 96);
    CHECK(last.front() == float(asked) && last.back() == float(asked));
    sim.stop();
}

// stop() is idempotent and no callback comes after it; the destructor stops too.
static void stopIsFinal() {
    SimBackend sim(twoChannelDevice(), 0.0, 0.0, 48, 1, true);
    int reports = 0;
    Backend::Callbacks cb;
    cb.captured = [&](const float *, int, double) { ++reports; };
    std::string why;
    CHECK(sim.start(cb, why));
    sim.advanceTo(0.1);
    sim.stop();
    sim.stop();
    const int r = reports;
    sim.advanceTo(0.5);
    CHECK(reports == r);
}

// Real-time mode: its own thread, paced by CLOCK_MONOTONIC. Loose bounds, so a loaded machine does not fail it.
static void realTimeSmoke() {
    std::atomic<long> frames{0};
    std::atomic<int> reports{0};
    {
        SimBackend sim(twoChannelDevice(), 0.0, 0.0);
        Backend::Callbacks cb;
        cb.captured = [&](const float *, int count, double) { frames += count; ++reports; };
        std::string why;
        CHECK(sim.start(cb, why));
        std::this_thread::sleep_for(std::chrono::seconds(1));
        sim.unplug();
        const int r = reports;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(reports == r);   // real-time unplug is immediate
        sim.stop();
        sim.stop();
        const int after = reports;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(reports == after);
    }
    printf("real time: %ld frames in about 1 s\n", frames.load());
    CHECK(frames > 48000 * 0.7 && frames < 48000 * 1.3);
}

int main() {
    simDeliversAtItsOwnClock();
    sinePhaseIsContinuous();
    unplugStopsCallbacksAndReports();
    playbackIsRequestedPerTransfer();
    stopIsFinal();
    realTimeSmoke();
    printf("simbackend_test: %d failed\n", checkFailures);
    return checkExit();
}
