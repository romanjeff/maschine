// Bridge Receiver: see Receiver.h for the threads and what each of them may do.
#include "plugin/Receiver.h"

#include "shm/ClockShare.h"
#include "shm/Segment.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace bridge::receiver {

namespace {

constexpr auto kTick = std::chrono::milliseconds(50);
constexpr int kRescanTicks = 20;    // the device list every second
constexpr int kRetryTicks = 10;     // a missing or stale segment: attach again every half second
constexpr int kClockTicks = 20;     // the publisher checks the clock segment every second (attached: cheap)
constexpr uint64_t kRepeatNs = 2000000000;   // after setState(), how long the host may repeat a project's values

// An exception (want of memory) must not pass into Maschine's code: it becomes the method's failure value.
template <class Result, class Body>
Result guarded(Result failure, Body body) noexcept {
    try {
        return body();
    } catch (...) {
        return failure;
    }
}
template <class Body>
tresult guarded(Body body) noexcept { return guarded<tresult>(kResultFalse, body); }

double clampUnit(double v) { return v != v ? 0.0 : std::clamp(v, 0.0, 1.0); }

std::string envOr(const char* name, const char* fallback) {
    const char* v = std::getenv(name);
    return v && *v ? v : fallback;
}

// A mapping that is missing or may be stale: attaching again can help. NotConnected and RateNotSupported come from a
// live segment (fresh heartbeat), so mapping it again would change nothing; without a mapping the worker retries
// whatever the status (fill() also says NotConnected for a missing segment while bridged runs).
bool needsAttach(BridgeClient::Status s) {
    return s == BridgeClient::Status::NotInstalled || s == BridgeClient::Status::NotRunning ||
           s == BridgeClient::Status::BadSegment;
}

} // namespace

Receiver::Receiver() : id_(ProcessClock::newId()) {
    for (ParamID i = 0; i < kNumParams; ++i) values_[i].store(specOf(i).def);
    appliedDevice_ = specOf(kDevice).def;
    appliedSource_ = specOf(kSource).def;
}

Receiver::~Receiver() {
    stopWorker();
    ProcessClock::release(id_);
}

FUnknown* Receiver::createInstance(void*) {
    return guarded<FUnknown*>(nullptr, [] { return static_cast<IAudioProcessor*>(new Receiver); });
}

tresult PLUGIN_API Receiver::initialize(FUnknown* context) {
    return guarded([&]() -> tresult {
        const tresult result = SingleComponentEffect::initialize(context);
        if (result != kResultOk) return result;
        addAudioOutput(STR16("Out"), SpeakerArr::kStereo);
        addEventInput(STR16("Event In"), 16);   // as TouchingPads: an instrument Maschine plays; notes are ignored
        {
            const std::lock_guard lock(mutex_);
            for (ParamID i = 0; i < kNumParams; ++i) {
                const Spec spec = specOf(i);
                String128 title;
                UString(title, 128).fromAscii(spec.title);
                // All kCanAutomate, none kIsReadOnly (Status neither): Maschine shows nothing else (ReceiverParams.h).
                parameters.addParameter(title, nullptr, spec.steps, values_[i].load(), ParameterInfo::kCanAutomate, i);
            }
            shmDir_ = envOr("BRIDGE_SHM_DIR", "/dev/shm");
            installDir_ = envOr("BRIDGE_DIR", "/ni/bridge");
            client_ = std::make_unique<BridgeClient>(shmDir_, installDir_);
            devices_.clear();
            mergeDevices(findDevices(shmDir_));
            stop_ = false;
            attachNow_ = true;
        }
        worker_ = std::thread([this] { work(); });
        return kResultOk;
    });
}

tresult PLUGIN_API Receiver::terminate() {
    guarded([&] {
        stopWorker();
        active_.store(false);
        ProcessClock::release(id_);
        return kResultOk;
    });
    return guarded([&] { return SingleComponentEffect::terminate(); });
}

void Receiver::stopWorker() {
    {
        const std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
}

tresult PLUGIN_API Receiver::setActive(TBool state) {
    return guarded([&] {
        active_.store(state != 0);
        resetAudio_.store(true);
        if (!state) ProcessClock::release(id_);   // the next activated instance to process publishes
        const tresult result = SingleComponentEffect::setActive(state);
        if (state) {   // never on deactivate: a host tearing the processor down is no time for a restart
            HostCalls calls;
            {
                const std::lock_guard lock(mutex_);
                updateLatency();
                calls = pending();   // the host's main thread: tell what the worker found meanwhile
            }
            tell(calls);
        }
        return result;
    });
}

tresult PLUGIN_API Receiver::setBusArrangements(SpeakerArrangement*, int32 numIns, SpeakerArrangement* outputs,
                                                int32 numOuts) {
    return guarded([&]() -> tresult {
        if (numIns == 0 && numOuts == 1 && outputs && outputs[0] == SpeakerArr::kStereo)
            return SingleComponentEffect::setBusArrangements(nullptr, 0, outputs, 1);
        return kResultFalse;
    });
}

tresult PLUGIN_API Receiver::canProcessSampleSize(int32 size) { return size == kSample32 ? kResultTrue : kResultFalse; }

tresult PLUGIN_API Receiver::setupProcessing(ProcessSetup& setup) {
    return guarded([&] {
        if (setup.sampleRate > 0) rate_.store(setup.sampleRate);
        return SingleComponentEffect::setupProcessing(setup);
    });
}

uint32 PLUGIN_API Receiver::getLatencySamples() { return latency_.load(); }

// --- the audio thread ----------------------------------------------------------------------------------------------

// Nothing here can throw, allocate, lock or wait: atomics, the host's buffers, and BridgeClient::read().
tresult PLUGIN_API Receiver::process(ProcessData& data) {
    readParameterChanges(data.inputParameterChanges);
    if (data.numSamples <= 0 || data.numOutputs < 1 || !data.outputs) return kResultOk;
    AudioBusBuffers& bus = data.outputs[0];
    const int outCh = std::min<int32>(bus.numChannels, 2);
    if (!bus.channelBuffers32 || outCh < 1) return kResultOk;
    float* out[2] = {bus.channelBuffers32[0], outCh > 1 ? bus.channelBuffers32[1] : nullptr};
    if (!out[0] || (outCh > 1 && !out[1])) return kResultOk;
    const int n = data.numSamples;
    for (int32 c = 2; c < bus.numChannels; ++c)
        if (float* extra = bus.channelBuffers32[c]) std::fill_n(extra, n, 0.0f);

    if (resetAudio_.exchange(false)) {
        track_ = {};
        gain_ = float(gainOf(values_[kGain].load(std::memory_order_relaxed)));
    }
    const ProcessContext* context = data.processContext;
    const bool ctsValid = context && (context->state & ProcessContext::kContTimeValid);
    const double rate = context && context->sampleRate > 0 ? context->sampleRate : rate_.load(std::memory_order_relaxed);
    const FrameIndex start = ProcessClock::blockStart(id_, active_.load(std::memory_order_relaxed), n, rate, ctsValid,
                                                      ctsValid ? context->continousTimeSamples : -1, track_);

    const int selected = selected_.load(std::memory_order_acquire);
    const int source = selected >= 0 ? (selected & 0xFF) : -1, channels = selected >= 0 ? selected >> 8 : 0;
    const int delay = delay_.load(std::memory_order_relaxed);
    const int offset = std::max(offsetFramesOf(values_[kOffset].load(std::memory_order_relaxed)), -delay);
    if (BridgeClient* client = client_.get())
        client->read(source, start, offset, out, outCh, n, shm_detail::monotonicNs());
    else
        for (int c = 0; c < outCh; ++c) std::fill_n(out[c], n, 0.0f);

    if (outCh == 2) {
        if (channels == 1) {
            std::copy_n(out[0], n, out[1]);   // a mono source on both sides
        } else if (values_[kMono].load(std::memory_order_relaxed) >= 0.5) {
            for (int i = 0; i < n; ++i) out[0][i] = out[1][i] = (out[0][i] + out[1][i]) * 0.5f;
        }
    }

    // Gain: from the last block's value to this one's over the block, so a turn of the knob does not click.
    const float target = float(gainOf(values_[kGain].load(std::memory_order_relaxed)));
    const float from = gain_, step = (target - from) / float(n);
    bool silent = true;
    for (int c = 0; c < outCh; ++c)
        for (int i = 0; i < n; ++i) {
            out[c][i] *= from == target ? target : from + step * float(i + 1);
            silent = silent && out[c][i] == 0.0f;
        }
    gain_ = target;
    bus.silenceFlags = silent ? (bus.numChannels >= 64 ? ~uint64{0} : (uint64{1} << bus.numChannels) - 1) : 0;
    return kResultOk;
}

// Every knob as a value only (the host's automation, MCP's set_parameter): the worker acts on Device and Source within
// a tick, as on a turn; process() reads the rest directly. Status is not taken (its value stays 0).
void Receiver::readParameterChanges(IParameterChanges* changes) {
    const int32 n = changes ? changes->getParameterCount() : 0;
    for (int32 i = 0; i < n; ++i) {
        IParamValueQueue* queue = changes->getParameterData(i);
        const int32 points = queue ? queue->getPointCount() : 0;
        if (points <= 0 || queue->getParameterId() >= kNumParams || queue->getParameterId() == kStatus) continue;
        int32 offset = 0;
        ParamValue value = 0.0;
        if (queue->getPoint(points - 1, offset, value) == kResultOk)
            values_[queue->getParameterId()].store(clampUnit(value), std::memory_order_relaxed);
    }
}

// --- the worker ----------------------------------------------------------------------------------------------------

void Receiver::work() {
    std::unique_lock lock(mutex_);
    int tick = 0, lastAttach = -kRetryTicks;
    while (!stop_) {
        if (!attachNow_) wake_.wait_for(lock, kTick, [&] { return stop_ || attachNow_; });
        if (stop_) break;
        ++tick;
        if (tick % kRescanTicks == 0) {
            lock.unlock();
            std::vector<DeviceEntry> found = findDevices(shmDir_);
            lock.lock();
            mergeDevices(found);
        }
        applyKnobs();   // values that came through process()

        const std::string serial = wantedSerial();
        const bool changed = !attached_ || serial != attachedSerial_;
        // No mapping (the segment was missing, even with "not connected" from a live bridged): keep looking.
        const bool retry = (!client_->mapped() || needsAttach(client_->status(shm_detail::monotonicNs()))) &&
                           tick - lastAttach >= kRetryTicks;
        if (attachNow_ || changed || retry) {
            attachNow_ = false;
            lastAttach = tick;
            attaching_ = true;
            lock.unlock();
            client_->attach(serial);   // may wait briefly for a read() in progress to leave the old mapping
            std::vector<SourceInfo> found = client_->sources();
            lock.lock();
            attaching_ = false;
            attached_ = true;
            if (serial != attachedSerial_) attachedSerial_ = serial;
            sources_ = std::move(found);
            if (wantedSerial() == serial) {   // else the knob moved meanwhile: the next round attaches again
                resolveSource();
                userChangedDevice_ = false;
            }
        }
        updateLatency();

        if (ProcessClock::isPublisher(id_) && (tick % kClockTicks == 0 || !ClockShare::instance().attached())) {
            const std::string dir = shmDir_;
            lock.unlock();
            ProcessClock::attachIfPublisher(id_, dir);
            lock.lock();
        }
    }
}

// --- with mutex_ ---------------------------------------------------------------------------------------------------

std::string Receiver::wantedSerial() const {
    const size_t pos = size_t(stepOf(values_[kDevice].load(), kDeviceSteps));
    return pos < devices_.size() ? devices_[pos].serial : "";
}

void Receiver::mergeDevices(const std::vector<DeviceEntry>& found) {
    for (const DeviceEntry& d : found) {
        auto it = std::find_if(devices_.begin(), devices_.end(), [&](const DeviceEntry& e) { return e.serial == d.serial; });
        if (it != devices_.end()) {
            if (!d.name.empty()) it->name = d.name;
        } else if (devices_.size() < size_t(kMaxDevices)) {
            devices_.push_back(d);
        }
    }
}

// The Device and Source knobs as the host or the automation left them: act on a value not acted on yet.
void Receiver::applyKnobs() {
    const bool repeat = shm_detail::monotonicNs() < restoredUntilNs_;
    const double device = values_[kDevice].load();
    if (device != appliedDevice_ && repeat) {
        keepKnob(kDevice, appliedDevice_);
    } else if (device != appliedDevice_) {
        appliedDevice_ = device;
        if (wantedSerial() != attachedSerial_) {
            userChangedDevice_ = true;
            selected_.store(-1);   // nothing from the old device's mapping meanwhile
            attachNow_ = true;
            wake_.notify_all();
        }
    }
    const double source = values_[kSource].load();
    if (source != appliedSource_ && repeat) {
        keepKnob(kSource, appliedSource_);
    } else if (source != appliedSource_) {
        appliedSource_ = source;
        const size_t pos = size_t(stepOf(source, kSourceSteps));
        if (pos < sources_.size() && wantedSerial() == attachedSerial_ && attaching_) {
            // The worker may be attaching another device right now: its list is not sources_. Pick by name after
            // the next attach, nothing meanwhile.
            wantedSource_ = sources_[pos].name;
            selected_.store(-1);
            attachNow_ = true;
            wake_.notify_all();
        } else if (pos < sources_.size() && wantedSerial() == attachedSerial_) {
            wantedSource_ = sources_[pos].name;
            selected_.store(int(pos) | sources_[pos].channels << 8, std::memory_order_release);
        } else if (pos >= sources_.size()) {
            wantedSource_.clear();
            selected_.store(-1);
        }
    }
}

// After an attach: the wanted source's place in this device's list, and the knob moved there. Not found: silence, and
// the name is kept (a project's source may come back with the device); after the user changed the device, the first
// source instead. Nothing chosen yet: the knob's place.
void Receiver::resolveSource() {
    int found = -1;
    for (size_t i = 0; i < sources_.size(); ++i)
        if (wantedSource_ == sources_[i].name) found = int(i);
    if (wantedSource_.empty() || (found < 0 && userChangedDevice_)) {
        const size_t pos = wantedSource_.empty() ? size_t(stepOf(values_[kSource].load(), kSourceSteps)) : 0;
        if (pos < sources_.size()) {
            found = int(pos);
            wantedSource_ = sources_[pos].name;
        }
    }
    if (found < 0) {
        selected_.store(-1);
        return;
    }
    selected_.store(found | sources_[size_t(found)].channels << 8, std::memory_order_release);
    moveKnob(kSource, normalizedOf(found, kSourceSteps));
}

void Receiver::moveKnob(ParamID id, double value) {
    if (values_[id].load() != value) valuesMoved_ = true;
    values_[id].store(value);
    if (id == kDevice) appliedDevice_ = value;
    if (id == kSource) appliedSource_ = value;
    SingleComponentEffect::setParamNormalized(id, value);
}

// The delay read fresh from the client (any thread may), so a knob turned just after an attach sees it.
// A value the host set that is not taken: back to the one in use, and the host reads it again.
void Receiver::keepKnob(ParamID id, double value) {
    values_[id].store(value);
    SingleComponentEffect::setParamNormalized(id, value);
    valuesMoved_ = true;
}

void Receiver::updateLatency() {
    if (client_) delay_.store(client_->delayFrames());
    const int delay = delay_.load();
    const int offset = std::max(offsetFramesOf(values_[kOffset].load()), -delay);
    latency_.store(values_[kReport].load() >= 0.5 ? uint32_t(std::max(0, delay + offset)) : 0);
}

Receiver::HostCalls Receiver::pending() {
    HostCalls calls;
    if (const uint32_t latency = latency_.load(); latency != toldLatency_) {
        toldLatency_ = latency;
        calls.restart |= kLatencyChanged;
    }
    if (valuesMoved_ && !telling_) {   // while it is being told, the host may set values again: no second call
        valuesMoved_ = false;
        calls.restart |= kParamValuesChanged;
    }
    return calls;
}

// Without mutex_: the host may call back at once.
void Receiver::tell(const HostCalls& calls) {
    if (!calls.restart) return;
    const IPtr<IComponentHandler> handler = componentHandler;
    if (!handler) return;
    const auto telling = [&](bool now) {
        const std::lock_guard lock(mutex_);
        telling_ = now;
    };
    telling(true);
    handler->restartComponent(calls.restart);
    telling(false);
}

// --- the controller side -------------------------------------------------------------------------------------------

tresult PLUGIN_API Receiver::getParameterInfo(int32 index, ParameterInfo& info) {
    return guarded([&] {
        const std::lock_guard lock(mutex_);
        return SingleComponentEffect::getParameterInfo(index, info);
    });
}

ParamValue PLUGIN_API Receiver::getParamNormalized(ParamID id) { return id < kNumParams ? values_[id].load() : 0.0; }

tresult PLUGIN_API Receiver::setParamNormalized(ParamID id, ParamValue value) {
    return guarded([&]() -> tresult {
        if (id >= kNumParams) return kResultFalse;
        HostCalls calls;
        {
            const std::lock_guard lock(mutex_);
            if (id == kStatus) {
                // Only a text: a value the host sets (a turn, automation) is put back, and the host reads it again.
                if (clampUnit(value) != specOf(kStatus).def) keepKnob(kStatus, specOf(kStatus).def);
            } else {
                values_[id].store(clampUnit(value));
                SingleComponentEffect::setParamNormalized(id, clampUnit(value));
            }
            applyKnobs();
            updateLatency();
            calls = pending();
        }
        tell(calls);
        return kResultTrue;
    });
}

tresult PLUGIN_API Receiver::getParamStringByValue(ParamID id, ParamValue value, String128 string) {
    return guarded([&]() -> tresult {
        if (id >= kNumParams) return kResultFalse;
        std::string text;
        {
            const std::lock_guard lock(mutex_);
            switch (id) {
                case kDevice: {
                    const size_t pos = size_t(stepOf(value, kDeviceSteps));
                    text = pos >= devices_.size() ? "-" : devices_[pos].name.empty() ? devices_[pos].serial
                                                                                     : devices_[pos].name;
                    break;
                }
                case kSource: {
                    const size_t pos = size_t(stepOf(value, kSourceSteps));
                    text = pos < sources_.size() ? sources_[pos].name : "-";
                    break;
                }
                case kMono: text = value >= 0.5 ? "Mono" : "Stereo"; break;
                case kGain: text = gainText(value); break;
                case kOffset: {
                    // What applies: never below -delay once the delay is known.
                    const int delay = delay_.load();
                    const int frames = offsetFramesOf(value);
                    text = msText(delay > 0 ? std::max(frames, -delay) : frames, rate_.load());
                    break;
                }
                case kReport: text = value >= 0.5 ? "On" : "Off"; break;
                case kStatus: text = BridgeClient::statusText(client_ ? client_->status(shm_detail::monotonicNs())
                                                                      : BridgeClient::Status::NotInstalled);
                              break;
            }
        }
        // Never restartComponent from here: a host may ask for a text from any thread (a display's, say). What the
        // worker found is told at the next setParamNormalized, setState or setActive, all on the host's main thread.
        UString(string, 128).fromAscii(text.c_str());
        return kResultOk;
    });
}

tresult PLUGIN_API Receiver::setState(IBStream* state) {
    return guarded([&]() -> tresult {
        if (!state) return kResultFalse;
        std::vector<uint8_t> bytes(kMaxStateBytes);
        size_t have = 0;
        for (int32 got = 1; got > 0 && have < bytes.size();) {   // a host may hand it over in pieces
            got = 0;
            state->read(bytes.data() + have, int32(bytes.size() - have), &got);
            have += size_t(std::max<int32>(0, got));
        }
        SavedState s;
        if (!decodeState(std::span<const uint8_t>(bytes.data(), have), s)) return kResultFalse;
        HostCalls calls;
        {
            const std::lock_guard lock(mutex_);
            size_t pos = 0;
            if (!s.serial.empty()) {
                auto it = std::find_if(devices_.begin(), devices_.end(),
                                       [&](const DeviceEntry& e) { return e.serial == s.serial; });
                if (it == devices_.end()) {
                    // Not there now: it gets a place of its own (the last one if all are taken).
                    if (devices_.size() == size_t(kMaxDevices)) devices_.pop_back();
                    devices_.push_back({s.serial, ""});
                    it = devices_.end() - 1;
                }
                pos = size_t(it - devices_.begin());
            }
            moveKnob(kDevice, normalizedOf(int(pos), kDeviceSteps));
            moveKnob(kMono, s.mono ? 1.0 : 0.0);
            moveKnob(kGain, s.gain);
            moveKnob(kOffset, s.offset);
            moveKnob(kReport, s.report ? 1.0 : 0.0);
            wantedSource_ = s.source;
            userChangedDevice_ = false;
            restoredUntilNs_ = shm_detail::monotonicNs() + kRepeatNs;
            // An attach in progress (the worker runs it unlocked) may be to another serial: then sources_ is not the
            // list of the mapping that comes, and no index of it may play. Resolved by name after the next attach.
            if (attached_ && !attaching_ && attachedSerial_ == wantedSerial()) {
                resolveSource();
            } else {
                selected_.store(-1);
                attachNow_ = true;
                wake_.notify_all();
            }
            updateLatency();
            valuesMoved_ = true;
            calls = pending();
        }
        tell(calls);
        return kResultOk;
    });
}

tresult PLUGIN_API Receiver::getState(IBStream* state) {
    return guarded([&]() -> tresult {
        if (!state) return kResultFalse;
        SavedState s;
        {
            const std::lock_guard lock(mutex_);
            s.serial = wantedSerial();
            s.source = wantedSource_;
        }
        s.mono = values_[kMono].load() >= 0.5;
        s.gain = values_[kGain].load();
        s.offset = values_[kOffset].load();
        s.report = values_[kReport].load() >= 0.5;
        const std::vector<uint8_t> bytes = encodeState(s);
        int32 written = 0;
        return state->write(const_cast<uint8_t*>(bytes.data()), int32(bytes.size()), &written) == kResultOk &&
                       written == int32(bytes.size())
                   ? kResultOk
                   : kResultFalse;
    });
}

} // namespace bridge::receiver
