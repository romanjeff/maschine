// bridged's command line, shared by bridged's main() and the tests (which run their workers through it):
//
//   bridged [--config F] [--shm-dir D] [--log-dir D] [--stderr]          the supervisor
//   bridged --worker <id> --serial S --product P --usb vid:pid:bus:address:audio [same paths]
//   bridged --version
//
// SIGTERM and SIGINT stop either cleanly.
#pragma once

#include "daemon/Matcher.h"

#include <functional>
#include <memory>
#include <vector>

namespace bridge {

bool isWorkerInvocation(int argc, char** argv);
int daemonMain(int argc, char** argv, const std::vector<DeviceMatcher>& matchers,
               const std::function<std::unique_ptr<DeviceWatcher>()>& makeWatcher);

} // namespace bridge
