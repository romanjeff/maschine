#include "core/Dll.h"
#include "tests/Check.h"

#include <cmath>
#include <cstdio>
#include <random>

using namespace bridge;

// A clock 100 ppm fast, observed every 128 frames at 48 kHz with exact timestamps. The DLL starts from the nominal
// period and must find the true one.
static void dllTracksSteadyClock() {
    const double nominal = 128.0 / 48000.0;
    const double truePeriod = nominal * (1.0 + 100e-6);
    Dll d;
    d.reset(0.0, nominal, 1.0);
    const int n = int(10.0 / truePeriod);
    for (int i = 1; i <= n; ++i) d.update(i * truePeriod);
    CHECK(std::fabs(d.period() / truePeriod - 1.0) < 1e-6);
    CHECK(std::fabs(d.time() - n * truePeriod) < 1e-6 * truePeriod);
    CHECK(std::fabs(d.timeOfNext() - (n + 1) * truePeriod) < 1e-6 * truePeriod);
}

// Updates that span a varying number of periods (USB transfers of 47 or 49 frames, period = one frame).
static void dllTracksVariableSteps() {
    const double nominal = 1.0 / 48000.0;
    const double truePeriod = nominal * (1.0 - 300e-6);
    Dll d;
    d.reset(0.0, nominal, 1.0);
    long frames = 0;
    for (int i = 1; frames * truePeriod < 10.0; ++i) {
        const int k = (i % 2) ? 47 : 49;
        frames += k;
        d.update(frames * truePeriod, k);
    }
    CHECK(std::fabs(d.period() / truePeriod - 1.0) < 1e-6);
    CHECK(std::fabs(d.time() - frames * truePeriod) < 1e-6 * truePeriod);
}

// 0.5 ms of Gaussian jitter on every timestamp, at the run bandwidth (0.1 Hz), measured after the first minute.
// Loop-noise theory (noise bandwidth 0.33 Hz, 375 updates/s) gives a time error of 0.5 ms * sqrt(2 * 0.33 / 375) =
// 21 us rms; the bounds leave margin: 30 us rms and 0.15 ms worst for time (about 7 frames at 48 kHz), 12 ppm rms
// for the period (about 7.5 measured). The worst period error is not bounded: it is a slow random process.
static void dllFiltersJitter() {
    const double period = 128.0 / 48000.0;
    std::mt19937_64 rng(12345);
    std::normal_distribution<double> jitter(0.0, 0.5e-3);
    Dll d;
    d.reset(0.0, period, 0.1);
    double worstTime = 0.0, sumTime2 = 0.0, sumPeriod2 = 0.0;
    long count = 0;
    const int n = int(600.0 / period);
    for (int i = 1; i <= n; ++i) {
        d.update(i * period + jitter(rng));
        if (i * period < 60.0) continue;
        const double et = d.time() - i * period, ep = d.period() / period - 1.0;
        worstTime = std::fmax(worstTime, std::fabs(et));
        sumTime2 += et * et;
        sumPeriod2 += ep * ep;
        ++count;
    }
    const double rmsTime = std::sqrt(sumTime2 / double(count)), rmsPeriod = std::sqrt(sumPeriod2 / double(count));
    printf("dllFiltersJitter: time error %.1f us rms, %.1f us worst; period error %.1f ppm rms\n", rmsTime * 1e6,
           worstTime * 1e6, rmsPeriod * 1e6);
    CHECK(rmsTime < 30e-6);
    CHECK(worstTime < 0.15e-3);
    CHECK(rmsPeriod < 12e-6);
}

// A new bandwidth keeps the state: time and period go on from where they were.
static void setBandwidthKeepsState() {
    const double period = 1e-3;
    Dll d;
    d.reset(5.0, period, 1.0);
    for (int i = 1; i <= 100; ++i) d.update(5.0 + i * period);
    const double t = d.time(), p = d.period();
    d.setBandwidth(0.1);
    CHECK(d.time() == t);
    CHECK(d.period() == p);
}

int main() {
    dllTracksSteadyClock();
    dllTracksVariableSteps();
    dllFiltersJitter();
    setBandwidthKeepsState();
    printf("dll_test: %d failed\n", checkFailures);
    return checkExit();
}
