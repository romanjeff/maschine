// Finds, in the tables of a loaded library, the pointer through which it calls ioctl. Only looks, changes nothing.
#pragma once

#include <link.h>

namespace touchingpads {

struct IoctlPointers {
    int count = 0;
    void **slot = nullptr;    // the last one found
    bool unreadable = false;  // a table is not where this code expects it; the rest then says nothing
};

/// Reads nothing outside the memory that the library was loaded to, whatever its tables say.
IoctlPointers findIoctlPointers(const dl_phdr_info &library);

} // namespace touchingpads
