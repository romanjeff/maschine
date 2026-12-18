#include "io/PinLibrary.h"

#include <dlfcn.h>
#include <link.h>

namespace touchingpads {

namespace {
const char here = 0;  // an address that is surely in this library
} // namespace

bool pinThisLibrary()
{
    Dl_info info{};
    link_map *self = nullptr, *program = nullptr;
    if (!dladdr1(const_cast<char *>(&here), &info, reinterpret_cast<void **>(&self), RTLD_DL_LINKMAP) || !self)
        return false;
    if (void *handle = dlopen(nullptr, RTLD_NOW)) {
        dlinfo(handle, RTLD_DI_LINKMAP, &program);
        dlclose(handle);
    }
    if (self == program)  // linked into the program itself, as in the tests: never unloaded
        return true;
    return dlopen(self->l_name, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE) != nullptr;
}

std::string pathOfThisLibrary()
{
    Dl_info info{};
    return dladdr(&here, &info) && info.dli_fname ? info.dli_fname : "an unknown file";
}

} // namespace touchingpads
