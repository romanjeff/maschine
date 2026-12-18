// bridged: the root program that brings USB audio devices into Maschine. See Daemon.h for its command line,
// Supervisor.h and Worker.h for what it does.
#include "daemon/Daemon.h"
#include "daemon/UsbWatcher.h"

int main(int argc, char** argv) {
    // The back ends: Task 9 adds Overbridge, Task 10 class-compliant audio. Until then bridged serves nothing.
    const std::vector<bridge::DeviceMatcher> matchers;
    return bridge::daemonMain(argc, argv, matchers, [] { return std::make_unique<bridge::UsbWatcher>(); });
}
