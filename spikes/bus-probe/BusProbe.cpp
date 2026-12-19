// THROWAWAY SPIKE: an instrument with four stereo outputs and a different quiet tone on each.
//   Out 1: 220 Hz left, 440 Hz right     Out 2: 277 / 554     Out 3: 330 / 659     Out 4: 392 / 784
// Question: do outputs 2-4 appear in Maschine as input sources for other Sounds? The log shows
// what Maschine asks for and which buffers it really hands over.
// Task 12 addition: once a second the log also gets one "rate" line: process() calls, how many had
// samples or events, min/max block size and the last ProcessContext (does continousTimeSamples arrive,
// is process() called on muted and idle Sounds).
// Parts of the VST3 plug-in boilerplate are adapted from Native Instruments' maschine-plus-sdk-examples
// (Zacken), MIT licence, Copyright (c) 2026 inMusic NI GmbH. See THIRD-PARTY-NOTICES.md.
#include "vst/State.h"

#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cinttypes>
#include <climits>
#include <ctime>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace busprobe {

const FUID kClassId(0x91E5C07A, 0x3B284D6F, 0x8CF21A57, 0xE60B94D3);
constexpr uint32_t kStateMagic = lab::vst::stateMagic('B', 'P', 'R', 'B');
constexpr int kBuses = 4;
constexpr std::array<double, kBuses> kHz{220.0, 277.18, 329.63, 392.0};
enum Param : ParamID { kLevel, kMode, kNumParams };
constexpr std::array<double, kNumParams> kDefaults{0.5, 0.0};
double levelDb(double v) { return -54.0 + 36.0 * v; }  // -54 to -18 dB, default -36

class Plugin : public SingleComponentEffect
{
public:
    ~Plugin() override { stopLog(); }
    static FUnknown *createInstance(void *) { return static_cast<IAudioProcessor *>(new Plugin); }

    tresult PLUGIN_API initialize(FUnknown *context) override
    {
        const tresult result = SingleComponentEffect::initialize(context);
        if (result != kResultOk)
            return result;
        addAudioOutput(STR16("Out 1"), SpeakerArr::kStereo, kMain, BusInfo::kDefaultActive);
        addAudioOutput(STR16("Out 2"), SpeakerArr::kStereo, kAux, BusInfo::kDefaultActive);
        addAudioOutput(STR16("Out 3"), SpeakerArr::kStereo, kAux, BusInfo::kDefaultActive);
        addAudioOutput(STR16("Out 4"), SpeakerArr::kStereo, kAux, BusInfo::kDefaultActive);
        addEventInput(STR16("Event In"), 16);
        parameters.addParameter(STR16("Level"), STR16("dB"), 0, kDefaults[kLevel], ParameterInfo::kCanAutomate, kLevel);
        parameters.addParameter(STR16("Mode"), nullptr, 1, kDefaults[kMode], ParameterInfo::kCanAutomate, kMode);
        return kResultOk;
    }
    tresult PLUGIN_API terminate() override
    {
        stopLog();
        return SingleComponentEffect::terminate();
    }

    tresult PLUGIN_API setBusArrangements(SpeakerArrangement *inputs, int32 numIns, SpeakerArrangement *outputs, int32 numOuts) override
    {
        bool ok = numIns == 0 && numOuts == kBuses;
        for (int32 i = 0; ok && i < numOuts; ++i)
            ok = outputs[i] == SpeakerArr::kStereo;
        note("# setBusArrangements ins=" + std::to_string(numIns) + " outs=" + std::to_string(numOuts) + (ok ? " ok" : " refused"));
        return ok ? SingleComponentEffect::setBusArrangements(inputs, 0, outputs, kBuses) : kResultFalse;
    }
    tresult PLUGIN_API activateBus(MediaType type, BusDirection dir, int32 index, TBool state) override
    {
        note("# activateBus type=" + std::to_string(type) + " dir=" + std::to_string(dir) + " index=" + std::to_string(index)
             + " on=" + std::to_string(state));
        return SingleComponentEffect::activateBus(type, dir, index, state);
    }
    tresult PLUGIN_API canProcessSampleSize(int32 size) override { return size == kSample32 ? kResultTrue : kResultFalse; }

    tresult PLUGIN_API setActive(TBool state) override
    {
        if (state) {
            phase_.fill(0.0);
            held_.fill(false);
            gain_ = 0.0;
            seen_ = -1;
            startLog();
        } else
            stopLog();
        return SingleComponentEffect::setActive(state);
    }

    tresult PLUGIN_API process(ProcessData &data) override
    {
        countCall(data);  // first: zero-sample calls count too
        if (IParameterChanges *changes = data.inputParameterChanges)
            for (int32 i = 0; i < changes->getParameterCount(); ++i) {
                IParamValueQueue *queue = changes->getParameterData(i);
                int32 offset = 0;
                ParamValue v = 0.0;
                if (queue && queue->getParameterId() < kNumParams && queue->getPointCount() > 0
                    && queue->getPoint(queue->getPointCount() - 1, offset, v) == kResultOk)
                    values_[queue->getParameterId()] = v;
            }
        if (data.inputEvents)
            for (int32 i = 0; i < data.inputEvents->getEventCount(); ++i) {
                Event e{};
                if (data.inputEvents->getEvent(i, e) != kResultOk)
                    continue;
                if (e.type == Event::kNoteOnEvent && e.noteOn.pitch >= 0 && e.noteOn.pitch < 128)
                    held_[e.noteOn.pitch] = e.noteOn.velocity > 0.f;
                else if (e.type == Event::kNoteOffEvent && e.noteOff.pitch >= 0 && e.noteOff.pitch < 128)
                    held_[e.noteOff.pitch] = false;
            }
        if (data.numSamples <= 0)
            return kResultOk;

        const bool sound = values_[kMode] >= 0.5 || std::any_of(held_.begin(), held_.end(), [](bool h) { return h; });
        const double target = sound ? std::pow(10.0, levelDb(values_[kLevel]) / 20.0) : 0.0;
        const double slope = (target - gain_) / data.numSamples;  // one block of fade: no clicks
        const double rate = processSetup.sampleRate > 0 ? processSetup.sampleRate : 44100.0;
        int seen = data.numOutputs & 0xff;  // buses handed over, and which of them have both buffers
        for (int32 b = 0; b < data.numOutputs; ++b) {
            AudioBusBuffers &bus = data.outputs[b];
            const bool usable = bus.channelBuffers32 && bus.numChannels >= 2 && bus.channelBuffers32[0] && bus.channelBuffers32[1];
            if (usable && b < 8)
                seen |= 0x100 << b;
            for (int32 c = 0; bus.channelBuffers32 && c < bus.numChannels; ++c) {
                float *out = bus.channelBuffers32[c];
                if (!out)
                    continue;
                if (b >= kBuses || c > 1) {
                    std::fill_n(out, data.numSamples, 0.f);
                    continue;
                }
                double p = phase_[b * 2 + c], g = gain_;
                const double step = kHz[b] * (c + 1) / rate;
                for (int32 n = 0; n < data.numSamples; ++n) {
                    g += slope;
                    out[n] = static_cast<float>(g * std::sin(6.283185307179586 * p));
                    p += step;
                    p -= std::floor(p);
                }
                phase_[b * 2 + c] = p;
            }
            bus.silenceFlags = gain_ == 0.0 && target == 0.0 ? (uint64{1} << bus.numChannels) - 1 : 0;
        }
        gain_ = target;
        seen_.store(seen, std::memory_order_relaxed);
        return kResultOk;
    }

    tresult PLUGIN_API getParamStringByValue(ParamID id, ParamValue v, String128 string) override
    {
        char text[32];
        if (id == kLevel)
            snprintf(text, sizeof(text), "%.0f", levelDb(v));
        else if (id == kMode)
            snprintf(text, sizeof(text), "%s", v >= 0.5 ? "Always" : "Notes");
        else
            return kResultFalse;
        UString(string, 128).fromAscii(text);
        return kResultOk;
    }
    tresult PLUGIN_API setState(IBStream *state) override
    {
        std::array<double, kNumParams> v = kDefaults;
        uint32_t version = 0;
        if (!state || !lab::vst::readState(state, kStateMagic, version, v) || version != 1)
            return kResultFalse;
        for (int i = 0; i < kNumParams; ++i) {
            values_[i] = v[i];
            SingleComponentEffect::setParamNormalized(i, v[i]);
        }
        return kResultOk;
    }
    tresult PLUGIN_API getState(IBStream *state) override
    {
        const std::array<double, kNumParams> v{values_[0].load(), values_[1].load()};
        return state && lab::vst::writeState(state, kStateMagic, 1, v) ? kResultOk : kResultFalse;
    }

    OBJ_METHODS(Plugin, SingleComponentEffect)
    REFCOUNT_METHODS(SingleComponentEffect)

private:
    // Audio thread: relaxed atomics only, no locks, no allocation. The fields of one context are
    // stored one by one, so a line can mix two blocks; good enough for a once-a-second look.
    void countCall(const ProcessData &data)
    {
        calls_.fetch_add(1, std::memory_order_relaxed);
        if (data.numSamples > 0)
            nonEmpty_.fetch_add(1, std::memory_order_relaxed);
        if (data.inputEvents && data.inputEvents->getEventCount() > 0)
            withEvents_.fetch_add(1, std::memory_order_relaxed);
        const int32 n = data.numSamples;
        for (int32 m = minSamples_.load(std::memory_order_relaxed); n < m && !minSamples_.compare_exchange_weak(m, n, std::memory_order_relaxed);)
            ;
        for (int32 m = maxSamples_.load(std::memory_order_relaxed); n > m && !maxSamples_.compare_exchange_weak(m, n, std::memory_order_relaxed);)
            ;
        if (const ProcessContext *ctx = data.processContext) {
            withContext_.fetch_add(1, std::memory_order_relaxed);
            ctxState_.store(ctx->state, std::memory_order_relaxed);
            ctxContTime_.store(ctx->continousTimeSamples, std::memory_order_relaxed);
            ctxProjectTime_.store(ctx->projectTimeSamples, std::memory_order_relaxed);
            ctxRate_.store(ctx->sampleRate, std::memory_order_relaxed);
            ctxTempo_.store(ctx->tempo, std::memory_order_relaxed);
        }
    }
    std::string rateLine(double seconds)  // log thread: takes and resets the counters
    {
        const long long calls = calls_.exchange(0, std::memory_order_relaxed);
        const long long nonEmpty = nonEmpty_.exchange(0, std::memory_order_relaxed);
        const long long events = withEvents_.exchange(0, std::memory_order_relaxed);
        const long long contexts = withContext_.exchange(0, std::memory_order_relaxed);
        const int32 lo = minSamples_.exchange(INT32_MAX, std::memory_order_relaxed);
        const int32 hi = maxSamples_.exchange(INT32_MIN, std::memory_order_relaxed);
        char text[320];
        int len = snprintf(text, sizeof(text), "rate %.2fs: calls=%lld numSamples>0=%lld events=%lld", seconds, calls, nonEmpty, events);
        if (calls > 0 && len > 0 && len < static_cast<int>(sizeof(text)))
            len += snprintf(text + len, sizeof(text) - len, " numSamples=%d..%d", static_cast<int>(lo), static_cast<int>(hi));
        if (len > 0 && len < static_cast<int>(sizeof(text))) {
            if (contexts == 0)
                snprintf(text + len, sizeof(text) - len, " ctx=none");
            else {
                const uint32 state = ctxState_.load(std::memory_order_relaxed);
                snprintf(text + len, sizeof(text) - len,
                         " ctx=%lld state=0x%x contTimeValid=%d contTime=%" PRId64 " projectTime=%" PRId64
                         " sampleRate=%.1f tempo=%.2f playing=%d",
                         contexts, static_cast<unsigned>(state), (state & ProcessContext::kContTimeValid) ? 1 : 0,
                         static_cast<int64_t>(ctxContTime_.load(std::memory_order_relaxed)),
                         static_cast<int64_t>(ctxProjectTime_.load(std::memory_order_relaxed)),
                         ctxRate_.load(std::memory_order_relaxed), ctxTempo_.load(std::memory_order_relaxed),
                         (state & ProcessContext::kPlaying) ? 1 : 0);
            }
        }
        return text;
    }

    void note(const std::string &line)  // never from the audio thread
    {
        const std::lock_guard lock(logMutex_);
        if (log_.size() < 100000)
            log_ += line + "\n";
    }
    void startLog()
    {
        if (logging_.exchange(true))
            return;
        note("# active, rate " + std::to_string(processSetup.sampleRate) + ", block " + std::to_string(processSetup.maxSamplesPerBlock));
        logThread_ = std::thread([this] { logMain(); });
    }
    void stopLog()
    {
        if (logging_.exchange(false))
            logThread_.join();
    }
    void logMain()
    {
        std::string dir = "/tmp";
        if (const char *set = getenv("BUSPROBE_LOG_DIR"))
            dir = set;
        else if (access("/run/media/mmcblk0p1", W_OK) == 0) {
            mkdir("/run/media/mmcblk0p1/PadProbe", 0770);
            dir = "/run/media/mmcblk0p1/PadProbe";
        }
        static std::atomic<int> run{0};
        char name[96];
        snprintf(name, sizeof(name), "/bus-%lld-%d-%d.txt", static_cast<long long>(time(nullptr)), static_cast<int>(getpid()), run++);
        FILE *file = fopen((dir + name).c_str(), "w");
        int last = -1;
        rateLine(0.0);  // drop anything counted before this run
        auto since = std::chrono::steady_clock::now();
        for (bool end = false; !end;) {
            end = !logging_;
            const int seen = seen_;
            if (seen != last && seen >= 0) {
                note("buses handed over: " + std::to_string(seen & 0xff) + ", with stereo buffers (bit 0 = Out 1): " + std::to_string(seen >> 8));
                last = seen;
            }
            const auto now = std::chrono::steady_clock::now();
            const double elapsed = std::chrono::duration<double>(now - since).count();
            if (elapsed >= 1.0 || end) {  // once a second, plus the part-second at the end
                note(rateLine(elapsed));
                since = now;
            }
            std::string text;
            {
                const std::lock_guard lock(logMutex_);
                text.swap(log_);
            }
            if (file && !text.empty()) {
                fwrite(text.data(), 1, text.size(), file);
                fflush(file);
            }
            for (int i = 0; i < 10 && logging_; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if (file)
            fclose(file);
    }

    std::array<std::atomic<double>, kNumParams> values_{kDefaults[0], kDefaults[1]};
    std::array<double, kBuses * 2> phase_{};
    std::array<bool, 128> held_{};
    double gain_ = 0.0;
    std::atomic<int> seen_{-1};
    std::atomic<long long> calls_{0}, nonEmpty_{0}, withEvents_{0}, withContext_{0};
    std::atomic<int32> minSamples_{INT32_MAX}, maxSamples_{INT32_MIN};
    std::atomic<uint32> ctxState_{0};
    std::atomic<int64> ctxContTime_{0}, ctxProjectTime_{0};
    std::atomic<double> ctxRate_{0.0}, ctxTempo_{0.0};
    std::atomic<bool> logging_{false};
    std::thread logThread_;
    std::mutex logMutex_;
    std::string log_;
};

} // namespace busprobe

BEGIN_FACTORY_DEF("Maschine Lab Spikes", "", "")

DEF_CLASS2(INLINE_UID_FROM_FUID(busprobe::kClassId), PClassInfo::kManyInstances, kVstAudioEffectClass, "BusProbe", 0,
           "Instrument|Synth", LAB_PLUGIN_VERSION, kVstVersionString, busprobe::Plugin::createInstance)

END_FACTORY
