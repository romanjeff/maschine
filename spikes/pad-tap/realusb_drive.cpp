#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include <chrono>
#include <dlfcn.h>
#include <thread>
using namespace Steinberg; using namespace Steinberg::Vst;
extern "C" int drive(void *lib, int on) {
    static IComponent *c = nullptr; static HostApplication host;
    if (!c) {
        reinterpret_cast<bool (*)(void *)>(dlsym(lib, "ModuleEntry"))(lib);
        auto *f = reinterpret_cast<IPluginFactory *(*)()>(dlsym(lib, "GetPluginFactory"))();
        PClassInfo i{}; f->getClassInfo(0, &i);
        f->createInstance(i.cid, IComponent::iid, reinterpret_cast<void **>(&c)); c->initialize(&host);
    }
    c->setActive(on); std::this_thread::sleep_for(std::chrono::milliseconds(100)); return 0;
}
