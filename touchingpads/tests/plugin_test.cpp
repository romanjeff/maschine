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
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <thread>
#include <vector>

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

/// What a state does when loaded: the whole of it, or nothing.
std::vector<uint8_t> save(Instance &i)
{
    MemoryStream stream;
    CHECK(i.component->getState(&stream) == kResultOk);
    const auto *data = reinterpret_cast<const uint8_t *>(stream.getData());
    return {data, data + stream.getSize()};
}

tresult load(Instance &i, const std::vector<uint8_t> &bytes)
{
    MemoryStream stream(const_cast<uint8_t *>(bytes.data()), static_cast<TSize>(bytes.size()));
    return i.component->setState(&stream);
}

/// A host that hands over a long read in pieces.
class Trickle : public MemoryStream {
public:
    using MemoryStream::MemoryStream;
    tresult PLUGIN_API read(void *data, int32 numBytes, int32 *numBytesRead) override
    {
        return MemoryStream::read(data, numBytes > 100 ? 7 : numBytes, numBytesRead);
    }
};

constexpr size_t kKnobBytes = 12 + 33 * 12;  // magic, version, count, and an entry for each knob

/// The state of this plug-in with the given bytes after the knobs.
std::vector<uint8_t> withTail(std::vector<uint8_t> knobs, const std::vector<uint8_t> &tail)
{
    knobs.resize(kKnobBytes);
    knobs.insert(knobs.end(), tail.begin(), tail.end());
    return knobs;
}

void savesPlace()
{
    // What follows the knobs: a name, a channel, a text.
    const std::vector<uint8_t> tail{10, 0, 0, 0, 'S', 'o', 'm', 'e', ' ', 'S', 'y', 'n', 't', 'h', 5,
                                    3, 0, 0, 0, 'a', 'b', 'c'};
    Instance a;
    CHECK(make(a));
    const std::vector<uint8_t> fresh = save(a);
    CHECK(fresh.size() == kKnobBytes + 9);  // no place yet, no text
    CHECK(std::vector<uint8_t>(fresh.begin() + kKnobBytes, fresh.end()) == std::vector<uint8_t>(9, 0));

    a.controller->setParamNormalized(kProgramId, 40.0 / 127);
    const std::vector<uint8_t> state = withTail(save(a), tail);
    Instance b;
    CHECK(make(b));
    CHECK(load(b, state) == kResultOk);
    CHECK(b.controller->getParamNormalized(kProgramId) == 40.0 / 127);
    CHECK(save(b) == state);  // knobs, place, channel and the text a later version wrote, as they were
    CHECK(outputText(b.controller) == "Some Synth ch 6");  // not looked for yet

    // The Hub joins later, and the place goes with it: saved the same, and not lost when it is not found.
    CHECK(b.component->setActive(true) == kResultOk);
    CHECK(save(b) == state);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(save(b) == state);
    // Loaded into an instance that is in the Hub already: saved as loaded at once.
    const std::vector<uint8_t> other = withTail(state, {3, 0, 0, 0, 'x', 'y', 'z', 0, 0, 0, 0, 0});
    CHECK(load(b, other) == kResultOk);
    CHECK(save(b) == other);
    CHECK(load(b, state) == kResultOk);
    CHECK(b.component->setActive(false) == kResultOk);
    CHECK(save(b) == state);
    // After terminate() as well.
    CHECK(b.component->terminate() == kResultOk);
    CHECK(save(b) == state);

    // A state that stops anywhere, has another version or too much in it changes nothing.
    Instance c;
    CHECK(make(c));
    CHECK(c.component->setActive(true) == kResultOk);
    c.controller->setParamNormalized(kProgramId, 90.0 / 127);
    const std::vector<uint8_t> before = save(c);
    for (size_t n = 0; n < state.size(); ++n) {
        CHECK(load(c, std::vector<uint8_t>(state.begin(), state.begin() + static_cast<std::ptrdiff_t>(n))) == kResultFalse);
        if (n % 50 == 0 || n + 1 >= state.size() - tail.size())
            CHECK(save(c) == before);
    }
    CHECK(save(c) == before);
    std::vector<uint8_t> version2 = state;
    version2[4] = 2;
    CHECK(load(c, version2) == kResultFalse);
    std::vector<uint8_t> wrongMagic = state;
    wrongMagic[0] = 'X';
    CHECK(load(c, wrongMagic) == kResultFalse);
    CHECK(load(c, withTail(state, {255, 255, 255, 255})) == kResultFalse);  // a name longer than there is
    CHECK(load(c, withTail(state, {0, 0, 0, 0, 16, 0, 0, 0, 0})) == kResultFalse);  // not a channel
    CHECK(save(c) == before);
    CHECK(c.controller->getParamNormalized(kProgramId) == 90.0 / 127);

    // A stream that gives the rest in small pieces is as good.
    const std::vector<uint8_t> small = withTail(state, {3, 0, 0, 0, 'x', 'y', 'z', 1, 1, 0, 0, 0, 't'});
    Trickle trickle(const_cast<uint8_t *>(small.data()), static_cast<TSize>(small.size()));
    CHECK(c.component->setState(&trickle) == kResultOk);
    CHECK(save(c) == small);

    // What comes after the end does not matter.
    std::vector<uint8_t> longer = state;
    longer.insert(longer.end(), {1, 2, 3, 4, 5});
    CHECK(load(c, longer) == kResultOk);
    CHECK(save(c) == state);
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
    savesPlace();
    unload(lib);
    CHECK(!isLoaded(argv[1]));  // so that an updated plug-in can be loaded
    survivesHangingCard(argv[1]);

    printf("plugin_test: %d failed\n", checkFailures);
    return checkExit();
}
