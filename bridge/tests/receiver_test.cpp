// The Bridge Receiver, loaded from the built plug-in as a host does (NI's sdk_hosting, as touchingpads' plugin_test).
// Segments are written by the test itself in a private folder (BRIDGE_SHM_DIR), never in /dev/shm.
//
// One host for the whole run: one clock segment, one continuousTimeSamples that every instance shares, the plug-in
// loaded once (its ClockShare is one per process, like Maschine's).
#include "plugin/ReceiverParams.h"
#include "shm/ClockShare.h"
#include "shm/Segment.h"
#include "tests/Check.h"
#include "tests/ShmTest.h"

#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <functional>
#include <initializer_list>
#include <cstddef>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <string>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace bridge;
using namespace bridge::receiver;

namespace {

constexpr int kBlock = 128;
constexpr double kRate = 48000;
constexpr uint64_t kMs = 1000000;

IPluginFactory* factory = nullptr;
void* gLib = nullptr;            // the loaded Bridge.so
void* load(const char* path);
void unload(void* lib);
TempDir* shm = nullptr;          // the run's BRIDGE_SHM_DIR, with the clock segment
int64_t hostTime = 0;            // continuousTimeSamples of the next block; the same for every instance

HostApplication& host() {
    static HostApplication application;   // not global: it needs IDs of the SDK that might not be set up yet
    return application;
}

// Frame f of pattern p, channel c: exact in float, never 0, f readable from it (mod 1024).
float pattern(int p, FrameIndex f, int c) { return float(p + 1) + float(f % 1024 + 1) / 2048.0f + float(c) * 0.25f; }

bool near(float a, float b) { return std::fabs(a - b) <= 1e-5f * std::max(1.0f, std::fabs(b)); }

struct Out {
    std::array<float, kBlock> l{}, r{};
    explicit Out(float fill = 9.0f) { l.fill(fill); r.fill(fill); }
    bool silent(int from = 0) const {
        for (int i = from; i < kBlock; ++i) if (l[size_t(i)] != 0.0f || r[size_t(i)] != 0.0f) return false;
        return true;
    }
    // Both channels as pattern p from frame f on (frames [from, kBlock)), times gain; mono: the mean of both.
    bool is(int p, FrameIndex f, int from = 0, float gain = 1.0f, bool monoSource = false, bool mono = false) const {
        for (int i = from; i < kBlock; ++i) {
            float a = pattern(p, f + i, 0), b = monoSource ? a : pattern(p, f + i, 1);
            if (mono) a = b = (a + b) * 0.5f;
            if (!near(l[size_t(i)], a * gain) || !near(r[size_t(i)], b * gain)) return false;
        }
        return true;
    }
};

struct Instance {
    IComponent* component = nullptr;
    IEditController* controller = nullptr;
    IAudioProcessor* processor = nullptr;
    bool active = false;
    Instance() = default;
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;
    ~Instance() {
        if (active) component->setActive(false);
        if (processor) processor->release();
        if (controller) controller->release();
        if (component) { component->terminate(); component->release(); }
    }
};

bool make(Instance& i) {
    PClassInfo info{};
    factory->getClassInfo(0, &info);
    if (factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void**>(&i.component)) != kResultOk)
        return false;
    if (i.component->initialize(&host()) != kResultOk) return false;
    if (i.component->queryInterface(IEditController::iid, reinterpret_cast<void**>(&i.controller)) != kResultOk ||
        i.component->queryInterface(IAudioProcessor::iid, reinterpret_cast<void**>(&i.processor)) != kResultOk)
        return false;
    SpeakerArrangement stereo = SpeakerArr::kStereo;
    if (i.processor->setBusArrangements(nullptr, 0, &stereo, 1) != kResultTrue) return false;
    i.component->activateBus(kAudio, kOutput, 0, true);
    ProcessSetup setup{kRealtime, kSample32, kBlock, kRate};
    return i.processor->setupProcessing(setup) == kResultOk;
}

void activate(Instance& i, bool on = true) {
    CHECK(i.component->setActive(on) == kResultOk);
    i.processor->setProcessing(on);
    i.active = on;
}

// A host's parameter changes for one block (automation, MCP's set_parameter): one point per parameter, at offset 0.
class Changes : public IParameterChanges {
public:
    class Queue : public IParamValueQueue {
    public:
        Queue(ParamID id, ParamValue v) : id_(id), v_(v) {}
        ParamID PLUGIN_API getParameterId() override { return id_; }
        int32 PLUGIN_API getPointCount() override { return 1; }
        tresult PLUGIN_API getPoint(int32 index, int32& offset, ParamValue& value) override {
            if (index != 0) return kResultFalse;
            offset = 0;
            value = v_;
            return kResultOk;
        }
        tresult PLUGIN_API addPoint(int32, ParamValue, int32&) override { return kResultFalse; }
        tresult PLUGIN_API queryInterface(const TUID, void**) override { return kNoInterface; }
        uint32 PLUGIN_API addRef() override { return 1; }
        uint32 PLUGIN_API release() override { return 1; }
    private:
        ParamID id_;
        ParamValue v_;
    };
    Changes(std::initializer_list<std::pair<ParamID, ParamValue>> points) {
        for (const auto& [id, v] : points) queues_.emplace_back(id, v);
    }
    int32 PLUGIN_API getParameterCount() override { return int32(queues_.size()); }
    IParamValueQueue* PLUGIN_API getParameterData(int32 index) override {
        return index >= 0 && size_t(index) < queues_.size() ? &queues_[size_t(index)] : nullptr;
    }
    IParamValueQueue* PLUGIN_API addParameterData(const ParamID&, int32&) override { return nullptr; }
    tresult PLUGIN_API queryInterface(const TUID, void**) override { return kNoInterface; }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
private:
    std::vector<Queue> queues_;
};

// One block of this instance at continuousTimeSamples `time` (the host's next block if -2), with the host's
// parameter changes if any.
void run(Instance& i, Out& out, int64_t time = -2, IParameterChanges* changes = nullptr) {
    ProcessContext context{};
    context.sampleRate = kRate;
    context.state = ProcessContext::kContTimeValid;
    context.continousTimeSamples = time == -2 ? hostTime : time;
    if (time == -2) hostTime += kBlock;
    float* channels[] = {out.l.data(), out.r.data()};
    AudioBusBuffers bus;
    bus.numChannels = 2;
    bus.channelBuffers32 = channels;
    ProcessData data;
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numSamples = kBlock;
    data.numOutputs = 1;
    data.outputs = &bus;
    data.processContext = &context;
    data.inputParameterChanges = changes;
    CHECK(i.processor->process(data) == kResultOk);
}

std::string ascii(const char16* text) {
    std::string s;
    for (; *text; ++text) s += char(*text);
    return s;
}

std::string textOf(IEditController* c, ParamID id, double value) {
    String128 text{};
    CHECK(c->getParamStringByValue(id, value, text) == kResultOk);
    return ascii(text);
}
std::string textOf(Instance& i, ParamID id) { return textOf(i.controller, id, i.controller->getParamNormalized(id)); }
std::string status(Instance& i) { return textOf(i.controller, kStatus, 0.0); }

bool waitFor(const std::function<bool()>& done, int ms = 3000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!done()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

// A running device segment in the run's folder, its heartbeat kept fresh by a thread until it goes.
struct Device {
    std::unique_ptr<Segment> seg;
    std::atomic<bool> stop{false};
    std::thread beat;
    explicit Device(const SegmentLayout& layout, int delay = 280) {
        std::string why;
        seg = Segment::create(layout, why, shm->path);
        if (!seg) { printf("  create failed: %s\n", why.c_str()); std::abort(); }
        seg->header().delay_frames.store(delay);
        seg->header().state.store(2);
        seg->beat(nowNs());
        beat = std::thread([this] {
            while (!stop.load()) { seg->beat(nowNs()); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
        });
    }
    ~Device() { stop.store(true); beat.join(); }
    // Pattern p into source s (its channels) for frames [at, at + count).
    void write(int s, int p, FrameIndex at, int count) {
        const int ch = seg->header().sources[s].channels;
        std::vector<float> v(size_t(count) * size_t(ch));
        for (int i = 0; i < count; ++i)
            for (int c = 0; c < ch; ++c) v[size_t(i) * size_t(ch) + size_t(c)] = pattern(p, at + i, c);
        for (int done = 0; done < count; done += 1024)
            seg->source(s).write(at + done, v.data() + size_t(done) * size_t(ch), std::min(1024, count - done));
    }
};

SegmentLayout layout(const std::string& serial, std::vector<SourceInfo> sources, uint32_t ring = 48000) {
    SegmentLayout l;
    l.rate = kRate;
    l.device_name = "Test Box";
    l.serial = serial;
    l.sources = std::move(sources);
    l.ring_frames = ring;
    return l;
}
SegmentLayout threeSources(const std::string& serial) {
    return layout(serial, {sourceInfo("Main", 2), sourceInfo("Track 1", 1), sourceInfo("Track 2", 2)});
}

// The clock as the run's plug-ins publish it.
bool published(ClockReading& r) {
    static ClockReader reader;
    static bool open = false;
    std::string why;
    if (!open) open = reader.open(shm->path, why);
    return open && reader.read(r);
}

// Processes blocks of `i` until the plug-ins publish this process's clock; returns the frame of the NEXT block
// (-1 if nothing came).
FrameIndex nextFrame(Instance& i) {
    ClockReading before{};
    published(before);
    for (int b = 0; b < 1000; ++b) {
        Out out;
        const int64_t time = hostTime;
        run(i, out);
        ClockReading r{};
        if (published(r) && r.seq != before.seq && r.pid == uint32_t(getpid()) && r.block_frames == kBlock &&
            r.now_ns >= nowNs() - 50 * kMs) {
            (void)time;
            return r.frame + kBlock;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    return -1;
}

void setEnv(const std::string& shmDir, const std::string& installDir) {
    setenv("BRIDGE_SHM_DIR", shmDir.c_str(), 1);
    setenv("BRIDGE_DIR", installDir.c_str(), 1);
}

// --- the tests -----------------------------------------------------------------------------------------------

void namesAndParameters() {
    PFactoryInfo f{};
    CHECK(factory->getFactoryInfo(&f) == kResultOk && !strcmp(f.vendor, "Maschine Lab"));
    PClassInfo info{};
    CHECK(factory->getClassInfo(0, &info) == kResultOk && !strcmp(info.name, "Bridge Receiver"));
    Instance a;
    CHECK(make(a));
    CHECK(a.controller->getParameterCount() == kNumParams);
    const char* titles[] = {"Device", "Source", "Mono", "Gain", "Offset", "Report latency", "Status"};
    for (int32 p = 0; p < int32(kNumParams); ++p) {
        ParameterInfo pi{};
        CHECK(a.controller->getParameterInfo(p, pi) == kResultOk && pi.id == ParamID(p) && ascii(pi.title) == titles[p]);
        // Task 13: Maschine shows only kCanAutomate parameters, and hides read-only ones: every knob, Status too.
        CHECK((pi.flags & ParameterInfo::kCanAutomate) != 0 && (pi.flags & ParameterInfo::kIsReadOnly) == 0);
    }
    CHECK(textOf(a.controller, kGain, kDefaultGain) == "0.0 dB" && textOf(a.controller, kGain, 0.0) == "-inf dB");
    CHECK(textOf(a.controller, kGain, 1.0) == "12.0 dB");
    CHECK(textOf(a.controller, kOffset, kDefaultOffset) == "0.0 ms");
    CHECK(textOf(a.controller, kOffset, offsetNormalizedOf(480)) == "10.0 ms");
    // The stored range: -4000 .. +2000 frames (a device's delay may be that long); -delay applies at use.
    CHECK(offsetFramesOf(0.0) == -4000 && offsetFramesOf(1.0) == 2000 && offsetFramesOf(kDefaultOffset) == 0);
    CHECK(textOf(a.controller, kOffset, 0.0) == "-83.3 ms");   // no delay known yet: not clamped
    CHECK(textOf(a.controller, kMono, 0.0) == "Stereo" && textOf(a.controller, kMono, 1.0) == "Mono");
    CHECK(textOf(a.controller, kReport, 0.0) == "Off" && textOf(a.controller, kReport, 1.0) == "On");
    CHECK(a.controller->getParamNormalized(kReport) == 0.0);   // off by default
    CHECK(a.processor->getLatencySamples() == 0);
}

void silentWithoutBridge() {
    TempDir empty;
    for (bool installed : {false, true}) {
        setEnv(empty.path, installed ? empty.path : empty.path + "/not-installed");
        Instance a;
        CHECK(make(a));
        activate(a);
        bool silent = true;
        for (int b = 0; b < 20; ++b) {
            Out out(1.0f);
            run(a, out);
            silent = silent && out.silent();
        }
        CHECK(silent);
        CHECK(status(a) == (installed ? "bridge not running" : "not installed"));
        CHECK(textOf(a, kDevice) == "-" && textOf(a, kSource) == "-");
        CHECK(a.processor->getLatencySamples() == 0);
    }
    setEnv(shm->path, shm->path);
}

void readsSourceIntoOutput() {
    Device dev(threeSources("RD"));
    Instance a;
    CHECK(make(a));
    CHECK(textOf(a, kDevice) == "Test Box");
    CHECK(waitFor([&] { return status(a) == "Ok"; }));
    CHECK(waitFor([&] { return textOf(a.controller, kSource, normalizedOf(2, kSourceSteps)) == "Track 2"; }));
    CHECK(textOf(a, kSource) == "Main" && textOf(a.controller, kSource, normalizedOf(3, kSourceSteps)) == "-");
    a.controller->setParamNormalized(kSource, normalizedOf(2, kSourceSteps));
    CHECK(textOf(a, kSource) == "Track 2");
    activate(a);
    FrameIndex f = nextFrame(a);
    CHECK(f >= 0);
    if (f < 0) return;
    dev.write(2, 2, f, 30000);
    dev.write(1, 1, f, 30000);

    Out out;
    run(a, out);   // fades in over 64 frames
    CHECK(out.l[0] == 0.0f && out.r[0] == 0.0f && out.is(2, f, 64));
    for (int i = 1; i < 64; ++i) CHECK(std::fabs(out.l[size_t(i)]) < pattern(2, f + i, 0));
    f += kBlock;
    bool same = true;
    for (int b = 0; b < 10; ++b, f += kBlock) { run(a, out); same = same && out.is(2, f); }
    CHECK(same);

    // A mono source plays on both channels; Mono makes one channel of a stereo source.
    a.controller->setParamNormalized(kSource, normalizedOf(1, kSourceSteps));
    run(a, out);
    CHECK(out.is(1, f, 64, 1.0f, true));
    f += kBlock;
    a.controller->setParamNormalized(kSource, normalizedOf(2, kSourceSteps));
    a.controller->setParamNormalized(kMono, 1.0);
    run(a, out);
    CHECK(out.is(2, f, 64, 1.0f, false, true));
    f += kBlock;
    a.controller->setParamNormalized(kMono, 0.0);

    // Gain ramps to the new value over one block; -inf is silence.
    a.controller->setParamNormalized(kGain, gainNormalizedOf(0.5));
    run(a, out);
    f += kBlock;
    run(a, out);
    CHECK(out.is(2, f, 0, 0.5f));
    f += kBlock;
    a.controller->setParamNormalized(kGain, 0.0);
    run(a, out);
    f += kBlock;
    run(a, out);
    CHECK(out.silent());
    f += kBlock;
    a.controller->setParamNormalized(kGain, kDefaultGain);

    // The same knobs as automation, through process().
    // Offset: +480 frames reads 10 ms earlier frames; below -delay it stops at -delay.
    a.controller->setParamNormalized(kOffset, offsetNormalizedOf(480));
    run(a, out);
    f += kBlock;
    run(a, out);
    CHECK(out.is(2, f - 480));
    f += kBlock;

    // Two instances in the same block read the same frames, however far apart in time they are called.
    Instance b;
    CHECK(make(b));
    CHECK(waitFor([&] { return status(b) == "Ok"; }));
    b.controller->setParamNormalized(kSource, normalizedOf(2, kSourceSteps));
    b.controller->setParamNormalized(kOffset, offsetNormalizedOf(480));
    activate(b);
    bool aligned = true;
    for (int k = 0; k < 20; ++k, f += kBlock) {
        Out x, y;
        const int64_t time = hostTime;
        hostTime += kBlock;
        run(a, x, time);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        run(b, y, time);
        if (k > 0) aligned = aligned && x.is(2, f - 480) && y.is(2, f - 480);
    }
    CHECK(aligned);
    activate(b, false);
}

void stateRestoresBySourceName() {
    std::vector<uint8_t> saved;
    {
        Device dev(threeSources("RE"));
        Instance a;
        CHECK(make(a));
        CHECK(waitFor([&] { return textOf(a.controller, kSource, normalizedOf(2, kSourceSteps)) == "Track 2"; }));
        a.controller->setParamNormalized(kSource, normalizedOf(2, kSourceSteps));
        a.controller->setParamNormalized(kMono, 1.0);
        a.controller->setParamNormalized(kGain, gainNormalizedOf(0.5));
        a.controller->setParamNormalized(kOffset, offsetNormalizedOf(-100));
        a.controller->setParamNormalized(kReport, 1.0);
        MemoryStream stream;
        CHECK(a.component->getState(&stream) == kResultOk);
        saved.assign(reinterpret_cast<const uint8_t*>(stream.getData()),
                     reinterpret_cast<const uint8_t*>(stream.getData()) + stream.getSize());
        SavedState s;
        CHECK(decodeState(saved, s) && s.serial == "RE" && s.source == "Track 2" && s.mono && s.report);
        CHECK(saved.size() >= 4 && !memcmp(saved.data(), "BRCV", 4));
    }
    // The same device, its sources in another order: the state finds "Track 2" by its name.
    Device dev(layout("RE", {sourceInfo("Track 2", 2), sourceInfo("Main", 2), sourceInfo("Track 1", 1)}));
    Instance b;
    CHECK(make(b));
    MemoryStream in(saved.data(), TSize(saved.size()));
    CHECK(b.component->setState(&in) == kResultOk);
    CHECK(textOf(b, kDevice) == "Test Box");
    CHECK(waitFor([&] { return textOf(b, kSource) == "Track 2"; }));
    CHECK(b.controller->getParamNormalized(kSource) == normalizedOf(0, kSourceSteps));
    CHECK(b.controller->getParamNormalized(kMono) == 1.0 && b.controller->getParamNormalized(kReport) == 1.0);
    CHECK(b.controller->getParamNormalized(kGain) == gainNormalizedOf(0.5));
    CHECK(b.controller->getParamNormalized(kOffset) == offsetNormalizedOf(-100));
    activate(b);
    FrameIndex f = nextFrame(b);
    CHECK(f >= 0);
    if (f < 0) return;
    dev.write(0, 2, f - 1000, 30000);   // Track 2's pattern, now in source 0
    Out out;
    run(b, out);
    run(b, out);
    CHECK(out.is(2, f + kBlock + 100, 0, 0.5f, false, true));
    // Maschine repeats a project's knob values right after loading it (TouchingPads saw it on the device): here the
    // old places of Source and Device, which name other things now. Within 2 s they are the host's repeat, not a turn.
    b.controller->setParamNormalized(kSource, normalizedOf(2, kSourceSteps));
    b.controller->setParamNormalized(kDevice, normalizedOf(3, kDeviceSteps));
    CHECK(textOf(b, kSource) == "Track 2" && b.controller->getParamNormalized(kSource) == normalizedOf(0, kSourceSteps));
    CHECK(textOf(b, kDevice) == "Test Box" && b.controller->getParamNormalized(kDevice) == 0.0);
    run(b, out);
    CHECK(out.is(2, f + 2 * kBlock + 100, 0, 0.5f, false, true));
    f += kBlock;
    // Saved again: the same bytes.
    MemoryStream again;
    CHECK(b.component->getState(&again) == kResultOk);
    CHECK(std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(again.getData()),
                               reinterpret_cast<const uint8_t*>(again.getData()) + again.getSize()) == saved);

    // A device that is not there now keeps its place and is saved as it was; a bad state changes nothing.
    SavedState other;
    other.serial = "GONE";
    other.source = "Bass";
    std::vector<uint8_t> gone = encodeState(other);
    MemoryStream goneIn(gone.data(), TSize(gone.size()));
    CHECK(b.component->setState(&goneIn) == kResultOk);
    CHECK(textOf(b, kDevice) == "GONE");
    // bridged runs (the clock segment is there, Test Box beats): the device is only not plugged in.
    CHECK(waitFor([&] { return status(b) == "not connected"; }));
    MemoryStream goneOut;
    CHECK(b.component->getState(&goneOut) == kResultOk && size_t(goneOut.getSize()) == gone.size() &&
          !memcmp(goneOut.getData(), gone.data(), gone.size()));
    for (size_t n = 0; n < saved.size(); ++n) {
        MemoryStream cut(saved.data(), TSize(n));
        CHECK(b.component->setState(&cut) == kResultFalse);
    }
    std::vector<uint8_t> bad = saved;
    bad[0] = 'X';
    MemoryStream badIn(bad.data(), TSize(bad.size()));
    CHECK(b.component->setState(&badIn) == kResultFalse);
    CHECK(textOf(b, kDevice) == "GONE");
    // Later, a turn is a turn.
    std::this_thread::sleep_for(std::chrono::milliseconds(2100));
    b.controller->setParamNormalized(kDevice, 0.0);
    CHECK(textOf(b, kDevice) == "Test Box");
    CHECK(waitFor([&] { return status(b) == "Ok" && textOf(b, kSource) == "Track 2"; }));
}

class Handler : public IComponentHandler {
public:
    tresult PLUGIN_API beginEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API performEdit(ParamID, ParamValue) override { return kResultOk; }
    tresult PLUGIN_API endEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API restartComponent(int32 flags) override {
        if (flags & kParamValuesChanged) valueRestarts.fetch_add(1);
        if (flags & kLatencyChanged) {
            latencyRestarts.fetch_add(1);
            seen.store(processor ? processor->getLatencySamples() : 0);
            if (thread != std::this_thread::get_id()) wrongThread.store(true);
        }
        return kResultOk;
    }
    tresult PLUGIN_API queryInterface(const TUID, void**) override { return kNoInterface; }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    std::atomic<int> latencyRestarts{0}, valueRestarts{0};
    std::atomic<uint32> seen{0};
    std::atomic<bool> wrongThread{false};
    IAudioProcessor* processor = nullptr;
    std::thread::id thread = std::this_thread::get_id();   // the host's main thread
};

void reportsLatencyOnlyWhenSwitchedOn() {
    Device dev(threeSources("LAT"), 300);
    Instance a;
    CHECK(make(a));
    Handler h;
    h.processor = a.processor;
    a.controller->setComponentHandler(&h);
    activate(a);
    CHECK(waitFor([&] { return status(a) == "Ok"; }));
    CHECK(a.processor->getLatencySamples() == 0 && h.latencyRestarts == 0);   // off: nothing reported

    a.controller->setParamNormalized(kReport, 1.0);
    CHECK(h.latencyRestarts == 1 && h.seen == 300 && a.processor->getLatencySamples() == 300);
    a.controller->setParamNormalized(kOffset, offsetNormalizedOf(480));
    CHECK(h.latencyRestarts == 2 && a.processor->getLatencySamples() == 780);
    a.controller->setParamNormalized(kOffset, 0.0);   // -4000 frames: stops at -delay
    CHECK(h.latencyRestarts == 3 && a.processor->getLatencySamples() == 0);
    CHECK(textOf(a, kOffset) == "-6.2 ms");   // -300 frames at 48 kHz, rounded to even
    a.controller->setParamNormalized(kOffset, kDefaultOffset);
    CHECK(h.latencyRestarts == 4 && a.processor->getLatencySamples() == 300);
    a.controller->setParamNormalized(kOffset, kDefaultOffset);   // no change, no call
    CHECK(h.latencyRestarts == 4);

    // A new stream with another fixed delay: told on the host's main thread, at its next setParamNormalized,
    // setState or setActive; never from getParamStringByValue (a host may call it from any thread, display ones too).
    dev.seg->header().delay_frames.store(400);
    CHECK(waitFor([&] { return a.processor->getLatencySamples() == 400; }));
    for (int k = 0; k < 20; ++k) { status(a); textOf(a, kOffset); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    CHECK(h.latencyRestarts == 4);
    a.controller->setParamNormalized(kGain, a.controller->getParamNormalized(kGain));
    CHECK(h.latencyRestarts == 5 && h.seen == 400);

    a.controller->setParamNormalized(kReport, 0.0);
    CHECK(h.latencyRestarts == 6 && a.processor->getLatencySamples() == 0);
    dev.seg->header().delay_frames.store(500);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    a.controller->setParamNormalized(kGain, a.controller->getParamNormalized(kGain));
    CHECK(h.latencyRestarts == 6 && a.processor->getLatencySamples() == 0);

    // Seen by the worker, told at setActive.
    a.controller->setParamNormalized(kReport, 1.0);
    CHECK(h.latencyRestarts == 7 && h.seen == 500);
    dev.seg->header().delay_frames.store(600);
    CHECK(waitFor([&] { return a.processor->getLatencySamples() == 600; }));
    CHECK(h.latencyRestarts == 7);
    activate(a, false);   // never on deactivate
    CHECK(h.latencyRestarts == 7);
    activate(a);
    CHECK(h.latencyRestarts == 8 && h.seen == 600);
    CHECK(!h.wrongThread);
    a.controller->setComponentHandler(nullptr);
}

// Runs `body` in a child process that the kernel kills (SIGSYS) at its first system call other than read, write,
// exit, exit_group and rt_sigreturn: seccomp strict mode's list, as a filter, plus exit_group. Not strict mode
// itself: on x86 it also turns the TSC off for the task (TIF_NOTSC), so clock_gettime through the vDSO, which reads
// the TSC, takes a general protection fault there although it makes no system call. The clock_gettime SYSTEM CALL is
// not allowed either: a vDSO that fell back to it would be caught. The filter is the calling thread's only (no
// TSYNC): a sanitizer's own thread in the child is not what is checked, and exit_group ends it with the child. The
// body's result goes back through a pipe.
enum class Strict { Passed, Failed, Killed, Error };
Strict strictly(const std::function<bool()>& body) {
    int fds[2];
    if (pipe(fds) != 0) return Strict::Error;
    fflush(stdout);
    const pid_t child = fork();
    if (child == 0) {
        close(fds[0]);
        sock_filter filter[] = {
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_read, 4, 0),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_write, 3, 0),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_exit, 2, 0),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_exit_group, 1, 0),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_rt_sigreturn, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        };
        sock_fprog program{uint16_t(sizeof filter / sizeof filter[0]), filter};
        if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) != 0)
            syscall(SYS_exit_group, 3);
        const char ok = body() ? 1 : 0;
        if (write(fds[1], &ok, 1) != 1) syscall(SYS_exit_group, 4);
        syscall(SYS_exit_group, 0);   // no atexit handlers, no sanitizer report: they would make system calls
    }
    close(fds[1]);
    char ok = 0;
    const bool got = read(fds[0], &ok, 1) == 1;
    close(fds[0]);
    int st = 0;
    waitpid(child, &st, 0);
    if (WIFSIGNALED(st) && WTERMSIG(st) == SIGSYS) return Strict::Killed;
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || !got) return Strict::Error;
    return ok ? Strict::Passed : Strict::Failed;
}

void processDoesNoSyscall() {
    // First the method itself: a system call is fatal, clock_gettime through the vDSO is not.
    CHECK(strictly([] { return true; }) == Strict::Passed);
    CHECK(strictly([] { syscall(SYS_getpid); return true; }) == Strict::Killed);
    CHECK(strictly([] { timespec t; return syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &t) == 0; }) == Strict::Killed);
    const Strict vdso = strictly([] { timespec t; return clock_gettime(CLOCK_MONOTONIC, &t) == 0; });
    CHECK(vdso == Strict::Passed);
    if (vdso != Strict::Passed) { printf("  clock_gettime is no vDSO call here: process() cannot be checked\n"); return; }

    Device dev(threeSources("SYS"));
    Instance a;
    CHECK(make(a));
    CHECK(waitFor([&] { return status(a) == "Ok"; }));
    a.controller->setParamNormalized(kSource, normalizedOf(2, kSourceSteps));
    a.controller->setParamNormalized(kGain, gainNormalizedOf(0.5));
    activate(a);
    const FrameIndex f = nextFrame(a);
    CHECK(f >= 0);
    if (f < 0) return;
    dev.write(2, 2, f, 30000);
    for (int b = 0; b < 3; ++b) { Out out; run(a, out); }   // the gain has arrived
    const Strict r = strictly([&] {
        bool ok = true;
        for (int b = 0; b < 100; ++b) {
            Out out;
            run(a, out);
            ok = ok && out.is(2, f + (b + 3) * kBlock, 0, 0.5f);
        }
        return ok;
    });
    CHECK(r == Strict::Passed);
    if (r == Strict::Killed) printf("  process() made a system call\n");
    hostTime += 100 * kBlock;   // what the child processed
}

// Task 13: every knob can be automated (Maschine shows only kCanAutomate parameters), so Device and Source changes
// also come through process(), from the host's automation or MCP's set_parameter. process() only stores them (no
// system call, checked under seccomp while the knobs jump around); the worker acts on them as on a turn. Status only
// shows a text: a value the host sets is not taken (setParamNormalized: put back and the host told to read it again;
// process(): ignored).
void automatedKnobsActThroughProcess() {
    SegmentLayout other = threeSources("AU2");
    other.device_name = "Other Box";
    Device one(threeSources("AU1")), two(other);
    Instance a;
    CHECK(make(a));
    Handler h;
    h.processor = a.processor;
    a.controller->setComponentHandler(&h);
    CHECK(waitFor([&] { return status(a) == "Ok" && textOf(a, kDevice) == "Test Box"; }));
    int pos2 = -1;
    CHECK(waitFor([&] {
        for (int p = 0; p < kMaxDevices; ++p)
            if (textOf(a.controller, kDevice, normalizedOf(p, kDeviceSteps)) == "Other Box") pos2 = p;
        return pos2 >= 0;
    }));
    if (pos2 < 0) { a.controller->setComponentHandler(nullptr); return; }
    activate(a);
    FrameIndex f = nextFrame(a);
    CHECK(f >= 0);
    if (f < 0) { a.controller->setComponentHandler(nullptr); return; }
    one.write(2, 2, f, 48000);
    two.write(2, 5, f, 48000);
    // Plays whole blocks of pattern p within 3 s.
    const auto plays = [&](int p) {
        return waitFor([&] {
            Out o;
            run(a, o);
            const bool ok = o.is(p, f);
            f += kBlock;
            return ok;
        });
    };

    Changes source{{kSource, normalizedOf(2, kSourceSteps)}};
    Out out;
    run(a, out, -2, &source);
    f += kBlock;
    CHECK(textOf(a, kSource) == "Track 2");
    CHECK(plays(2));

    // Another device: attached by the worker, the source found by name there.
    Changes device{{kDevice, normalizedOf(pos2, kDeviceSteps)}};
    run(a, out, -2, &device);
    f += kBlock;
    CHECK(waitFor([&] { return textOf(a, kDevice) == "Other Box" && status(a) == "Ok"; }));
    CHECK(plays(5));
    CHECK(textOf(a, kSource) == "Track 2");

    // Status: the host's values are not taken.
    const int told = h.valueRestarts.load();
    CHECK(a.controller->setParamNormalized(kStatus, 0.7) == kResultTrue);
    CHECK(a.controller->getParamNormalized(kStatus) == 0.0 && h.valueRestarts.load() == told + 1);
    CHECK(status(a) == "Ok" && textOf(a, kStatus) == "Ok");
    a.controller->setParamNormalized(kStatus, 0.0);   // the host reading it again and setting what it read
    CHECK(h.valueRestarts.load() == told + 1);
    Changes statusChange{{kStatus, 0.4}};
    run(a, out, -2, &statusChange);
    f += kBlock;
    CHECK(a.controller->getParamNormalized(kStatus) == 0.0);
    CHECK(plays(5));

    // process() with Device, Source and Status jumping every block makes no system call (the worker, not forked into
    // the child, would act on them).
    std::vector<std::unique_ptr<Changes>> jumps;
    for (int b = 0; b < 50; ++b)
        jumps.push_back(std::make_unique<Changes>(std::initializer_list<std::pair<ParamID, ParamValue>>{
            {kDevice, normalizedOf(b % 2 ? 0 : pos2, kDeviceSteps)},
            {kSource, normalizedOf(b % 3, kSourceSteps)},
            {kStatus, 0.25 * (b % 4)}}));
    const Strict r = strictly([&] {
        for (int b = 0; b < 50; ++b) {
            Out o;
            run(a, o, -2, jumps[size_t(b)].get());
        }
        return true;
    });
    const bool vdso = strictly([] { timespec t; return clock_gettime(CLOCK_MONOTONIC, &t) == 0; }) == Strict::Passed;
    CHECK(r == Strict::Passed || !vdso);   // without a vDSO clock_gettime nothing can be checked (processDoesNoSyscall)
    if (r == Strict::Killed) printf("  process() made a system call on parameter changes\n");
    hostTime += 50 * kBlock;   // what the child processed
    activate(a, false);
    a.controller->setComponentHandler(nullptr);
}

// Review Focus 2: bridged (here a writer process) killed while the Receiver plays. The data already in the ring
// lasts 0.5 s more, so only the stale heartbeat can stop it: silence from the first block after 200 ms, after the
// 64-frame fade; process() never waits.
void diesBridgeMidBlockStaysSilent() {
    Device dev(threeSources("DIE"));
    Instance a;
    CHECK(make(a));
    CHECK(waitFor([&] { return status(a) == "Ok"; }));
    a.controller->setParamNormalized(kSource, normalizedOf(2, kSourceSteps));
    activate(a);
    const FrameIndex f0 = nextFrame(a);
    CHECK(f0 >= 0);
    if (f0 < 0) return;
    // The writer: 48 frames and a heartbeat every millisecond, 0.5 s ahead of the reader. All memory prepared here,
    // so the child does not allocate.
    constexpr int kAhead = 24000, kTotal = 48000;
    std::vector<float> data(size_t(kTotal) * 2);
    for (int i = 0; i < kTotal; ++i)
        for (int c = 0; c < 2; ++c) data[size_t(i) * 2 + size_t(c)] = pattern(2, f0 + i, c);
    dev.write(2, 2, f0, kAhead);
    dev.stop.store(true);
    dev.beat.join();
    dev.beat = std::thread([] {});
    fflush(stdout);
    const pid_t writer = fork();
    if (writer == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        for (int at = kAhead; ; at += 48) {
            if (at + 48 <= kTotal) dev.seg->source(2).write(f0 + at, data.data() + size_t(at) * 2, 48);
            dev.seg->beat(nowNs());
            t.tv_nsec += 1000000;
            if (t.tv_nsec >= 1000000000) { t.tv_nsec -= 1000000000; ++t.tv_sec; }
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr);
        }
    }
    CHECK(writer > 0);
    if (writer <= 0) return;

    struct Seen { uint64_t before, after; bool pattern, silent; };
    std::vector<Seen> seen;
    seen.reserve(1000);
    uint64_t killedAt = 0;
    const uint64_t start = nowNs();
    FrameIndex f = f0;
    const uint64_t killAfter = 250 * kMs + uint64_t(rand() % 2000) * 1000;   // somewhere in a block
    for (int b = 0; b < 400; ++b, f += kBlock) {
        const uint64_t due = start + uint64_t(b) * kBlock * 1000000000ull / uint64_t(kRate);
        while (nowNs() < due) {
            if (!killedAt && nowNs() >= start + killAfter) { kill(writer, SIGKILL); killedAt = nowNs(); }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        Out out;
        const uint64_t before = nowNs();
        run(a, out);
        seen.push_back({before, nowNs(), out.is(2, f, b == 0 ? 64 : 0), out.silent()});
    }
    waitpid(writer, nullptr, 0);
    CHECK(killedAt > 0);
    uint64_t longest = 0;
    bool playedBefore = true, silentAfter = true, faded = false;
    for (size_t i = 0; i < seen.size(); ++i) {
        const Seen& s = seen[i];
        longest = std::max(longest, s.after - s.before);
        if (s.after < killedAt + 180 * kMs) playedBefore = playedBefore && s.pattern;
        if (s.before > killedAt + 201 * kMs) {
            const bool firstSilent = i > 0 && !seen[i - 1].silent && seen[i - 1].before <= killedAt + 201 * kMs;
            silentAfter = silentAfter && (s.silent || firstSilent);
        }
        faded = faded || (!s.pattern && !s.silent);
    }
    CHECK(playedBefore);
    CHECK(silentAfter);
    CHECK(seen.back().silent);
    CHECK(longest < 20 * kMs);
    CHECK(status(a) == "bridge not running");
    printf("diesBridgeMidBlockStaysSilent: longest process() %.2f ms; faded in a block: %s\n", double(longest) / 1e6,
           faded ? "yes" : "no");
}

// Ruling 32: a scanner (initialized, never activated) and an activated instance that has not processed never
// publish; the first activated processing instance does, alone; when it goes, the next one takes over.
void clockOnlyFromActivatedProcessingInstance() {
    ClockReading r0{};
    published(r0);
    Instance scan;
    CHECK(make(scan));
    Instance a;
    CHECK(make(a));
    activate(a);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    ClockReading r{};
    published(r);
    CHECK(r.seq == r0.seq);

    CHECK(nextFrame(a) >= 0);
    Instance b;
    CHECK(make(b));
    activate(b);
    // b is called first in each block, a 1 ms later: the samples carry a's time.
    bool fromA = true;
    for (int k = 0; k < 30; ++k) {
        Out x, y;
        const int64_t time = hostTime;
        hostTime += kBlock;
        run(b, y, time);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const uint64_t beforeA = nowNs();
        run(a, x, time);
        ClockReading s{};
        if (k > 2) fromA = fromA && published(s) && s.now_ns >= beforeA;
    }
    CHECK(fromA);
    activate(a, false);
    ClockReading last{};
    published(last);
    bool handedOver = false;
    for (int k = 0; k < 50 && !handedOver; ++k) {
        Out y;
        run(b, y);
        ClockReading s{};
        handedOver = published(s) && s.seq != last.seq && s.frame > last.frame;
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    CHECK(handedOver);
    activate(b, false);
    published(last);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    published(r);
    CHECK(r.seq == last.seq);
}

// The device's segment goes (bridged or its worker restarted) and a new one comes under the same name: the instance
// attaches again by itself and plays the new one.
void reattachesWhenSegmentComesBack() {
    auto dev = std::make_unique<Device>(threeSources("RE"));
    Instance a;
    CHECK(make(a));
    CHECK(waitFor([&] { return status(a) == "Ok"; }));
    activate(a);
    FrameIndex f = nextFrame(a);
    CHECK(f >= 0);
    if (f < 0) return;
    dev->write(0, 0, f, 30000);
    Out out;
    run(a, out);
    run(a, out);
    CHECK(out.is(0, f + kBlock));
    dev.reset();   // the writer is gone: no more beats, the file is removed
    CHECK(waitFor([&] { return status(a) != "Ok"; }));
    dev = std::make_unique<Device>(threeSources("RE"));
    int blocks = 0;
    const bool played = waitFor([&] {
        const FrameIndex g = nextFrame(a);
        if (g < 0) return false;
        dev->write(0, 3, g, 4096);
        Out o;
        run(a, o);
        ++blocks;
        return status(a) == "Ok" && o.is(3, g);
    }, 5000);
    CHECK(played);
    printf("reattachesWhenSegmentComesBack: playing again after %d tries\n", blocks);
}

// A project's device that is not plugged in at load while bridged serves another one ("not connected", no mapping):
// it plays as soon as its segment appears.
void missingDevicePlaysOncePluggedIn() {
    Device other(threeSources("AAA"));
    Instance a;
    CHECK(make(a));
    SavedState s;
    s.serial = "LATE";
    s.source = "Track 2";
    std::vector<uint8_t> bytes = encodeState(s);
    MemoryStream in(bytes.data(), TSize(bytes.size()));
    CHECK(a.component->setState(&in) == kResultOk);
    CHECK(textOf(a, kDevice) == "LATE");
    CHECK(waitFor([&] { return status(a) == "not connected"; }));
    activate(a);
    std::this_thread::sleep_for(std::chrono::milliseconds(700));   // more than one retry period
    Device late(threeSources("LATE"));
    int tries = 0;
    const bool played = waitFor([&] {
        const FrameIndex g = nextFrame(a);
        if (g < 0) return false;
        late.write(2, 4, g, 4096);
        Out o;
        run(a, o);
        ++tries;
        return status(a) == "Ok" && o.is(4, g);
    }, 5000);
    CHECK(played);
    printf("missingDevicePlaysOncePluggedIn: playing after %d tries\n", tries);
}

// A publisher that stays activated but is no longer processed (Maschine stops calling a Sound it keeps): once its
// lease has run out (10 ms, longer for long blocks), the next activated instance that processes takes the place.
// The counter is one for the process: no frame goes back, none is published twice.
void stalePublisherIsReplaced() {
    Instance a, b;
    CHECK(make(a) && make(b));
    activate(a);
    activate(b);
    CHECK(nextFrame(a) >= 0);   // a publishes
    for (int k = 0; k < 10; ++k) {
        Out x, y;
        const int64_t time = hostTime;
        hostTime += kBlock;
        run(a, x, time);
        run(b, y, time);
        std::this_thread::sleep_for(std::chrono::microseconds(2700));
    }
    ClockReading last{};
    CHECK(published(last));
    // a is not called any more, still activated.
    int stale = 0;
    bool takenOver = false, steady = true;
    ClockReading prev = last;
    for (int k = 0; k < 60; ++k) {
        Out y;
        run(b, y);
        ClockReading s{};
        CHECK(published(s));
        if (s.seq == last.seq) {
            ++stale;
        } else if (!takenOver) {
            takenOver = true;
            steady = steady && s.frame > last.frame;
        } else {
            steady = steady && s.seq == prev.seq + 2 && s.frame == prev.frame + kBlock;
        }
        prev = s;
        std::this_thread::sleep_for(std::chrono::microseconds(2700));
    }
    CHECK(takenOver);
    CHECK(steady);
    CHECK(stale >= 2 && stale < 15);   // not at once (a's lease), not late
    // a is called again: b keeps the place; one sample per block, still one block apart.
    for (int k = 0; k < 20; ++k) {
        Out x, y;
        const int64_t time = hostTime;
        hostTime += kBlock;
        run(a, x, time);
        const uint64_t beforeB = nowNs();
        run(b, y, time);
        ClockReading s{};
        CHECK(published(s));
        steady = steady && s.seq == prev.seq + 2 && s.frame == prev.frame + kBlock && s.now_ns >= beforeB;
        prev = s;
        std::this_thread::sleep_for(std::chrono::microseconds(2700));
    }
    CHECK(steady);
    printf("stalePublisherIsReplaced: taken over after %d blocks\n", stale);
}

// The host unloads Bridge.so and loads it again in the same process (-fno-gnu-unique lets it really go): the new
// copy's counter continues past the old one's, never from 0 again (bridged's rings only go forward).
void reloadKeepsCounting() {
    FrameIndex before = -1;
    {
        Instance a;
        CHECK(make(a));
        activate(a);
        before = nextFrame(a);
        CHECK(before >= 0);
    }
    unload(gLib);
    void* still = dlopen(BRIDGE_PLUGIN_SO, RTLD_NOW | RTLD_NOLOAD);
    CHECK(still == nullptr);   // really unloaded
    if (still) dlclose(still);
    gLib = load(BRIDGE_PLUGIN_SO);
    CHECK(gLib != nullptr);
    if (!gLib) return;
    Instance b;
    CHECK(make(b));
    activate(b);
    const FrameIndex after = nextFrame(b);
    CHECK(after > before);
    printf("reloadKeepsCounting: next frame %lld before the reload, %lld after\n", (long long)before,
           (long long)after);
}

// Last: once continuousTimeSamples has been seen not to advance block by block, the whole process counts blocks by
// time for good. A frozen continuousTimeSamples must not stop the counter.
void frozenContinuousTimeStillAdvances() {
    Instance a;
    CHECK(make(a));
    activate(a);
    CHECK(nextFrame(a) >= 0);
    std::vector<FrameIndex> frames;
    const int64_t frozen = hostTime;
    for (int k = 0; k < 40; ++k) {
        Out out;
        run(a, out, frozen);
        ClockReading s{};
        if (published(s)) frames.push_back(s.frame);
        std::this_thread::sleep_for(std::chrono::microseconds(2700));
    }
    int steps = 0, stalls = 0;
    for (size_t i = 1; i < frames.size(); ++i) {
        if (frames[i] == frames[i - 1] + kBlock) ++steps;
        else if (frames[i] == frames[i - 1]) ++stalls;
    }
    CHECK(steps >= 35 && stalls <= 2);
    printf("frozenContinuousTimeStillAdvances: %d steps of one block, %d stalls\n", steps, stalls);
}

void* load(const char* path) {
    void* lib = dlopen(path, RTLD_NOW);
    if (!lib) return nullptr;
    reinterpret_cast<bool (*)(void*)>(dlsym(lib, "ModuleEntry"))(lib);
    factory = reinterpret_cast<IPluginFactory* (*)()>(dlsym(lib, "GetPluginFactory"))();
    return lib;
}

void unload(void* lib) {
    factory->release();
    reinterpret_cast<bool (*)()>(dlsym(lib, "ModuleExit"))();
    dlclose(lib);
}

} // namespace

int main() {
    TempDir dir;
    shm = &dir;
    std::string why;
    if (!ClockShare::createSegment(dir.path, why)) { printf("clock segment: %s\n", why.c_str()); return 1; }
    setEnv(dir.path, dir.path);
    gLib = load(BRIDGE_PLUGIN_SO);
    if (!gLib) { printf("%s\n", dlerror()); return 2; }
    srand(unsigned(getpid()));
    namesAndParameters();
    silentWithoutBridge();
    readsSourceIntoOutput();
    stateRestoresBySourceName();
    reportsLatencyOnlyWhenSwitchedOn();
    processDoesNoSyscall();
    automatedKnobsActThroughProcess();
    diesBridgeMidBlockStaysSilent();
    clockOnlyFromActivatedProcessingInstance();
    reattachesWhenSegmentComesBack();
    missingDevicePlaysOncePluggedIn();
    stalePublisherIsReplaced();
    reloadKeepsCounting();
    frozenContinuousTimeStillAdvances();
    if (gLib) unload(gLib);
    printf("receiver_test: %d failed\n", checkFailures);
    return checkExit();
}
