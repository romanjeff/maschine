// Thread priorities of a bridged worker (ruling 27): the back end's USB or ALSA thread SCHED_FIFO 80 (the back ends
// of Tasks 9 and 10 call this themselves), the clock thread SCHED_FIFO 70. Resampling runs on the back-end thread
// (DeviceEngine), so it has no priority of its own. Maschine's ALSA thread is FIFO 85, its workers 84: ours stay
// below them, so nothing of the bridge can delay Maschine's own sounds.
#pragma once

#include <string>

namespace bridge {

constexpr int kUsbPriority = 80;
constexpr int kClockPriority = 70;

// SCHED_FIFO `priority` for the calling thread. False with `why` (not root, no RLIMIT_RTPRIO, a container): the
// caller logs it once and carries on at normal priority.
bool setRealtime(int priority, std::string& why);

} // namespace bridge
