// bridged: the root program that brings USB audio devices into Maschine. See Daemon.h for its command line,
// Supervisor.h and Worker.h for what it does.
#include "daemon/Daemon.h"
#include "daemon/ObUsbLibusb.h"
#include "daemon/UsbWatcher.h"

int main(int argc, char** argv) {
    // The back ends: Overbridge (Task 9); Task 10 adds class-compliant audio.
    const std::vector<bridge::DeviceMatcher> matchers{bridge::overbridgeMatcher()};
    return bridge::daemonMain(argc, argv, matchers, [] { return std::make_unique<bridge::UsbWatcher>(); });
}
