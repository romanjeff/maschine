// See Realtime.h.
#include "daemon/Realtime.h"

#include <cstring>
#include <pthread.h>
#include <sched.h>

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

} // namespace bridge
