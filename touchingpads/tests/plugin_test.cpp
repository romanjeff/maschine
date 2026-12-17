// Loads the built plug-in as a host does and checks what it saves and how the Preset knob behaves.
// Usage: plugin_test <path to TouchingPads.so>
#include "tests/Check.h"

#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include <dlfcn.h>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

// Parameter IDs are permanent, so the test may state them.
constexpr ParamID kPresetId = 0, kModeId = 1, kProgramId = 6, kOutputId = 32;
constexpr double kPoly = 0.0, kChannel = 0.5, kCc = 1.0;

struct Instance {
    IComponent *component = nullptr;
    IEditController *controller = nullptr;
    ~Instance()
    {
        if (controller) controller->release();
        if (component) { component->terminate(); component->release(); }
    }
};

IPluginFactory *factory = nullptr;
HostApplication host;

bool make(Instance &i)
{
    PClassInfo info{};
    factory->getClassInfo(0, &info);
    if (factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void **>(&i.component)) != kResultOk)
        return false;
    i.component->initialize(&host);
    return i.component->queryInterface(IEditController::iid, reinterpret_cast<void **>(&i.controller)) == kResultOk;
}

} // namespace

int main(int, char **argv)
{
    void *lib = dlopen(argv[1], RTLD_NOW);
    if (!lib) { printf("%s\n", dlerror()); return 2; }
    reinterpret_cast<bool (*)(void *)>(dlsym(lib, "ModuleEntry"))(lib);
    factory = reinterpret_cast<IPluginFactory *(*)()>(dlsym(lib, "GetPluginFactory"))();

    Instance a;
    CHECK(make(a));
    CHECK(a.controller->getParameterCount() == 33);

    // A knob turned before the host calls process() must be in the saved state.
    a.controller->setParamNormalized(kProgramId, 40.0 / 127);
    a.controller->setParamNormalized(kPresetId, 1.0);   // preset 2 sets Pressure mode Channel
    CHECK(a.controller->getParamNormalized(kModeId) == kChannel);
    a.controller->setParamNormalized(kModeId, kCc);
    MemoryStream saved;
    CHECK(a.component->getState(&saved) == kResultOk);

    Instance b;
    CHECK(make(b));
    saved.seek(0, IBStream::kIBSeekSet, nullptr);
    CHECK(b.component->setState(&saved) == kResultOk);
    CHECK(b.controller->getParamNormalized(kProgramId) == 40.0 / 127);
    CHECK(b.controller->getParamNormalized(kPresetId) == 1.0);
    CHECK(b.controller->getParamNormalized(kModeId) == kCc);   // loading did not apply the preset

    // A host repeating the Preset value after setState must not overwrite the loaded Pressure mode ...
    b.controller->setParamNormalized(kPresetId, 1.0);
    CHECK(b.controller->getParamNormalized(kModeId) == kCc);
    // ... but a different preset does.
    b.controller->setParamNormalized(kPresetId, 0.0);
    CHECK(b.controller->getParamNormalized(kModeId) == kPoly);

    // Out-of-range and NaN values give valid step texts.
    String128 text;
    CHECK(b.controller->getParamStringByValue(kModeId, 7.0, text) == kResultOk);
    CHECK(b.controller->getParamStringByValue(kModeId, 0.0 / 0.0, text) == kResultOk);
    CHECK(b.controller->getParamStringByValue(kOutputId, 0.3, text) == kResultOk && text[0] == 'p');

    printf("plugin_test: %d failed\n", checkFailures);
    return checkExit();
}
