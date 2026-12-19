// See Realtime.h.
#include "daemon/Realtime.h"

#include <cstring>
#include <ctime>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace bridge {

bool setRealtime(int priority, std::string& why) {
    sched_param p{};
    p.sched_priority = priority;
    const int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &p);
    if (rc != 0) {
        why = "SCHED_FIFO " + std::to_string(priority) + " refused: " + strerror(rc);
        return false;
    }
    return true;
}

namespace {
uint32_t* word(std::atomic<uint32_t>& a) { return reinterpret_cast<uint32_t*>(&a); }
} // namespace

void Wake::wait(uint32_t seen, int timeout_ms) {
    const timespec ts{timeout_ms / 1000, long(timeout_ms % 1000) * 1000000L};
    // Returns at once (EAGAIN) if the sequence is no longer `seen`; EINTR and timeouts are spurious returns.
    syscall(SYS_futex, word(seq_), FUTEX_WAIT_PRIVATE, seen, &ts, nullptr, 0);
}

void Wake::post() {
    seq_.fetch_add(1, std::memory_order_seq_cst);
    if (sleeping_.load(std::memory_order_seq_cst)) {
        wakeCalls_.fetch_add(1, std::memory_order_relaxed);
        syscall(SYS_futex, word(seq_), FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
    }
}

} // namespace bridge
