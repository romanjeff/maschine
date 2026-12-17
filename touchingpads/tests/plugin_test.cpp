// Loads the built plug-in as a host does and checks what it saves and how the Preset knob behaves.
// Usage: plugin_test <path to TouchingPads.so>
#include "tests/Check.h"
#include "tests/HangingCard.h"

#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include "pluginterfaces/vst/ivstevents.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <dlfcn.h>
#include <string>
#include <thread>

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

std::string outputText(IEditController *c)
{
    String128 text{};
    CHECK(c->getParamStringByValue(kOutputId, 0.0, text) == kResultOk);
    std::string s;
    for (const char16 *p = text; *p; ++p)
        s += static_cast<char>(*p);
    return s;
}

/// The host's list of events, with one note-on.
class OneNote : public IEventList {
public:
    int32 PLUGIN_API getEventCount() override { return 1; }
    tresult PLUGIN_API getEvent(int32, Event &e) override
    {
        e = {};
        e.type = Event::kNoteOnEvent;
        e.noteOn.pitch = 60;
        e.noteOn.velocity = 0.5f;
        return kResultOk;
    }
    tresult PLUGIN_API addEvent(Event &) override { return kResultFalse; }
    tresult PLUGIN_API queryInterface(const TUID, void **) override { return kNoInterface; }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
};

/// The build PC has no ALSA sequencer: the plug-in must run all the same, and say so.
void playWithoutSequencer(Instance &i)
{
    IAudioProcessor *processor = nullptr;
    CHECK(i.component->queryInterface(IAudioProcessor::iid, reinterpret_cast<void **>(&processor)) == kResultOk);
    ProcessSetup setup{kRealtime, kSample32, 64, 48000.0};
    processor->setupProcessing(setup);
    for (int round = 0; round < 3; ++round) {
        CHECK(i.component->setActive(true) == kResultOk);
        std::array<float, 64> left, right;
        left.fill(1.f);
        right.fill(1.f);
        float *channels[] = {left.data(), right.data()};
        AudioBusBuffers bus;
        bus.numChannels = 2;
        bus.channelBuffers32 = channels;
        OneNote notes;
        ProcessData data;
        data.numSamples = 64;
        data.numOutputs = 1;
        data.outputs = &bus;
        data.inputEvents = &notes;
        CHECK(processor->process(data) == kResultOk);
        const auto silent = [](float v) { return v == 0.f; };
        CHECK(std::all_of(left.begin(), left.end(), silent) && std::all_of(right.begin(), right.end(), silent));
        for (int wait = 0; wait < 500 && outputText(i.controller) != "no MIDI"; ++wait)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(outputText(i.controller) == "no MIDI");
        CHECK(i.component->setActive(false) == kResultOk);
    }
    processor->release();
}

void savesAndLoads()
{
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

    playWithoutSequencer(b);
}

void silent(const char *, int, const char *, int, const char *, ...) {}

void *load(const char *path)
{
    void *lib = dlopen(path, RTLD_NOW);
    if (!lib)
        return nullptr;
    reinterpret_cast<bool (*)(void *)>(dlsym(lib, "ModuleEntry"))(lib);
    factory = reinterpret_cast<IPluginFactory *(*)()>(dlsym(lib, "GetPluginFactory"))();
    return lib;
}

void unload(void *lib)
{
    factory->release();
    reinterpret_cast<bool (*)()>(dlsym(lib, "ModuleExit"))();
    dlclose(lib);
}

bool isLoaded(const char *path)
{
    void *lib = dlopen(path, RTLD_NOW | RTLD_NOLOAD);
    if (lib)
        dlclose(lib);
    return lib != nullptr;
}

/// The SD card hangs while the plug-in is removed and unloaded, and answers later.
void survivesHangingCard(const char *path)
{
    char dir[] = "/tmp/tp-plugin-XXXXXX";
    CHECK(mkdtemp(dir));
    setenv("TOUCHINGPADS_LOG_DIR", dir, 1);
    HangingCard card(dir);
    void *lib = load(path);
    {
        Instance i;
        CHECK(make(i));
        CHECK(i.component->setActive(true) == kResultOk);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const auto start = std::chrono::steady_clock::now();
        i.component->setActive(false);
        i.controller->release();
        i.controller = nullptr;
        i.component->terminate();
        i.component->release();
        i.component = nullptr;
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(300));
    }
    unload(lib);
    CHECK(isLoaded(path));  // its log thread still needs the code
    card.wakeUp();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(card.read().find("TouchingPads stopped\n") != std::string::npos);
}

} // namespace

int main(int, char **argv)
{
    setenv("TOUCHINGPADS_LOG_DIR", "/tmp", 1);
    // alsa-lib would print that there is no sequencer. Only this test may silence it: in Maschine, the
    // handler is Maschine's.
    snd_lib_error_set_handler(silent);
    void *lib = load(argv[1]);
    if (!lib) { printf("%s\n", dlerror()); return 2; }
    savesAndLoads();
    unload(lib);
    CHECK(!isLoaded(argv[1]));  // so that an updated plug-in can be loaded
    survivesHangingCard(argv[1]);

    printf("plugin_test: %d failed\n", checkFailures);
    return checkExit();
}
