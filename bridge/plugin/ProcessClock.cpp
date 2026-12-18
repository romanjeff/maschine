#include "plugin/ProcessClock.h"

#include "shm/ClockShare.h"
#include "shm/Segment.h"

#include <algorithm>

namespace bridge::receiver {

namespace {

// Constant-initialised: no guard variable, so nothing waits on the first use from process().
constinit std::atomic<uint64_t> gNextId{1};
constinit std::atomic<uint64_t> gPublisher{0};   // 0: nobody
constinit std::atomic<bool> gUseCts{true};
// The publisher's lease: the time of its last block. Older than kLeaseNs, and than kLeaseBlocks blocks (a host with
// long blocks must not see its publisher replaced in every block it calls another instance first), it is stale.
constinit std::atomic<uint64_t> gPublishedNs{0};
constexpr uint64_t kLeaseNs = 10000000;
constexpr uint64_t kLeaseBlocks = 3;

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
    const uint64_t now = shm_detail::monotonicNs();
    uint64_t publisher = gPublisher.load(std::memory_order_acquire);
    if (active && publisher != id) {
        // Free, or held by an instance whose lease ran out (activated, but the host stopped calling it): take it.
        // A stale lease is first renewed with one CAS on its time, so of several instances that see it stale in one
        // block only one goes on to take the place (the others then see a fresh lease); then one CAS from the
        // publisher seen, which fails if that one was released or replaced meanwhile.
        uint64_t last = gPublishedNs.load(std::memory_order_acquire);
        const uint64_t blockNs = rate > 0 ? uint64_t(double(std::max(frames, 0)) * 1e9 / rate) : 0;
        const bool stale = publisher != 0 && now > last && now - last > std::max(kLeaseNs, kLeaseBlocks * blockNs);
        if (publisher == 0 ? gPublisher.compare_exchange_strong(publisher, id, std::memory_order_acq_rel)
                           : stale && gPublishedNs.compare_exchange_strong(last, now, std::memory_order_acq_rel) &&
                                 gPublisher.compare_exchange_strong(publisher, id, std::memory_order_acq_rel))
            publisher = id;
    }
    if (publisher == id) gPublishedNs.store(now, std::memory_order_relaxed);
    const auto mode = publisher == id ? ClockShare::Publish::Always : ClockShare::Publish::Never;
    const int64_t given = ctsValid && gUseCts.load(std::memory_order_relaxed) ? cts : -1;
    return ClockShare::instance().blockStartAt(frames, rate, given, now, mode);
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
