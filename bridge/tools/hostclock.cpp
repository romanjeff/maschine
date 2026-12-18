// hostclock: a PC host for the Bridge Receiver that plays Maschine's part.
//
//   hostclock <Bridge.vst3> <seconds> <out.wav> [--rate 44100] [--device N] [--source N]
//
// Loads two Receivers from the bundle and calls each one's process() every 128 frames on its own thread, paced in
// real time (clock_nanosleep to absolute deadlines, SCHED_FIFO if permitted, else normal priority with a warning).
// Both instances get the same continuousTimeSamples per block, as Maschine's Sounds do, so they share the plug-ins'
// block clock; the first one to process publishes it to <BRIDGE_SHM_DIR or /dev/shm>/bridge-clock, so a running
// bridged follows this program exactly as it follows Maschine (no separate clock writer).
//
// --device / --source: the knobs' places (0 = the first; default 0). Writes a 4-channel 32-bit float WAV (instance A
// left, right, then B left, right) and prints the largest difference between the two instances' outputs, which
// should be 0 (Review Focus 4), and how many blocks were late.
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <string>
#include <thread>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

constexpr int kBlock = 128;
constexpr ParamID kDeviceId = 0, kSourceId = 1, kStatusId = 6;   // permanent IDs (plugin/ReceiverParams.h)
constexpr int kDeviceSteps = 15, kSourceSteps = 63;
constexpr int kFifoPriority = 70;   // below bridged's USB thread (80), like an audio worker

[[noreturn]] void fail(const std::string& message) {
    fprintf(stderr, "hostclock: %s\n", message.c_str());
    exit(1);
}

uint64_t nowNs() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_nsec);
}

std::string ascii(const TChar* text) {
    std::string s;
    for (; *text; ++text) s += *text < 128 ? char(*text) : '?';
    return s;
}

struct Receiver {
    IPtr<PlugProvider> provider;
    IPtr<IComponent> component;
    IPtr<IAudioProcessor> processor;
    IPtr<IEditController> controller;
    std::vector<float> left, right;   // the whole run, allocated before the thread starts
    int late = 0;                     // blocks whose deadline had passed by more than one block when called
    uint64_t longestNs = 0;           // the longest process() call

    std::string text(ParamID id) {
        String128 t{};
        controller->getParamStringByValue(id, controller->getParamNormalized(id), t);
        return ascii(t);
    }
};

void load(Receiver& r, VST3::Hosting::PluginFactory& factory, const VST3::Hosting::ClassInfo& info, double rate,
          int device, int source) {
    r.provider = owned(new PlugProvider(factory, info, true));
    if (!r.provider->initialize()) fail("the plug-in does not initialize");
    r.component = r.provider->getComponentPtr();
    r.controller = r.provider->getControllerPtr();
    r.processor = FUnknownPtr<IAudioProcessor>(r.component);
    if (!r.processor || !r.controller) fail("not an audio processor with a controller");
    r.controller->setParamNormalized(kDeviceId, double(device) / kDeviceSteps);
    r.controller->setParamNormalized(kSourceId, double(source) / kSourceSteps);
    SpeakerArrangement stereo = SpeakerArr::kStereo;
    if (r.processor->setBusArrangements(nullptr, 0, &stereo, 1) != kResultTrue) fail("no stereo output");
    r.component->activateBus(kAudio, kOutput, 0, true);
    ProcessSetup setup{kRealtime, kSample32, kBlock, rate};
    if (r.processor->setupProcessing(setup) != kResultOk) fail("setupProcessing failed");
    if (r.component->setActive(true) != kResultOk) fail("setActive failed");
    r.processor->setProcessing(true);
}

// SCHED_FIFO if this process may: 0; else pthread_setschedparam's error (it returns it, errno is not set) and normal
// priority.
int realtime() {
    sched_param p{};
    p.sched_priority = kFifoPriority;
    return pthread_setschedparam(pthread_self(), SCHED_FIFO, &p);
}

std::atomic<bool> warned{false};
std::atomic<int> ready{0};             // threads at their priority, waiting for the first deadline
std::atomic<uint64_t> firstDue{0};     // the first deadline, the same for both; set once both are ready

void play(Receiver& r, int blocks, double rate) {
    if (const int error = realtime(); error != 0 && !warned.exchange(true))
        fprintf(stderr, "hostclock: warning: no SCHED_FIFO (%s); running at normal priority\n", strerror(error));
    ready.fetch_add(1);
    uint64_t start;
    while ((start = firstDue.load()) == 0) std::this_thread::sleep_for(std::chrono::microseconds(200));
    const double blockNs = kBlock * 1e9 / rate;
    for (int b = 0; b < blocks; ++b) {
        const uint64_t due = start + uint64_t(std::llround(b * blockNs));
        const timespec t{time_t(due / 1000000000ull), long(due % 1000000000ull)};
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr) == EINTR) {}
        const uint64_t called = nowNs();
        if (called > due + uint64_t(blockNs)) ++r.late;
        ProcessContext context{};
        context.sampleRate = rate;
        context.state = ProcessContext::kContTimeValid | ProcessContext::kSystemTimeValid;
        context.continousTimeSamples = int64(b) * kBlock;
        context.systemTime = int64(called);
        float* channels[] = {r.left.data() + size_t(b) * kBlock, r.right.data() + size_t(b) * kBlock};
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
        r.processor->process(data);
        r.longestNs = std::max(r.longestNs, nowNs() - called);
    }
}

void writeWav(const std::string& path, const Receiver& a, const Receiver& b, int rate) {
    std::ofstream file(path, std::ios::binary);
    if (!file) fail(path + ": cannot write");
    const auto put = [&](uint32_t v, int bytes) { file.write(reinterpret_cast<const char*>(&v), bytes); };
    const size_t frames = a.left.size();
    const uint32_t size = uint32_t(frames * 4 * 4);
    file.write("RIFF", 4), put(36 + size, 4), file.write("WAVEfmt ", 8), put(16, 4);
    put(3, 2), put(4, 2), put(uint32_t(rate), 4), put(uint32_t(rate) * 16, 4), put(16, 2), put(32, 2);
    file.write("data", 4), put(size, 4);
    for (size_t i = 0; i < frames; ++i) {
        const float f[4] = {a.left[i], a.right[i], b.left[i], b.right[i]};
        file.write(reinterpret_cast<const char*>(f), sizeof f);
    }
    if (!file) fail(path + ": write failed");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) fail("usage: hostclock <Bridge.vst3> <seconds> <out.wav> [--rate 44100] [--device N] [--source N]");
    const std::string bundle = argv[1], out = argv[3];
    const double seconds = atof(argv[2]);
    double rate = 44100;
    int device = 0, source = 0;
    for (int i = 4; i < argc; ++i) {
        const std::string option = argv[i];
        if (i + 1 >= argc) fail("missing value for " + option);
        const std::string value = argv[++i];
        if (option == "--rate") rate = atof(value.c_str());
        else if (option == "--device") device = atoi(value.c_str());
        else if (option == "--source") source = atoi(value.c_str());
        else fail("unknown option " + option);
    }
    if (!(seconds > 0 && seconds <= 3600) || !(rate >= 8000 && rate <= 192000) || device < 0 ||
        device > kDeviceSteps || source < 0 || source > kSourceSteps)
        fail("seconds 0..3600, rate 8000..192000, device 0..15, source 0..63");

    HostApplication host;
    PluginContextFactory::instance().setPluginContext(&host);
    std::string error;
    auto module = VST3::Hosting::Module::create(bundle, error);
    if (!module) fail(bundle + ": " + error);
    auto factory = module->getFactory();
    const VST3::Hosting::ClassInfo* receiver = nullptr;
    const auto infos = factory.classInfos();
    for (const auto& info : infos)
        if (info.category() == kVstAudioEffectClass && info.name() == "Bridge Receiver") receiver = &info;
    if (!receiver) fail(bundle + ": no class \"Bridge Receiver\"");

    // No page faults in the paced loop, if this process may lock its memory (else it runs all the same).
    mlockall(MCL_CURRENT | MCL_FUTURE);
    const int blocks = int(std::ceil(seconds * rate / kBlock));
    Receiver a, b;
    for (Receiver* r : {&a, &b}) {
        load(*r, factory, *receiver, rate, device, source);
        r->left.assign(size_t(blocks) * kBlock, 0.0f);
        r->right.assign(size_t(blocks) * kBlock, 0.0f);
    }
    // The plug-ins attach to the device outside process(): give them a moment, as Maschine's project load does.
    const uint64_t settle = nowNs() + 300000000ull;
    while (nowNs() < settle && a.text(kStatusId) != "Ok") std::this_thread::sleep_for(std::chrono::milliseconds(10));
    printf("hostclock: %d blocks of %d frames at %.0f Hz; device '%s', source '%s', status '%s'\n", blocks, kBlock,
           rate, a.text(kDeviceId).c_str(), a.text(kSourceId).c_str(), a.text(kStatusId).c_str());

    // Both threads start from the same first deadline, set only once both run at their priority: a thread that
    // started a block late would count as a new block of the shared clock (ClockShare tells blocks apart by
    // continuousTimeSamples, as Maschine's Sounds of one block all run within it).
    std::thread ta([&] { play(a, blocks, rate); });
    std::thread tb([&] { play(b, blocks, rate); });
    while (ready.load() < 2) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const uint64_t start = nowNs() + 50000000ull;
    firstDue.store(start);
    ta.join();
    tb.join();
    const double elapsed = double(nowNs() - start) * 1e-9;
    const std::string status = a.text(kStatusId);
    for (Receiver* r : {&a, &b}) {
        r->processor->setProcessing(false);
        r->component->setActive(false);
    }

    float diff = 0.0f, peak = 0.0f;
    for (size_t i = 0; i < a.left.size(); ++i) {
        diff = std::max({diff, std::fabs(a.left[i] - b.left[i]), std::fabs(a.right[i] - b.right[i])});
        peak = std::max({peak, std::fabs(a.left[i]), std::fabs(a.right[i])});
    }
    writeWav(out, a, b, int(rate));
    printf("hostclock: %.2f s in %.2f s; late blocks %d + %d; longest process() %.3f ms; peak %.4f; status '%s'\n",
           double(blocks) * kBlock / rate, elapsed, a.late, b.late,
           double(std::max(a.longestNs, b.longestNs)) / 1e6, peak, status.c_str());
    printf("max difference between the instances: %g\n", diff);
    return 0;
}
