// The library that this code is in: where it is, and keeping it in memory.
#pragma once

#include <string>

namespace touchingpads {

/// Keeps it loaded until the process ends, for threads that may still need it after the plug-in has been unloaded.
/// False if that cannot be done.
bool pinThisLibrary();

/// The file it was loaded from, or "an unknown file".
std::string pathOfThisLibrary();

} // namespace touchingpads
