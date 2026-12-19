// Thread priorities of a bridged worker (ruling 27, ruling 60), all SCHED_FIFO, all below Maschine's own threads
// (its ALSA thread is FIFO 85, its workers 84), so nothing of the bridge can delay Maschine's own sounds:
//   80  the back end's I/O thread: the Overbridge USB thread (libusb events, the cheap transfer callbacks) or the
//       ALSA thread (which also runs DeviceEngine for a class-compliant device);
//   75  the Overbridge back end's processing thread (ruling 60): DeviceEngine (drift loop, resampler, rings). Below
//       80, so every bridge I/O thread (this device's USB callbacks and every other worker's USB/ALSA thread)
//       preempts resampling: keeping the endpoints drained comes first. Above 70: audio work before bookkeeping;
//   70  the clock thread (about 1 us per Maschine block; its samples carry their own timestamps, so being delayed
//       by 75 or 80 costs it nothing).
// The back ends and the worker call setRealtime() themselves.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace bridge {

constexpr int kUsbPriority = 80;
constexpr int kProcessPriority = 75;
constexpr int kClockPriority = 70;

// SCHED_FIFO `priority` for the calling thread. False with `why` (not root, no RLIMIT_RTPRIO, a container): the
// caller logs it once and carries on at normal priority.
bool setRealtime(int priority, std::string& why);

// One consumer thread sleeping until one producer has published something (ruling 60): a futex on a sequence number.
//   Consumer:  const uint32_t seen = w.sequence();
//              if (<nothing to do>) { w.prepareWait(); if (<still nothing>) w.wait(seen, ms); w.doneWaiting(); }
//   Producer:  <publish with a release store>; w.post();
// post() makes a system call only while the consumer sleeps (or is about to): at most one per item. No wake-up is
// lost: if post() reads the consumer as awake, its increment of the sequence comes before the consumer's futex wait
// in the total order of the seq_cst operations, so the kernel finds the sequence changed and does not sleep; if the
// consumer's `seen` was read after the increment, its acquire load also sees what was published before post().
// The futex is only a sleep: what the consumer reads comes through the producer's own release/acquire atomics (the
// thread sanitizer sees those). Linux only (bridged is).
// Assumption outside the C++ memory model: the kernel's read of the sequence inside FUTEX_WAIT is ordered after the
// consumer's seq_cst store to sleeping_. That holds on x86 (the Atom: a seq_cst store is a full barrier). Callers
// keep their wait timeout well below their queue's depth, so even a missed wake would cost a delay, not an overflow.
class Wake {
public:
    uint32_t sequence() const { return seq_.load(std::memory_order_acquire); }
    void prepareWait() { sleeping_.store(true, std::memory_order_seq_cst); }
    // Sleeps until post() or timeout_ms, unless the sequence is no longer `seen`. Spurious returns are possible.
    void wait(uint32_t seen, int timeout_ms);
    void doneWaiting() { sleeping_.store(false, std::memory_order_relaxed); }
    // Producer, after publishing. Real-time safe: no lock, no allocation; one futex call if the consumer sleeps.
    void post();
    uint64_t wakeCalls() const { return wakeCalls_.load(std::memory_order_relaxed); }   // futex wake calls made

private:
    std::atomic<uint32_t> seq_{0};
    std::atomic<bool> sleeping_{false};
    std::atomic<uint64_t> wakeCalls_{0};
    static_assert(sizeof(std::atomic<uint32_t>) == sizeof(uint32_t) && std::atomic<uint32_t>::is_always_lock_free,
                  "the futex word is the atomic itself");
};

} // namespace bridge
