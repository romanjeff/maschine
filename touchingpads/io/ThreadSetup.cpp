#include "io/ThreadSetup.h"

#include <csignal>
#include <pthread.h>
#include <sched.h>

namespace touchingpads {

void prepareThread(const char *name)
{
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, nullptr);
    pthread_setname_np(pthread_self(), name);
}

bool useNormalPriority()
{
    const sched_param normal{};
    return pthread_setschedparam(pthread_self(), SCHED_OTHER, &normal) == 0;
}

std::string schedulingOfThisThread()
{
    int policy = 0;
    sched_param param{};
    if (pthread_getschedparam(pthread_self(), &policy, &param) != 0)
        return "unknown scheduling";
    const std::string name = policy == SCHED_FIFO    ? "SCHED_FIFO"
                             : policy == SCHED_RR    ? "SCHED_RR"
                             : policy == SCHED_OTHER ? "SCHED_OTHER"
                                                     : "policy " + std::to_string(policy);
    std::string cpus;
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0)
        for (int first = 0; first < CPU_SETSIZE; ++first) {
            if (!CPU_ISSET(first, &set))
                continue;
            int last = first;
            while (last + 1 < CPU_SETSIZE && CPU_ISSET(last + 1, &set))
                ++last;
            cpus += (cpus.empty() ? "" : ",") + std::to_string(first) + (last > first ? "-" + std::to_string(last) : "");
            first = last;
        }
    return name + " priority " + std::to_string(param.sched_priority) + ", CPUs " + (cpus.empty() ? "unknown" : cpus);
}

} // namespace touchingpads
