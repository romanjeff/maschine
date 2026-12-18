#include "plugin/ProcessClock.h"

#include "shm/ClockShare.h"

namespace bridge::receiver {

namespace {

// Constant-initialised: no guard variable, so nothing waits on the first use from process().
constinit std::atomic<uint64_t> gNextId{1};
constinit std::atomic<uint64_t> gPublisher{0};   // 0: nobody
constinit std::atomic<bool> gUseCts{true};

} // namespace

uint64_t ProcessClock::newId() { return gNextId.fetch_add(1, std::memory_order_relaxed); }

FrameIndex ProcessClock::blockStart(uint64_t id, bool active, int frames, double rate, bool ctsValid, int64_t cts,
                                    Track& track) {
    if (!ctsValid || cts < 0) {
        gUseCts.store(false, std::memory_order_relaxed);
        track.lastN = 0;
    } else {
        if (track.lastN > 0) {
            const int64_t step = cts - track.lastCts;
            if (step <= 0 || step % track.lastN != 0) gUseCts.store(false, std::memory_order_relaxed);
        }
        track.lastCts = cts;
        track.lastN = frames;
    }
    uint64_t publisher = gPublisher.load(std::memory_order_acquire);
    if (publisher == 0 && active && gPublisher.compare_exchange_strong(publisher, id, std::memory_order_acq_rel))
        publisher = id;
    const auto mode = publisher == id ? ClockShare::Publish::Always : ClockShare::Publish::Never;
    const int64_t given = ctsValid && gUseCts.load(std::memory_order_relaxed) ? cts : -1;
    return ClockShare::instance().blockStart(frames, rate, given, mode);
}

bool ProcessClock::isPublisher(uint64_t id) { return id != 0 && gPublisher.load(std::memory_order_acquire) == id; }

void ProcessClock::release(uint64_t id) {
    uint64_t expected = id;
    gPublisher.compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
}

bool ProcessClock::attachIfPublisher(uint64_t id, const std::string& shm_dir) {
    if (!isPublisher(id)) return false;
    std::string why;
    return ClockShare::instance().attach(shm_dir, why);
}

bool ProcessClock::usesContinuousTime() { return gUseCts.load(std::memory_order_relaxed); }

} // namespace bridge::receiver
