// The whole plug-in with a pretend MIDI connection, driven as Maschine would: what really goes out when presets are
// turned and projects are loaded. It is linked into this program, because the built plug-in has the real connection.
#include "tests/Check.h"
#include "tests/FakeMidiLink.h"
#include "tests/LogFolder.h"
#include "tests/PresetFolder.h"

#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

constexpr ParamID kPreset = 0, kBank = 5, kProgram = 6, kSend = 7, kKnob = 8, kCount = 33;

void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

/// Exactly these messages since the last call, as status and data.
bool sent(std::initializer_list<std::array<int, 3>> expected)
{
    std::vector<touchingpads::MidiMsg> got;
    {
        const std::lock_guard lock(fake::mutex);
        got.swap(fake::sent);
    }
    const bool same = std::equal(got.begin(), got.end(), expected.begin(), expected.end(),
                                 [](const auto &m, const auto &e) { return m.status == e[0] && m.d1 == e[1] && m.d2 == e[2]; });
    if (!same)
        for (const auto &m : got)
            printf("  %02X %d %d\n", m.status, m.d1, m.d2);
    return same;
}

/// One Sound with the plug-in. This host is the most talkative one there could be: it hands every edit back to the
/// audio side later, and repeats all values whenever it is told that some have changed.
class Sound : public IComponentHandler {
public:
    Sound()
    {
        PClassInfo info{};
        IPluginFactory *factory = GetPluginFactory();
        factory->getClassInfo(0, &info);
        CHECK(factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void **>(&component)) == kResultOk);
        static HostApplication host;
        component->initialize(&host);
        component->queryInterface(IEditController::iid, reinterpret_cast<void **>(&controller));
        component->queryInterface(IAudioProcessor::iid, reinterpret_cast<void **>(&processor));
        controller->setComponentHandler(this);
        ProcessSetup setup{kRealtime, kSample32, 64, 48000.0};
        processor->setupProcessing(setup);
    }
    ~Sound()
    {
        component->setActive(false);
        controller->setComponentHandler(nullptr);
        processor->release();
        controller->release();
        component->terminate();
        component->release();
    }

    /// The user turns a knob on the device.
    void turn(ParamID id, double value)
    {
        controller->setParamNormalized(id, value);
        waiting.emplace_back(id, value);
    }
    void process()
    {
        ParameterChanges changes;
        for (const auto &[id, value] : waiting) {
            int32 index = 0;
            changes.addParameterData(id, index)->addPoint(0, value, index);
        }
        waiting.clear();
        ProcessData data;
        data.numSamples = 0;
        data.inputParameterChanges = &changes;
        CHECK(processor->process(data) == kResultOk);
    }
    void run(int ms)
    {
        for (int i = 0; i < ms; i += 5) {
            process();
            sleepMs(5);
        }
    }
    void repeatAll()
    {
        for (ParamID id = 0; id < kCount; ++id)
            turn(id, controller->getParamNormalized(id));
    }
    std::vector<uint8_t> save()
    {
        MemoryStream stream;
        CHECK(component->getState(&stream) == kResultOk);
        const auto *data = reinterpret_cast<const uint8_t *>(stream.getData());
        return {data, data + stream.getSize()};
    }
    void load(std::vector<uint8_t> state)
    {
        MemoryStream stream(state.data(), static_cast<TSize>(state.size()));
        CHECK(component->setState(&stream) == kResultOk);
    }

    tresult PLUGIN_API beginEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override
    {
        waiting.emplace_back(id, value);
        return kResultOk;
    }
    tresult PLUGIN_API endEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API restartComponent(int32) override
    {
        repeatAll();
        return kResultOk;
    }
    tresult PLUGIN_API queryInterface(const TUID, void **) override { return kNoInterface; }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }

    IComponent *component = nullptr;
    IEditController *controller = nullptr;
    IAudioProcessor *processor = nullptr;
    std::vector<std::pair<ParamID, double>> waiting;  // for the next process()
};

double position(int n) { return n / 63.0; }
double program(int n) { return n / 127.0; }

/// The state with a place on the fake synth, instead of none.
std::vector<uint8_t> at(std::vector<uint8_t> state, uint8_t channel)
{
    const auto place = state.begin() + 12 + kCount * 12;
    CHECK(std::vector<uint8_t>(place, place + 5) == std::vector<uint8_t>(5, 0));
    state[static_cast<size_t>(place - state.begin()) + 4] = channel;
    const std::string name = "Fake Synth";
    const auto after = state.begin() + 12 + kCount * 12;
    *after = static_cast<uint8_t>(name.size());
    state.insert(after + 4, name.begin(), name.end());
    return state;
}

void onlyWhatIsAsked()
{
    const PresetFolder folder;  // after the seven built-in ones
    folder.write("a.txt", "name = Yes A\nprogram send = yes\nbank = spread 8\nsetup = cc 31 1\nknob = A | cc 70 | 0-127\n");
    folder.write("b.txt", "name = Yes B\nprogram send = yes\nsetup = cc 31 2\nknob = B | cc 71 | 10-20\n");
    folder.write("c.txt", "name = No C\nprogram send = no\nsetup = cc 31 3\nknob = C | cc 72 | 0-127\n");

    std::vector<uint8_t> project;
    {
        Sound s;
        s.turn(kPreset, position(7));
        s.turn(kKnob, 0.5);
        s.turn(kProgram, program(9));
        project = at(s.save(), 4);  // Program send is Yes, from the preset
    }
    // A project, loaded before the plug-in is switched on: its setup only, whatever the host repeats.
    Sound s;
    s.load(project);
    CHECK(s.component->setActive(true) == kResultOk);
    s.repeatAll();
    s.run(700);
    s.repeatAll();
    s.run(500);
    CHECK(s.controller->getParamNormalized(kSend) == 1.0);
    CHECK(sent({{0xB4, 31, 1}}));

    // Through presets that say Yes and No, with the host's answers coming late.
    for (const int n : {8, 9, 8, 7, 9, 8}) {
        s.turn(kPreset, position(n));
        if (n != 9)
            s.process();
        sleepMs(30);
    }
    s.run(1000);
    CHECK(s.controller->getParamNormalized(kSend) == 1.0);
    CHECK(sent({{0xB4, 31, 2}}));

    // Then the user's own hand.
    s.turn(kKnob, 1.0);
    s.run(100);
    CHECK(sent({{0xB4, 71, 20}}));
    for (int n = 10; n <= 12; ++n) {
        s.turn(kProgram, program(n));
        s.run(50);
    }
    s.run(700);
    CHECK(sent({{0xC4, 12, 0}}));
    s.turn(kPreset, position(9));  // this one says No
    s.run(700);
    s.turn(kProgram, program(20));
    s.turn(kBank, 0.5);
    s.run(700);
    CHECK(sent({{0xB4, 31, 3}}));
    s.turn(kSend, 1.0);
    s.run(1000);
    CHECK(sent({{0xC4, 20, 0}}));

    // The audio side stands still while a preset switches Program send on, and hears of it long after.
    s.turn(kPreset, position(9));
    s.turn(kSend, 0.0);
    s.run(600);
    s.turn(kPreset, position(8));
    sleepMs(700);
    s.run(700);
    CHECK(s.controller->getParamNormalized(kSend) == 1.0);
    CHECK(sent({{0xB4, 31, 2}}));

    // Another project in the running plug-in, at another place.
    s.load(at(Sound().save(), 9));
    s.run(700);
    CHECK(sent({}));  // the first preset, Peak, has no setup messages
    s.load(project);
    s.run(700);
    CHECK(sent({{0xB4, 31, 1}}));
}

} // namespace

int main()
{
    const LogFolder logs;
    logs.use();
    onlyWhatIsAsked();
    printf("pluginmidi_test: %d failed\n", checkFailures);
    return checkExit();
}
