// Maschine's block clock as all bridge plug-ins of one process share it: one Bridge.vst3, one ClockShare (Task 4).
//
// Who publishes (ruling 32, Task 4 carry 3): at most one instance per process at a time. The first ACTIVATED instance
// to call process() takes the place with one compare-and-swap inside process(); it keeps it until it is deactivated
// or goes, and then the next activated instance to process takes it. It also holds a lease, renewed by each of its
// blocks: a publisher that stays activated but is no longer called (10 ms, or 3 of its blocks if longer, without a
// block) is replaced by the next activated instance to process, with CASes only. Only the publisher's worker
// attaches the clock segment (outside process()), so a scanner that instantiates and never processes never
// publishes. Every other instance only counts (ClockShare::Publish::Never), so each block's sample comes from one
// thread at a time.
//
// Whether continuousTimeSamples names the block (Task 4 carry 1): ClockShare tells blocks apart by it when it is
// given, else by time. Given by one instance and not by another, the counter would advance twice in one block, so the
// choice is the whole process's: continuousTimeSamples is used while every instance has seen it advance between its
// own calls by a positive multiple of its previous block's frames (a multiple, not exactly one block: an instance
// that Maschine leaves out for some blocks must not count as a broken clock). Once an instance sees it missing,
// standing still, going back or jumping by something else, the process counts blocks by time for good (one switch,
// at most one block counted twice or not at all, instead of one at every disagreement).
#pragma once

#include "core/Frames.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace bridge::receiver {

class ProcessClock {
public:
    // Per instance, audio thread only; reset() when the instance is activated.
    struct Track {
        int64_t lastCts = -1;
        int lastN = 0;
    };

    static uint64_t newId();   // a new instance's id, never 0

    // In process(): this block's first FrameIndex. `active`: the instance is activated (only then may it take the
    // publisher's place, or take it from a publisher whose lease ran out). No allocation, no lock, no wait; the only
    // system call is clock_gettime (vDSO).
    static FrameIndex blockStart(uint64_t id, bool active, int frames, double rate, bool ctsValid, int64_t cts,
                                 Track& track);

    static bool isPublisher(uint64_t id);
    static void release(uint64_t id);   // deactivated or gone: the place is free (no-op unless it is the publisher)

    // Outside process(), from the instance's worker: attaches the clock segment of shm_dir if `id` publishes (cheap
    // when it is attached to that file already). False if it is not the publisher or the segment is not there.
    static bool attachIfPublisher(uint64_t id, const std::string& shm_dir);

    static bool usesContinuousTime();
};

} // namespace bridge::receiver
