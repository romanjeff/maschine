// Loads the built plug-in as a host does and checks what it saves and how the Preset knob behaves.
// Usage: plugin_test <path to TouchingPads.so>
#include "tests/Check.h"
#include "tests/HangingCard.h"
#include "tests/LogFolder.h"
#include "tests/PresetFolder.h"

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
#include <utility>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

// Parameter IDs are permanent, so the test may state them.
constexpr ParamID kPresetId = 0, kModeId = 1, kBankId = 5, kProgramId = 6, kSendId = 7, kKnobId = 8, kOutputId = 32;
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
HostApplication &host()
{
    static HostApplication application;  // not global: it needs IDs of the SDK that might not be set up yet
    return application;
}

bool make(Instance &i)
{
    PClassInfo info{};
    factory->getClassInfo(0, &info);
    if (factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void **>(&i.component)) != kResultOk)
        return false;
    i.component->initialize(&host());
    return i.component->queryInterface(IEditController::iid, reinterpret_cast<void **>(&i.controller)) == kResultOk;
}

std::string ascii(const char16 *text)
{
    std::string s;
    for (; *text; ++text)
        s += static_cast<char>(*text);
    return s;
}

std::string textOf(IEditController *c, ParamID id, double value)
{
    String128 text{};
    CHECK(c->getParamStringByValue(id, value, text) == kResultOk);
    return ascii(text);
}

std::string outputText(IEditController *c) { return textOf(c, kOutputId, 0.0); }

std::string titleOf(IEditController *c, ParamID id)
{
    ParameterInfo info{};
    CHECK(c->getParameterInfo(static_cast<int32>(id), info) == kResultOk && info.id == id);
    return ascii(info.title);
}

double position(int n) { return n / 63.0; }  // of the Preset knob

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
    a.controller->setParamNormalized(kPresetId, 1.0);   // past the end: the last one, Tonverk, sets Pressure mode Channel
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

/// What follows the knobs: a name, a channel, a text.
std::vector<uint8_t> tailOf(const std::string &port, uint8_t channel, const std::string &text)
{
    std::vector<uint8_t> tail;
    const auto add = [&](const std::string &s) {
        for (int shift = 0; shift < 32; shift += 8)
            tail.push_back(static_cast<uint8_t>(s.size() >> shift));
        tail.insert(tail.end(), s.begin(), s.end());
    };
    add(port);
    tail.push_back(channel);
    add(text);
    return tail;
}

/// The preset text in a state without a place.
std::string textIn(const std::vector<uint8_t> &state)
{
    return state.size() < kKnobBytes + 9 ? "" : std::string(state.begin() + kKnobBytes + 9, state.end());
}

void savesPlace()
{
    const std::vector<uint8_t> tail = tailOf("Some Synth", 5, "name = Peak\n");
    Instance a;
    CHECK(make(a));
    const std::vector<uint8_t> fresh = save(a);
    CHECK(std::vector<uint8_t>(fresh.begin() + kKnobBytes, fresh.begin() + kKnobBytes + 5) == std::vector<uint8_t>(5, 0));  // no place yet
    CHECK(textIn(fresh).find("\nname = Peak\n") != std::string::npos);

    a.controller->setParamNormalized(kProgramId, 40.0 / 127);
    const std::vector<uint8_t> state = withTail(save(a), tail);
    Instance b;
    CHECK(make(b));
    CHECK(load(b, state) == kResultOk);
    CHECK(b.controller->getParamNormalized(kProgramId) == 40.0 / 127);
    CHECK(save(b) == state);  // knobs, place, channel and the text, as they were
    CHECK(outputText(b.controller) == "Some Synth ch 6");  // not looked for yet

    // The Hub joins later, and the place goes with it: saved the same, and not lost when it is not found.
    CHECK(b.component->setActive(true) == kResultOk);
    CHECK(save(b) == state);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(save(b) == state);
    // Loaded into an instance that is in the Hub already: saved as loaded at once.
    const std::vector<uint8_t> other = withTail(state, tailOf("xyz", 0, "name = PEAK"));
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
    const std::vector<uint8_t> small = withTail(state, tailOf("xyz", 1, "name = peak\n# " + std::string(500, 't')));
    Trickle trickle(const_cast<uint8_t *>(small.data()), static_cast<TSize>(small.size()));
    CHECK(c.component->setState(&trickle) == kResultOk);
    CHECK(save(c) == small);

    // What comes after the end does not matter.
    std::vector<uint8_t> longer = state;
    longer.insert(longer.end(), {1, 2, 3, 4, 5});
    CHECK(load(c, longer) == kResultOk);
    CHECK(save(c) == state);
}

/// What the plug-in tells the host.
class Handler : public IComponentHandler {
public:
    tresult PLUGIN_API beginEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override
    {
        edits.emplace_back(id, value);
        return kResultOk;
    }
    tresult PLUGIN_API endEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API restartComponent(int32 f) override
    {
        ++restarts;
        flags |= f;
        if (controller)  // Maschine reads the names again within this call
            name = titleOf(controller, kKnobId);
        return kResultOk;
    }
    tresult PLUGIN_API queryInterface(const TUID, void **) override { return kNoInterface; }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }

    std::vector<std::pair<ParamID, double>> edits;
    int restarts = 0;
    int32 flags = 0;
    std::string name;
    IEditController *controller = nullptr;
};

/// Titles, texts and the two knobs change at once with the preset.
void presetsOnScreen()
{
    const PresetFolder folder;
    folder.write("mono.txt", "name = Mono\npressure = cc 20\nprogram send = yes\nbank = direct 4\n"
                             "knob = Type | cc 70 | 0-127 | low, high\nknob = Cut | cc 29 61 | 0-255\n");
    Handler handler;
    Instance a;
    CHECK(make(a));
    a.controller->setComponentHandler(&handler);
    handler.controller = a.controller;
    ParameterInfo info{};
    CHECK(a.controller->getParameterInfo(kPresetId, info) == kResultOk && info.stepCount == 63);
    CHECK(a.controller->getParameterInfo(kKnobId, info) == kResultOk && info.stepCount == 0);

    CHECK(textOf(a.controller, kPresetId, position(0)) == "Peak" && textOf(a.controller, kPresetId, position(1)) == "Artemis");
    CHECK(textOf(a.controller, kPresetId, position(4)) == "Typhon" && textOf(a.controller, kPresetId, position(6)) == "Tonverk");
    CHECK(textOf(a.controller, kPresetId, position(7)) == "Mono" && textOf(a.controller, kPresetId, 1.0) == "Mono");
    CHECK(titleOf(a.controller, kKnobId) == "Cutoff" && titleOf(a.controller, kKnobId + 23) == "ModEnv1 Rel");
    CHECK(textOf(a.controller, kKnobId, 1.0) == "255" && textOf(a.controller, kBankId, 0.0) == "A");
    CHECK(textOf(a.controller, kBankId, 1.0) == "D");  // Peak: banks A to D

    a.controller->setParamNormalized(kKnobId, 0.75);
    a.controller->setParamNormalized(kPresetId, position(7));
    CHECK(handler.restarts == 1 && (handler.flags & kParamTitlesChanged) && (handler.flags & kParamValuesChanged));
    CHECK(handler.name == "Type");
    CHECK(handler.edits == (std::vector<std::pair<ParamID, double>>{{kModeId, kCc}, {kSendId, 1.0}}));
    CHECK(a.controller->getParamNormalized(kModeId) == kCc && a.controller->getParamNormalized(kSendId) == 1.0);
    CHECK(a.controller->getParamNormalized(kKnobId) == 0.75);  // the knobs stay where they are
    CHECK(textOf(a.controller, kKnobId, 0.75) == "high" && titleOf(a.controller, kKnobId + 1) == "Cut");
    for (ParamID id = kKnobId + 2; id < kOutputId; ++id)
        CHECK(titleOf(a.controller, id) == "-" && textOf(a.controller, id, 0.5) == "-");
    CHECK(textOf(a.controller, kBankId, 0.0) == "A" && textOf(a.controller, kBankId, 2.0 / 15) == "C");
    CHECK(textOf(a.controller, kBankId, 1.0) == "D");  // past the last bank it stays there
    a.controller->setParamNormalized(kPresetId, position(20));  // still the last one
    CHECK(handler.restarts == 1 && handler.edits.size() == 2);
    CHECK(textIn(save(a)).starts_with("name = Mono\n"));

    // A file in the place of the first preset counts for a new instance too.
    folder.write("peak.txt", "name = peak\npressure = channel\nknob = Mine | cc 70 | 0-127\n");
    Instance b;
    CHECK(make(b));
    CHECK(titleOf(b.controller, kKnobId) == "Mine" && b.controller->getParamNormalized(kModeId) == kChannel);
    CHECK(textOf(b.controller, kBankId, 0.0) == "-");  // a preset without banks
    a.controller->setComponentHandler(nullptr);
}

/// Which preset a project opens with.
void presetsInProjects(const LogFolder &logs)
{
    const PresetFolder folder;
    folder.write("broken.txt", "name = X\nloud\n");
    const std::string mine = "name = My Synth\npressure = channel\nprogram send = yes\nknob = Mine | cc 70 | 0-127\n";
    Instance a;
    CHECK(make(a));
    a.controller->setParamNormalized(kModeId, kCc);
    a.controller->setParamNormalized(kPresetId, position(2));
    a.controller->setParamNormalized(kModeId, kCc);
    const std::vector<uint8_t> second = save(a);
    CHECK(textIn(second).find("\nname = Analog Four MKII\n") != std::string::npos);

    // Not on the list: added to its end, and nothing else of the project changes.
    Handler handler;
    Instance b;
    CHECK(make(b));
    b.controller->setComponentHandler(&handler);
    handler.controller = b.controller;
    CHECK(load(b, withTail(second, tailOf("", 0, mine))) == kResultOk);
    CHECK(b.controller->getParamNormalized(kPresetId) == position(7));
    CHECK(textOf(b.controller, kPresetId, position(7)) == "My Synth" && titleOf(b.controller, kKnobId) == "Mine");
    CHECK(handler.name == "Mine" && handler.edits.empty());
    CHECK(b.controller->getParamNormalized(kModeId) == kCc && b.controller->getParamNormalized(kSendId) == 0.0);
    CHECK(textIn(save(b)) == mine);
    // The host repeats the value of the project, or the one it has read since.
    b.controller->setParamNormalized(kPresetId, position(2));
    b.controller->setParamNormalized(kPresetId, position(7));
    b.controller->setParamNormalized(kPresetId, position(2));
    CHECK(b.controller->getParamNormalized(kPresetId) == position(7) && textIn(save(b)) == mine);
    CHECK(b.controller->getParamNormalized(kModeId) == kCc && handler.edits.empty());
    // Each time the host is told to look again, or the screen would show the preset that was not taken.
    handler.flags = handler.restarts = 0;
    b.controller->setParamNormalized(kPresetId, position(2));
    CHECK(handler.restarts == 1 && (handler.flags & kParamValuesChanged));
    // After a real turn that position is one like any other.
    b.controller->setParamNormalized(kPresetId, position(3));
    b.controller->setParamNormalized(kPresetId, position(2));
    CHECK(titleOf(b.controller, kKnobId) == "F1 Cutoff");
    // Also if the preset stays the same: past the end of the list.
    CHECK(load(b, withTail(second, tailOf("", 0, mine))) == kResultOk);
    b.controller->setParamNormalized(kPresetId, position(9));
    b.controller->setParamNormalized(kPresetId, position(2));
    CHECK(titleOf(b.controller, kKnobId) == "F1 Cutoff");
    // And some time after loading it is a turn, even the first one.
    CHECK(load(b, withTail(second, tailOf("", 0, mine))) == kResultOk);
    b.controller->setParamNormalized(kPresetId, position(2));
    CHECK(titleOf(b.controller, kKnobId) == "Mine");
    std::this_thread::sleep_for(std::chrono::milliseconds(2100));
    b.controller->setParamNormalized(kPresetId, position(2));
    CHECK(titleOf(b.controller, kKnobId) == "F1 Cutoff" && b.controller->getParamNormalized(kPresetId) == position(2));

    // The project's text wins over the preset of that name, wherever the knob stood.
    CHECK(load(b, withTail(second, tailOf("", 0, "name = ARTEMIS\nknob = Old | cc 70 | 0-127\n"))) == kResultOk);
    CHECK(b.controller->getParamNormalized(kPresetId) == position(1) && titleOf(b.controller, kKnobId) == "Old");
    CHECK(textOf(b.controller, kPresetId, position(7)) == "Tonverk");  // the other project's is gone

    // No text: the position. A text that is no preset: the same, with a line in the log, and the rest loads.
    CHECK(load(b, withTail(second, tailOf("", 0, ""))) == kResultOk);
    CHECK(textIn(save(b)) == textIn(second) && titleOf(b.controller, kKnobId) == "F1 Cutoff");
    CHECK(load(b, withTail(second, tailOf("Some Synth", 5, "name = X\nnonsense\n"))) == kResultOk);
    CHECK(titleOf(b.controller, kKnobId) == "F1 Cutoff" && outputText(b.controller) == "Some Synth ch 6");
    CHECK(b.controller->getParamNormalized(kModeId) == kCc);
    // Perhaps a later version can read it: it is kept until another preset is chosen.
    CHECK(load(b, save(b)) == kResultOk);
    CHECK(save(b) == withTail(second, tailOf("Some Synth", 5, "name = X\nnonsense\n")));
    b.controller->setParamNormalized(kPresetId, position(1));
    b.controller->setParamNormalized(kPresetId, position(2));
    const std::vector<uint8_t> chosen = save(b), end = tailOf("Some Synth", 5, textIn(second));
    CHECK(std::vector<uint8_t>(chosen.begin() + kKnobBytes, chosen.end()) == end);
    CHECK(load(b, withTail(second, tailOf("Some Synth", 5, "name = X\nnonsense\n"))) == kResultOk);

    // What was wrong is in the log once there is one.
    logs.use();
    CHECK(b.component->setActive(true) == kResultOk);
    CHECK(logs.waitFor("preset file 'broken.txt': line 2: 'loud'", 1));
    CHECK(logs.waitFor("project's preset not used: line 2: 'nonsense'", 3));
    CHECK(logs.waitFor("preset 'Analog Four MKII'", 1));  // else the Hub may only see the next one
    CHECK(load(b, withTail(second, tailOf("", 0, "volume = 3"))) == kResultOk);
    CHECK(logs.waitFor("project's preset not used: line 1: 'volume'", 1));
    CHECK(logs.waitFor("preset 'Analog Four MKII'", 2));
    CHECK(b.component->setActive(false) == kResultOk);
    b.controller->setComponentHandler(nullptr);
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
    const LogFolder logs;
    logs.use();
    setenv("TOUCHINGPADS_PRESET_DIR", "/tmp/there-is-no-such-folder", 1);
    // alsa-lib would print that there is no sequencer. Only this test may silence it: in Maschine, the
    // handler is Maschine's.
    snd_lib_error_set_handler(silent);
    void *lib = load(argv[1]);
    if (!lib) { printf("%s\n", dlerror()); return 2; }
    savesAndLoads();
    savesPlace();
    presetsOnScreen();
    presetsInProjects(logs);
    unload(lib);
    CHECK(!isLoaded(argv[1]));  // so that an updated plug-in can be loaded
    survivesHangingCard(argv[1]);

    printf("plugin_test: %d failed\n", checkFailures);
    return checkExit();
}
