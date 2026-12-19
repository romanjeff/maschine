// THROWAWAY. LatencyProbe: reports 1000 samples by default, the click lands on the note-on's sample, and a change of
// the Latency parameter reports 0 and asks the host for a restart (kLatencyChanged).
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include <cstdio>
#include <dlfcn.h>
#include <vector>
using namespace Steinberg;
using namespace Steinberg::Vst;
static int failures = 0;
static void check(bool ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); failures += !ok; }
struct Handler : IComponentHandler {  // records restartComponent flags
    int32 flags = 0;
    tresult PLUGIN_API queryInterface(const TUID iid, void **obj) override
    {
        if (FUnknownPrivate::iidEqual(iid, IComponentHandler::iid) || FUnknownPrivate::iidEqual(iid, FUnknown::iid)) { *obj = this; return kResultOk; }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    tresult PLUGIN_API beginEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API performEdit(ParamID, ParamValue) override { return kResultOk; }
    tresult PLUGIN_API endEdit(ParamID) override { return kResultOk; }
    tresult PLUGIN_API restartComponent(int32 f) override { flags |= f; return kResultOk; }
};
int main(int, char **argv)
{
    void *lib = dlopen(argv[1], RTLD_NOW);
    if (!lib) { printf("%s\n", dlerror()); return 2; }
    reinterpret_cast<bool (*)(void *)>(dlsym(lib, "ModuleEntry"))(lib);
    auto *factory = reinterpret_cast<IPluginFactory *(*)()>(dlsym(lib, "GetPluginFactory"))();
    PClassInfo info{};
    factory->getClassInfo(0, &info);
    IComponent *c = nullptr;
    factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void **>(&c));
    HostApplication host;
    c->initialize(&host);
    IAudioProcessor *p = nullptr;
    IEditController *ec = nullptr;
    c->queryInterface(IAudioProcessor::iid, reinterpret_cast<void **>(&p));
    c->queryInterface(IEditController::iid, reinterpret_cast<void **>(&ec));
    Handler handler;
    ec->setComponentHandler(&handler);
    check(c->getBusCount(kAudio, kOutput) == 1 && c->getBusCount(kEvent, kInput) == 1, "one stereo output, one event input");
    check(p->getLatencySamples() == 1000, "getLatencySamples() == 1000 by default");
    ProcessSetup setup{kRealtime, kSample32, 128, 48000.0};
    p->setupProcessing(setup);
    c->activateBus(kAudio, kOutput, 0, true);
    c->setActive(true);
    auto block = [&](Event *e, float (&mem)[2][128]) {
        for (auto &ch : mem) for (float &v : ch) v = -1.f;   // the plug-in must overwrite everything
        float *ptr[2] = {mem[0], mem[1]};
        AudioBusBuffers out{};
        out.numChannels = 2; out.channelBuffers32 = ptr;
        EventList ev;
        if (e) ev.addEvent(*e);
        ProcessData d{};
        d.symbolicSampleSize = kSample32; d.numSamples = 128; d.numOutputs = 1; d.outputs = &out; d.inputEvents = &ev;
        p->process(d);
    };
    float mem[2][128];
    block(nullptr, mem);
    bool quiet = true;
    for (auto &ch : mem) for (float v : ch) quiet &= v == 0.f;
    check(quiet, "silent without notes");
    Event on{};
    on.type = Event::kNoteOnEvent; on.sampleOffset = 37; on.noteOn.pitch = 60; on.noteOn.velocity = 1.f;
    block(&on, mem);
    for (int ch = 0; ch < 2; ++ch) {
        int at = -1, count = 0;
        for (int i = 0; i < 128; ++i) if (mem[ch][i] != 0.f) { at = i; ++count; }
        printf("      %c: %d non-zero sample(s), at frame %d, value %.3f\n", ch ? 'R' : 'L', count, at, at >= 0 ? mem[ch][at] : 0.f);
        check(count == 1 && at == 37 && mem[ch][37] == 0.9f, "click of 0.9 at frame 37 only");
    }
    block(nullptr, mem);
    quiet = true;
    for (auto &ch : mem) for (float v : ch) quiet &= v == 0.f;
    check(quiet, "silent in the next block");
    c->setActive(false);
    ec->setParamNormalized(0, 0.0);
    check(p->getLatencySamples() == 0 && (handler.flags & kLatencyChanged), "Latency 0: reports 0 and restartComponent(kLatencyChanged)");
    handler.flags = 0;
    ec->setParamNormalized(0, 1.0);
    check(p->getLatencySamples() == 1000 && (handler.flags & kLatencyChanged), "Latency 1000: reports 1000 and restarts again");
    ec->setComponentHandler(nullptr);
    ec->release(); p->release(); c->terminate(); c->release();
    printf("%d failures\n", failures);
    return failures != 0;
}
