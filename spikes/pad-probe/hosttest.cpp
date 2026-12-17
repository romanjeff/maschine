// THROWAWAY. A tiny host: feeds PadProbe transport, step values and its own output, and checks the replies.
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

#include <chrono>
#include <cstdio>
#include <dlfcn.h>
#include <thread>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;

static int failures = 0;
static void check(bool ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); failures += !ok; }

static Event note(bool on, int pitch, int offset)
{
    Event e{};
    e.sampleOffset = offset;
    e.type = on ? Event::kNoteOnEvent : Event::kNoteOffEvent;
    if (on) { e.noteOn.pitch = int16(pitch); e.noteOn.velocity = 0.8f; e.noteOn.noteId = -1; }
    else { e.noteOff.pitch = int16(pitch); e.noteOff.noteId = -1; }
    return e;
}

int main(int argc, char **argv)
{
    void *lib = dlopen(argc > 1 ? argv[1] : "", RTLD_NOW);
    if (!lib) { printf("%s\n", dlerror()); return 2; }
    reinterpret_cast<bool (*)(void *)>(dlsym(lib, "ModuleEntry"))(lib);
    auto *factory = reinterpret_cast<IPluginFactory *(*)()>(dlsym(lib, "GetPluginFactory"))();
    PClassInfo info{};
    factory->getClassInfo(0, &info);
    IComponent *comp = nullptr;
    factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void **>(&comp));
    HostApplication host;
    comp->initialize(&host);
    IAudioProcessor *proc = nullptr;
    comp->queryInterface(IAudioProcessor::iid, reinterpret_cast<void **>(&proc));
    check(comp->getBusCount(kEvent, kOutput) == 1, "has one note output");
    ProcessSetup setup{kRealtime, kSample32, 128, 44100.0};
    proc->setupProcessing(setup);
    comp->activateBus(kEvent, kInput, 0, true);
    comp->activateBus(kEvent, kOutput, 0, true);
    comp->activateBus(kAudio, kOutput, 0, true);
    comp->setActive(true);
    proc->setProcessing(true);

    float l[128], r[128];
    float *ch[2] = {l, r};
    ProcessContext ctx{};
    ctx.sampleRate = 44100.0;
    ctx.tempo = 120.0;
    ctx.cycleEndMusic = 2.0;
    const uint32 valid = ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid | ProcessContext::kCycleValid;
    struct Point { ParamID id; int offset; double value; };
    auto block = [&](std::vector<Event> in, std::vector<Point> points, bool context = true) {
        EventList inputs, outputs;
        for (auto &e : in) inputs.addEvent(e);
        ParameterChanges changes, outChanges;
        for (auto &p : points) {
            int32 i = 0;
            changes.addParameterData(p.id, i)->addPoint(p.offset, p.value, i);
        }
        AudioBusBuffers bus{};
        bus.numChannels = 2;
        bus.channelBuffers32 = ch;
        ProcessData d{};
        d.processMode = kRealtime;
        d.symbolicSampleSize = kSample32;
        d.numSamples = 128;
        d.numOutputs = 1;
        d.outputs = &bus;
        d.inputEvents = &inputs;
        d.outputEvents = &outputs;
        d.inputParameterChanges = &changes;
        d.outputParameterChanges = &outChanges;
        d.processContext = context ? &ctx : nullptr;
        proc->process(d);
        std::this_thread::sleep_for(std::chrono::microseconds(2900));
        std::vector<Event> out;
        for (int32 i = 0; i < outputs.getEventCount(); ++i) { Event e{}; outputs.getEvent(i, e); out.push_back(e); }
        if (ctx.state & ProcessContext::kPlaying) {
            ctx.projectTimeMusic += 128 * 2.0 / 44100.0;
            if (ctx.projectTimeMusic >= 2.0) ctx.projectTimeMusic -= 2.0;  // a one-loop pattern
        }
        return out;
    };
    auto cond = [](int step) { return (step + 0.5) / 6.0; };
    constexpr ParamID kCond = 9, kBack = 10;

    block({}, {}, false);
    ctx.state = valid;
    block({}, {});
    ctx.state |= ProcessContext::kPlaying;
    for (int i = 0; i < 400; ++i) block({}, {});                              // passes the loop point
    block({note(true, 40, 50)}, {{kCond, 50, cond(1)}});                      // value with the note -> 1
    block({note(false, 40, 0)}, {});
    block({note(true, 41, 20)}, {{kCond, 90, cond(4)}});                      // value after the note -> still 1
    block({note(false, 41, 0)}, {});
    { Event live = note(true, 43, 0); live.flags = Event::kIsLive; block({live}, {}); block({note(false, 43, 0)}, {}); }
    block({note(true, 42, 0)}, {});                                            // value from an earlier block -> 4
    block({note(false, 42, 0)}, {});

    block({}, {{kBack, 0, 0.5}});                                              // route 1: plug-in output
    auto out = block({note(true, 60, 10)}, {});
    check(out.size() == 1 && out[0].type == Event::kNoteOnEvent && out[0].noteOn.pitch == 72 && out[0].sampleOffset == 10,
          "note 60 goes back as 72 at the same sample");
    auto echo = block(out, {});
    check(echo.empty(), "our own copy coming in is not sent again (no loop)");
    out = block({note(false, 60, 5)}, {});
    check(out.size() == 1 && out[0].type == Event::kNoteOffEvent && out[0].noteOff.pitch == 72, "its note-off goes back too");
    check(block(out, {}).empty(), "the returning note-off is not sent again");
    block({note(true, 62, 0)}, {});
    out = block({}, {{kBack, 0, 0.0}});
    check(out.size() == 1 && out[0].type == Event::kNoteOffEvent && out[0].noteOff.pitch == 74, "switching off releases a held note");
    block({note(false, 62, 0)}, {});
    block({}, {{kBack, 0, 1.0}});                                              // route 2: MIDI port (none in WSL)
    check(block({note(true, 64, 0)}, {}).empty(), "MIDI port route does not use the plug-in output");
    block({note(false, 64, 0)}, {});

    proc->setProcessing(false);
    comp->setActive(false);
    comp->terminate();
    proc->release();
    comp->release();
    printf("%d failures\n", failures);
    return failures != 0;
}
