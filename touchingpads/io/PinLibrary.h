// Keeps this plug-in's code in memory for threads that may still need it after the plug-in has been unloaded.
#pragma once

namespace touchingpads {

/// Keeps the library this code is in loaded until the process ends. False if that cannot be done.
bool pinThisLibrary();

} // namespace touchingpads
