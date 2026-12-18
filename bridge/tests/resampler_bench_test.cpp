// Resampler: correctness checks, then the bench of the brief (named resampler_bench_test so that build.sh and
// sanitize.sh run it like every test). The bench prints the time per 128-frame output block, 48 to 44.1 kHz, for 8,
// 20 and 42 channels, and fails only on the relative budget: 42 channels must take less than 4 times the 8-channel
// time plus 10 %. Absolute times on the Atom come in Task 12.
#include "core/Resampler.h"
#include "tests/Check.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace bridge;

#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
constexpr bool kSanitized = true;    // timings mean nothing under the sanitizers
#else
constexpr bool kSanitized = false;
#endif

constexpr int kFastest = 2;   // SRC_SINC_FASTEST
constexpr double kDown = 44100.0 / 48000.0;

// The lookahead of SRC_SINC_FASTEST is a few tens of frames (about 20 measured in libsamplerate 0.2.2).
static void delayIsMeasured() {
    Resampler r(2, kFastest);
    printf("resampler: delayFrames() = %d\n", r.delayFrames());
    CHECK(r.delayFrames() >= 10 && r.delayFrames() <= 40);
}

// Feeds `frames` input frames of `in` through r in calls of at most 128 output frames, then drains what
// libsamplerate took into its own buffer (it may take more input than it converts in one call); returns all output.
static std::vector<float> run(Resampler& r, const std::vector<float>& in, int frames, double ratio) {
    const int ch = r.channels();
    std::vector<float> out, block(size_t(128) * ch);
    int pos = 0, n = 1;
    while (pos < frames || n > 0) {
        int used = 0;
        n = r.process(in.data() + size_t(pos) * ch, frames - pos, block.data(), 128, ratio, &used);
        CHECK(n >= 0);
        if (n < 0) break;
        pos += used;
        out.insert(out.end(), block.begin(), block.begin() + size_t(n) * ch);
    }
    return out;
}

// Every channel of one call: channel c carries an impulse at input frame 1000 + 37 c. Its peak lands at output frame
// (1000 + 37 c) * ratio (zero-phase), and the output count is the input count times the ratio minus the lookahead.
static void channelsStayAlignedAndCounted() {
    const int ch = 8, frames = 4800;
    std::vector<float> in(size_t(frames) * ch, 0.0f);
    for (int c = 0; c < ch; ++c) in[size_t(1000 + 37 * c) * ch + c] = 1.0f;
    Resampler r(ch, kFastest);
    const std::vector<float> out = run(r, in, frames, kDown);
    const int outFrames = int(out.size() / ch);
    CHECK(std::abs(outFrames - (int(std::lround(frames * kDown)) - int(std::lround(r.delayFrames() * kDown)))) <= 2);
    for (int c = 0; c < ch; ++c) {
        int peak = 0;
        for (int i = 0; i < outFrames; ++i)
            if (std::fabs(out[size_t(i) * ch + c]) > std::fabs(out[size_t(peak) * ch + c])) peak = i;
        CHECK(std::abs(peak - int(std::lround((1000 + 37 * c) * kDown))) <= 1);
    }
}

static void invalidRatioIsAnError() {
    Resampler r(2, kFastest);
    float in[8] = {}, out[64];
    int used = 99;
    CHECK(r.process(in, 4, out, 32, 1000.0, &used) == -1);
    CHECK(used == 0);
}

// Every call converts with the ratio of that call, whatever output room it is given (DriftLoop's write position
// assumes it). Ratio steps 44.1/48 -> 48/44.1 -> 1 -> 44.1/48, 200 calls of 48 frames each, with room for just the
// call's output and with room for 4096 frames: from the 50th call of each step on (the lookahead has settled), each
// call makes n * ratio frames to within 1.5, and the 150 calls together n * ratio * 150 to within 2. libsamplerate
// alone ramps from the last ratio across the room it is given, so with 4096 frames of room its ratio would trail by
// about 90 calls (Task 6 review).
static void outputFollowsEachCallsRatio() {
    const int n = 48;
    const double ratios[] = {kDown, 1.0 / kDown, 1.0, kDown};
    for (int roomKind = 0; roomKind < 2; ++roomKind) {
        Resampler r(2, kFastest);
        std::vector<float> in(size_t(n) * 2), out(size_t(4096) * 2);
        uint32_t rnd = 7;
        double worstCall = 0.0, worstSum = 0.0;
        long frame = 0;
        for (double ratio : ratios) {
            double sum = 0.0;
            for (int call = 0; call < 200; ++call) {
                for (int i = 0; i < n; ++i, ++frame) {   // a sine plus a little noise
                    rnd = rnd * 1664525u + 1013904223u;
                    const float x = float(0.5 * std::sin(2.0 * M_PI * 440.0 * double(frame) / 48000.0)) +
                                    float(int32_t(rnd)) / 2147483648.0f * 0.01f;
                    in[size_t(i) * 2] = in[size_t(i) * 2 + 1] = x;
                }
                const int room = roomKind == 0 ? int(std::ceil(n * ratio)) + 4 : 4096;
                int used = 0;
                const int got = r.process(in.data(), n, out.data(), room, ratio, &used);
                CHECK(got >= 0 && used == n);
                if (call >= 50) {
                    worstCall = std::fmax(worstCall, std::fabs(got - n * ratio));
                    sum += got - n * ratio;
                }
            }
            worstSum = std::fmax(worstSum, std::fabs(sum));
        }
        printf("resampler: output per call against n * ratio, room %s: worst call %.2f frames, worst 150-call sum "
               "%.2f frames\n", roomKind == 0 ? "n * ratio + 4" : "4096", worstCall, worstSum);
        CHECK(worstCall <= 1.5);
        CHECK(worstSum <= 2.0);
    }
}

// Microseconds per 128-frame output block for `ch` channels; the best of 3 timed runs. Fed as bridged will: each
// call gets the input for one output block (128 / ratio frames, the fraction carried) and room for all its output.
static double benchOne(int ch) {
    const int inFrames = 48000;
    std::vector<float> in(size_t(inFrames) * ch);
    uint32_t rnd = 1;
    for (float& x : in) { rnd = rnd * 1664525u + 1013904223u; x = float(int32_t(rnd)) / 2147483648.0f; }
    std::vector<float> out(size_t(256) * ch);
    Resampler r(ch, kFastest);
    const int calls = kSanitized ? 100 : 2000;
    double best = 1e300, carry = 0.0;
    int pos = 0;
    for (int rep = 0; rep < 4; ++rep) {   // the first one warms up and is not counted
        long produced = 0;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < calls; ++i) {
            carry += 128.0 / kDown;
            const int want = int(carry);
            carry -= want;
            if (pos + want > inFrames) pos = 0;
            int used = 0;
            const int n = r.process(in.data() + size_t(pos) * ch, want, out.data(), 256, kDown, &used);
            if (n < 0 || used != want) { CHECK(n >= 0 && used == want); return 0.0; }
            pos += used;
            produced += n;
        }
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
        const double perBlock = us / (double(produced) / 128.0);
        if (rep > 0 && perBlock < best) best = perBlock;
    }
    return best;
}

static void bench() {
    const double t8 = benchOne(8), t20 = benchOne(20), t42 = benchOne(42);
    printf("resampler_bench: 48000 -> 44100 Hz, SRC_SINC_FASTEST, per 128-frame output block: 8 ch %.1f us, "
           "20 ch %.1f us, 42 ch %.1f us (42/8 = %.2f, budget < %.2f)\n", t8, t20, t42, t42 / t8, 4.0 * 1.1);
    if (kSanitized) {
        printf("resampler_bench: budget not checked under the sanitizers (timings mean nothing there)\n");
        return;
    }
    CHECK(t42 < 4.0 * t8 * 1.1);
}

int main() {
    delayIsMeasured();
    channelsStayAlignedAndCounted();
    invalidRatioIsAnError();
    outputFollowsEachCallsRatio();
    bench();
    printf("resampler_bench_test: %d failed\n", checkFailures);
    return checkExit();
}
