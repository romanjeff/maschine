// Variable-ratio resampler for all channels of one device, in one call. Wraps libsamplerate (BSD-2-Clause) with a
// persistent state; part of bridge_dsp, not bridge_core, so that bridge_core stays free of libsamplerate.
//
// Position: libsamplerate's sinc converters are zero-phase in stream position. Output frame j is the input at
// position j * ratio^-1 (for a constant ratio), so the output, written contiguously from writeIndexFor(first input
// frame), lands at the right Maschine frames. What the filter costs is lookahead: an output frame is produced only
// once about delayFrames() later input frames have been fed. That latency belongs in the fixed delay.
#pragma once

struct SRC_STATE_tag;   // libsamplerate's SRC_STATE, kept out of this header

namespace bridge {

class Resampler {
public:
    // quality: libsamplerate's converter type; SRC_SINC_FASTEST = 2. Throws std::runtime_error if libsamplerate
    // cannot create it. Allocates: not for a real-time thread.
    Resampler(int channels, int quality);
    ~Resampler();
    Resampler(const Resampler&) = delete;
    Resampler& operator=(const Resampler&) = delete;

    // in: in_frames interleaved frames; out: room for out_capacity frames. ratio: output frames per input frame
    // (DriftLoop::ratio()); it may change on every call and applies from the call's first output frame, with no
    // ramp: process() sets it with src_set_ratio() first. (libsamplerate by itself ramps from the previous ratio
    // across out_capacity output frames, not across the frames it makes, so with generous room its ratio would trail
    // by many calls; see resampler_bench_test, outputFollowsEachCallsRatio.) So every call makes about
    // in_frames * ratio frames, whatever the room, which is what DriftLoop's write position assumes. Returns the
    // frames written to out and sets *used to the input frames taken. libsamplerate copies input into its own
    // buffer and may take more than it converts now: if out came back full, call again (in_frames may be 0) to get
    // the rest; give out_capacity >= in_frames * ratio + 2 and it never is. Returns -1 on a libsamplerate error (an
    // invalid ratio), with *used = 0. Real-time safe.
    int process(const float* in, int in_frames, float* out, int out_capacity, double ratio, int* used);

    // The lookahead in output frames, measured at ratio 1 (see Resampler.cpp). At ratio r it is about
    // delayFrames() * r: for 48 to 44.1 kHz about 8 % less (a safe bound), for 44.1 to 48 kHz about 8 % more
    // (20 measured -> about 22): a caller converting upward must scale it.
    int delayFrames() const { return delay_; }
    int channels() const { return channels_; }

private:
    SRC_STATE_tag* state_;
    int channels_;
    int delay_;
};

} // namespace bridge
