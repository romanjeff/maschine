#include "core/Resampler.h"

#include <samplerate.h>

#include <cmath>
#include <stdexcept>
#include <vector>

namespace bridge {

namespace {

SRC_STATE* create(int quality, int channels) {
    int error = 0;
    SRC_STATE* s = src_new(quality, channels, &error);
    if (!s) throw std::runtime_error(std::string("libsamplerate: ") + src_strerror(error));
    return s;
}

// libsamplerate does not report its lookahead, so it is measured: an impulse at input frame 0, then silence, one
// frame per call, at ratio 1. The impulse's peak comes out at output frame P (P = 0: zero-phase); the lookahead is
// how many frames after the impulse had to be fed before that output frame was produced.
int measureLookahead(int quality) {
    SRC_STATE* s = create(quality, 1);
    std::vector<float> out;
    std::vector<int> fedWhen;   // for each output frame, the input frames fed when it came out
    for (int fed = 1; fed <= 512; ++fed) {
        const float x = fed == 1 ? 1.0f : 0.0f;
        float o[4];
        SRC_DATA d{};
        d.data_in = &x;
        d.input_frames = 1;
        d.data_out = o;
        d.output_frames = 4;
        d.src_ratio = 1.0;
        if (src_process(s, &d) != 0) break;
        for (long i = 0; i < d.output_frames_gen; ++i) {
            out.push_back(o[i]);
            fedWhen.push_back(fed);
        }
    }
    src_delete(s);
    if (out.empty()) throw std::runtime_error("libsamplerate: no output while measuring the lookahead");
    size_t peak = 0;
    for (size_t i = 1; i < out.size(); ++i) if (std::fabs(out[i]) > std::fabs(out[peak])) peak = i;
    return fedWhen[peak] - 1 - int(peak);
}

} // namespace

Resampler::Resampler(int channels, int quality)
    : state_(nullptr), channels_(channels), delay_(measureLookahead(quality)) {
    state_ = create(quality, channels);
}

Resampler::~Resampler() { src_delete(state_); }

int Resampler::process(const float* in, int in_frames, float* out, int out_capacity, double ratio, int* used) {
    SRC_DATA d{};
    d.data_in = in;
    d.input_frames = in_frames;
    d.data_out = out;
    d.output_frames = out_capacity;
    d.src_ratio = ratio;
    d.end_of_input = 0;
    // No ramp from the previous call's ratio (see Resampler.h): the whole call converts at `ratio`.
    if (src_set_ratio(state_, ratio) != 0 || src_process(state_, &d) != 0) {
        *used = 0;
        return -1;
    }
    *used = int(d.input_frames_used);
    return int(d.output_frames_gen);
}

} // namespace bridge
