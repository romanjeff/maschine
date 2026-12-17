// What the plug-in's own threads have in common.
#pragma once

#include <string>

namespace touchingpads {

/// First thing on a thread of ours: its name for top and ps (15 characters at most), and no signals. Those are for
/// Maschine, whose handlers must not run on a thread that Maschine does not know.
void prepareThread(const char *name);

/// Ordinary scheduling, whatever the thread that started this one has. False if the system refuses even that.
bool useNormalPriority();

/// What the scheduler really does with the calling thread, such as "SCHED_FIFO priority 5, CPUs 0-3".
std::string schedulingOfThisThread();

} // namespace touchingpads
