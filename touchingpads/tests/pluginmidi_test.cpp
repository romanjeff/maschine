// The whole plug-in with a pretend MIDI connection, driven as Maschine would: what really goes out when presets are
// turned and projects are loaded. It is linked into this program, because the built plug-in has the real connection.
#include "tests/Check.h"
#include "tests/FakeMidiLink.h"
#include "tests/LogFolder.h"
#include "tests/PresetFolder.h"

#include "plugin/KnobText.h"

#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

/// This thread has no memory left.
static thread_local bool noMemory = false;

void *operator new(std::size_t size)
{
    void *const p = noMemory ? nullptr : std::malloc(size ? size : 1);
    if (!p)
        throw std::bad_alloc();
    return p;
}
void *operator new(std::size_t size, const std::nothrow_t &) noexcept
{
    return noMemory ? nullptr : std::malloc(size ? size : 1);
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }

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
        if (inRestart)
            inRestart();
        return kResultOk;
    }
    tresult PLUGIN_API queryInterface(const TUID, void **) override { return kNoInterface; }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }

    IComponent *component = nullptr;
    IEditController *controller = nullptr;
    IAudioProcessor *processor = nullptr;
    std::vector<std::pair<ParamID, double>> waiting;  // for the next process()
    std::function<void()> inRestart;                   // what else the host does within restartComponent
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
    folder.write("a.txt", "name = Yes A\nprogram send = yes\nbank = direct 8\nsetup = cc 31 1\nknob = A | cc 70 | 0-127\n");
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

/// The host uses one thread for the screen and for saving, and another one for turning. The thread sanitizer judges.
void twoThreads()
{
    Sound s;
    CHECK(s.component->setActive(true) == kResultOk);
    std::atomic<bool> go{true};
    std::atomic<int> looks{0};
    std::thread screen([&] {
        while (go) {
            for (ParamID id = 0; id < kCount; ++id) {
                String128 text{};
                ParameterInfo info{};
                CHECK(s.controller->getParamStringByValue(id, 0.5, text) == kResultOk);
                CHECK(s.controller->getParameterInfo(static_cast<int32>(id), info) == kResultOk && info.title[0] != 0);
                s.controller->getParamNormalized(id);
            }
            CHECK(s.save().size() > 12 + kCount * 12);
            ++looks;
        }
    });
    const std::vector<uint8_t> state = s.save();
    for (int i = 0; i < 300 || looks < 20; ++i) {
        s.turn(kPreset, position(i % 7));
        s.process();
        if (i % 50 == 0)
            s.load(state);
    }
    go = false;
    screen.join();
}

/// Within restartComponent the host may ask from another thread, and wait for the answer.
void calledBackElsewhere()
{
    Sound s;
    int asked = 0;
    s.inRestart = [&] {
        ++asked;
        std::thread([&] {
            String128 text{};
            CHECK(s.controller->getParamStringByValue(kPreset, position(2), text) == kResultOk);
            s.controller->setParamNormalized(kKnob, 0.25);
            s.save();
        }).join();
    };
    s.controller->setParamNormalized(kPreset, position(2));
    CHECK(asked == 1 && s.controller->getParamNormalized(kKnob) == 0.25);
    s.load(s.save());
    s.inRestart = nullptr;
}

/// No memory for a moment: Maschine's code must not see the exception, and all works again afterwards.
void withoutMemory()
{
    const auto refuses = [](const std::function<tresult()> &call) {
        tresult result = kResultOk;
        bool thrown = false;
        noMemory = true;
        try {
            result = call();
        } catch (...) {
            thrown = true;
        }
        noMemory = false;
        CHECK(!thrown);
        return !thrown && result != kResultOk;
    };
    Sound s;
    const std::vector<uint8_t> state = s.save();
    std::vector<uint8_t> copy = state;
    MemoryStream stream(copy.data(), static_cast<TSize>(copy.size()));
    CHECK(refuses([&] { return s.component->setState(&stream); }));
    CHECK(refuses([&] { return s.component->getState(&stream); }));
    CHECK(refuses([&] { return s.controller->setParamNormalized(kPreset, position(3)); }));
    String128 text{};
    CHECK(refuses([&] { return s.controller->getParamStringByValue(kPreset, position(1), text); }));
    refuses([&] { return s.controller->getParamNormalized(kKnob) == 0.0 ? kResultFalse : kResultOk; });
    refuses([&] { return s.component->setActive(true); });
    s.component->setActive(false);
    PClassInfo info{};
    IPluginFactory *factory = GetPluginFactory();
    factory->getClassInfo(0, &info);
    IComponent *none = nullptr;
    CHECK(refuses([&] { return factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void **>(&none)); }));
    CHECK(!none);

    CHECK(s.component->setActive(true) == kResultOk);
    s.load(state);
    s.controller->setParamNormalized(kPreset, position(1));
    s.controller->setParamNormalized(kPreset, position(3));
    CHECK(s.controller->getParamStringByValue(kPreset, position(3), text) == kResultOk && text[0] == 'S');  // Syntakt
    CHECK(s.save().size() > 12 + kCount * 12);
}

/// How Maschine uses its threads is not documented: the log shows it.
void tellsThreads(const LogFolder &logs)
{
    const int before = logs.count("host calls setState on thread ");
    Sound s;
    s.load(s.save());
    CHECK(s.component->setActive(true) == kResultOk);
    const std::string here = std::to_string(gettid());
    CHECK(logs.waitFor("host calls setState on thread " + here + "\n", before + 1));
    CHECK(logs.count("host calls initialize on thread " + here + "\n") > 0);
    CHECK(logs.count("host calls setActive on thread " + here + "\n") > 0);
    s.load(s.save());
    std::string there;
    std::thread([&] {
        there = std::to_string(gettid());
        s.load(s.save());
        s.process();
    }).join();
    CHECK(logs.waitFor("host calls setState now on thread " + there + "\n", 1));
    s.save();
    CHECK(logs.waitFor("host calls process on thread " + there + "\n", 1));
    CHECK(logs.count("host calls setState on thread ") == before + 1);  // not for every call
    for (int i = 0; i < 100; ++i)
        std::thread([&] { s.controller->getParamNormalized(kKnob); }).join();
    CHECK(logs.waitFor("; further changes are not told\n", 1));
}

} // namespace

/// The Bank knob shows letters, as the synths do, up to the preset's last bank.
void bankLetters()
{
    namespace tp = touchingpads;
    const auto bankText = [](const char *bank, int step) {
        std::string error;
        const std::optional<tp::Preset> preset = tp::parsePreset(std::string("name = X\nbank = ") + bank + "\n", error);
        CHECK(preset.has_value());
        return preset ? tp::knobTextOf(tp::kBank, tp::normalizedOf(step, 15), *preset) : std::string("?");
    };
    CHECK(bankText("none", 0) == "-" && bankText("none", 15) == "-");
    CHECK(bankText("direct 8", 0) == "A" && bankText("direct 8", 7) == "H" && bankText("direct 8", 15) == "H");
    CHECK(bankText("cc32 4", 1) == "B" && bankText("cc32 4", 3) == "D" && bankText("cc32 4", 9) == "D");
    CHECK(bankText("cc32 16", 15) == "P" && bankText("direct 1", 15) == "A");
    CHECK(tp::specOf(tp::kBank).steps + 1 == 16);  // the knob reaches all 16 banks
}

int main()
{
    bankLetters();
    const LogFolder logs;
    logs.use();
    onlyWhatIsAsked();
    tellsThreads(logs);
    twoThreads();
    calledBackElsewhere();
    withoutMemory();
    printf("pluginmidi_test: %d failed\n", checkFailures);
    return checkExit();
}
