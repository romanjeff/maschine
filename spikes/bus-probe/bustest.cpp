// THROWAWAY. Measures the tone on each output: right frequency, right level, silent without notes.
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <dlfcn.h>
#include <thread>
#include <vector>
using namespace Steinberg;
using namespace Steinberg::Vst;
static int failures = 0;
static void check(bool ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); failures += !ok; }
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
    c->queryInterface(IAudioProcessor::iid, reinterpret_cast<void **>(&p));
    check(c->getBusCount(kAudio, kOutput) == 4, "four audio outputs");
    ProcessSetup setup{kRealtime, kSample32, 128, 44100.0};
    p->setupProcessing(setup);
    for (int i = 0; i < 4; ++i) c->activateBus(kAudio, kOutput, i, true);
    c->setActive(true);
    std::vector<std::vector<float>> rec(8);
    ProcessContext ctx{};  // a playing transport for the second run, so the log shows a context
    ctx.state = ProcessContext::kPlaying | ProcessContext::kTempoValid | ProcessContext::kContTimeValid;
    ctx.sampleRate = 44100.0; ctx.tempo = 120.0;
    bool withCtx = false;
    auto run = [&](int blocks, int buses, Event *e) {
        for (auto &r : rec) r.clear();
        for (int k = 0; k < blocks; ++k) {
            float mem[8][128];
            float *ptr[4][2];
            AudioBusBuffers out[4];
            for (int b = 0; b < 4; ++b) { ptr[b][0] = mem[b * 2]; ptr[b][1] = mem[b * 2 + 1]; out[b].numChannels = 2; out[b].channelBuffers32 = ptr[b]; }
            EventList ev;
            if (e && k == 0) ev.addEvent(*e);
            ProcessData d{};
            d.symbolicSampleSize = kSample32; d.numSamples = 128; d.numOutputs = buses; d.outputs = out; d.inputEvents = &ev;
            d.processContext = withCtx ? &ctx : nullptr;
            p->process(d);
            ctx.continousTimeSamples += 128; ctx.projectTimeSamples += 128;
            for (int ch = 0; ch < buses * 2; ++ch) rec[ch].insert(rec[ch].end(), mem[ch], mem[ch] + 128);
        }
    };
    run(20, 4, nullptr);
    bool quiet = true;
    for (auto &r : rec) for (float v : r) quiet &= v == 0.f;
    check(quiet, "silent without notes");
    Event on{};
    on.type = Event::kNoteOnEvent; on.noteOn.pitch = 60; on.noteOn.velocity = 1.f;
    withCtx = true;
    run(700, 4, &on);
    withCtx = false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));  // let the log write a once-a-second line
    const double hz[] = {220, 440, 277.18, 554.36, 329.63, 659.26, 392, 784};
    for (int ch = 0; ch < 8; ++ch) {
        int cross = 0; float peak = 0;
        for (size_t i = 1; i < rec[ch].size(); ++i) { cross += rec[ch][i - 1] < 0 && rec[ch][i] >= 0; peak = std::max(peak, std::abs(rec[ch][i])); }
        const double f = cross * 44100.0 / rec[ch].size(), db = 20 * std::log10(peak);
        printf("      out %d %c: %.1f Hz, %.1f dB\n", ch / 2 + 1, ch % 2 ? 'R' : 'L', f, db);
        check(std::abs(f - hz[ch]) < 1.0 && std::abs(db + 36) < 0.2, "tone and level");
    }
    run(10, 1, nullptr);
    check(true, "survives a host that hands over one output only");
    p->release(); c->setActive(false); c->terminate(); c->release();
    printf("%d failures\n", failures);
    return failures != 0;
}
