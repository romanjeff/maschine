// See AlsaBackend.h.
#include "daemon/AlsaBackend.h"

#include "daemon/Log.h"
#include "daemon/ObDevices.h"
#include "daemon/Realtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace bridge {

// ---------------------------------------------------------------------------------------------------------------
// Sample formats

int sampleBytes(SampleFormat f) {
    switch (f) {
    case SampleFormat::S16_LE: return 2;
    case SampleFormat::S24_3LE: return 3;
    case SampleFormat::S24_LE: return 4;
    case SampleFormat::S32_LE: return 4;
    }
    return 4;
}

const char* sampleFormatName(SampleFormat f) {
    switch (f) {
    case SampleFormat::S16_LE: return "S16_LE";
    case SampleFormat::S24_3LE: return "S24_3LE";
    case SampleFormat::S24_LE: return "S24_LE";
    case SampleFormat::S32_LE: return "S32_LE";
    }
    return "?";
}

namespace {

int sampleBits(SampleFormat f) { return f == SampleFormat::S16_LE ? 16 : f == SampleFormat::S32_LE ? 32 : 24; }

// One float to the format's integer: in double (so +1.0 of S32 cannot overflow), rounded half away from zero,
// clamped; NaN is 0.
int32_t toInt(float x, int bits) {
    if (std::isnan(x)) return 0;
    const double scale = double(int64_t(1) << (bits - 1));
    const double hi = scale - 1.0, lo = -scale;
    double v = std::round(double(x) * scale);
    v = std::min(std::max(v, lo), hi);
    return int32_t(int64_t(v));
}

} // namespace

void decodeSamples(SampleFormat f, const uint8_t* in, float* out, size_t n) {
    const int bits = sampleBits(f);
    const float scale = 1.0f / float(int64_t(1) << (bits - 1));
    switch (f) {
    case SampleFormat::S16_LE:
        for (size_t i = 0; i < n; ++i, in += 2) out[i] = float(int16_t(uint16_t(in[0] | (in[1] << 8)))) * scale;
        break;
    case SampleFormat::S24_3LE:
    case SampleFormat::S24_LE: {
        const size_t step = size_t(sampleBytes(f));
        for (size_t i = 0; i < n; ++i, in += step) {
            const uint32_t u = uint32_t(in[0]) | uint32_t(in[1]) << 8 | uint32_t(in[2]) << 16;
            out[i] = float(int32_t(u << 8) >> 8) * scale;   // sign from bit 23
        }
        break;
    }
    case SampleFormat::S32_LE:
        for (size_t i = 0; i < n; ++i, in += 4) {
            const uint32_t u = uint32_t(in[0]) | uint32_t(in[1]) << 8 | uint32_t(in[2]) << 16 | uint32_t(in[3]) << 24;
            out[i] = float(double(int32_t(u)) / 2147483648.0);
        }
        break;
    }
}

void encodeSamples(SampleFormat f, const float* in, uint8_t* out, size_t n) {
    const int bits = sampleBits(f), bytes = sampleBytes(f);
    for (size_t i = 0; i < n; ++i, out += bytes) {
        const uint32_t v = uint32_t(toInt(in[i], bits));
        out[0] = uint8_t(v);
        out[1] = uint8_t(v >> 8);
        if (bytes >= 3) out[2] = uint8_t(v >> 16);
        if (bytes == 4) out[3] = uint8_t(v >> 24);   // S24_LE: the sign extension; S32_LE: the top byte
    }
}

const char* alsaStatusName(AlsaPcm::Status s) {
    switch (s) {
    case AlsaPcm::Status::Ok: return "ok";
    case AlsaPcm::Status::Again: return "nothing yet";
    case AlsaPcm::Status::Xrun: return "xrun";
    case AlsaPcm::Status::Suspended: return "suspended";
    case AlsaPcm::Status::Gone: return "device gone";
    case AlsaPcm::Status::Failed: return "failed";
    }
    return "?";
}

// ---------------------------------------------------------------------------------------------------------------
// The back end

namespace {

double monotonicSeconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// `playback`: whether playback was asked for (else the open has none, whatever the probe saw).
bool sameSetup(const AlsaPcm::Setup& got, const AlsaPcm::Setup& probed, bool playback) {
    return got.capture.channels == probed.capture.channels && got.capture.format == probed.capture.format &&
           (!playback || (got.playback.channels == probed.playback.channels &&
                          (got.playback.channels == 0 || got.playback.format == probed.playback.format))) &&
           got.rate == probed.rate && got.period_frames == probed.period_frames;
}

} // namespace

AlsaBackend::AlsaBackend(DeviceDescription desc, AlsaPcm::Request request, AlsaPcm::Setup setup,
                         std::unique_ptr<AlsaPcm> pcm, Hooks hooks)
    : desc_(std::move(desc)), request_(std::move(request)), setup_(setup), pcm_(std::move(pcm)),
      hooks_(std::move(hooks)) {
    if (!hooks_.clock) hooks_.clock = monotonicSeconds;
    // The fixed size of every later open: the probe's.
    request_.capture_channels = setup_.capture.channels;
    request_.playback_channels = setup_.playback.channels;
    prefill_ = prefillFrames(setup_);
    const size_t period = size_t(std::max(setup_.period_frames, 1));
    inBytes_.assign(period * size_t(setup_.capture.channels) * size_t(sampleBytes(setup_.capture.format)), 0);
    inFrames_.assign(period * size_t(setup_.capture.channels), 0.0f);
    outBytes_.assign(period * size_t(setup_.playback.channels) * size_t(sampleBytes(setup_.playback.format)), 0);
    outFrames_.assign(period * size_t(setup_.playback.channels), 0.0f);
}

AlsaBackend::~AlsaBackend() { stop(); }

// The buffer less one period: right after a wake-up (capture has one period, so playback has played one) playback
// still holds buffer - 2 periods, so the I/O thread may be that late before playback underruns. With 2 periods of
// prefill that margin was one period (1 ms), and a playback underrun stops linked capture too (review F1). The
// period left free takes up the jitter between the capture and playback pointers, so the top-ups rarely find
// playback full.
int AlsaBackend::prefillFrames(const AlsaPcm::Setup& s) {
    return std::max(s.buffer_frames - s.period_frames, s.period_frames);
}

void AlsaBackend::logf(const char* fmt, ...) {
    char text[240];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (hooks_.log) hooks_.log(text);
    else if (Log* l = Log::global()) l->rt("%s", text);
}

bool AlsaBackend::start(Callbacks cb, std::string& why) {
    if (started_.load() || stopping_.load()) { why = "already started"; return false; }
    cb_ = std::move(cb);
    // Playback only for a consumer that sends something: an open playback that nobody feeds can still underrun,
    // and that stops (linked) or restarts capture (review F1). DeviceEngine in Part 1 gives no wantPlayback.
    request_.playback = bool(cb_.wantPlayback);
    nextAttempt_ = hooks_.clock();   // the first attempt at once
    started_ = true;
    if (!hooks_.manual) thread_ = std::thread([this] { threadMain(); });
    return true;
}

void AlsaBackend::stop() {
    if (!started_.load() || stopping_.exchange(true)) return;
    {
        std::lock_guard<std::mutex> l(waitMutex_);   // so a thread about to wait sees stopping_
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
    running_ = false;
    pcm_->close();
}

void AlsaBackend::poll() {
    if (hooks_.manual && started_.load() && !stopping_.load()) step(false);
}

void AlsaBackend::threadMain() {
    std::string why;
    if (setRealtime(kUsbPriority, why)) logf("ALSA thread: SCHED_FIFO %d", kUsbPriority);
    else logf("ALSA thread: %s; running at normal priority", why.c_str());
    while (!stopping_.load(std::memory_order_relaxed)) step(true);
}

void AlsaBackend::step(bool may_wait) {
    if (!running_.load(std::memory_order_relaxed)) {
        const double now = hooks_.clock();
        if (now >= nextAttempt_) {
            attempt();
        } else if (may_wait) {
            const double wait = std::min(nextAttempt_ - now, 1.0);
            std::unique_lock<std::mutex> l(waitMutex_);
            wake_.wait_for(l, std::chrono::duration<double>(wait), [this] { return stopping_.load(); });
        }
        return;
    }
    io(may_wait);
}

void AlsaBackend::attempt() {
    attempts_.fetch_add(1, std::memory_order_relaxed);
    AlsaPcm::Setup got;
    std::string why;
    AlsaPcm::Status st = pcm_->open(request_, got, why);
    if (st != AlsaPcm::Status::Ok) { fail(st, why.c_str()); return; }
    if (!sameSetup(got, setup_, request_.playback)) {
        // The description (and with it the segment) is fixed: a device that now opens differently is not served.
        fail(AlsaPcm::Status::Failed, "the device's streams changed since bridged first opened it (restart bridged)");
        return;
    }
    st = pcm_->start(prefill_);
    if (st != AlsaPcm::Status::Ok) { fail(st, "starting the streams"); return; }

    const double now = hooks_.clock();
    playbackOpen_ = got.playback.channels > 0;
    running_ = true;
    streamStart_ = lastData_ = now;
    char play[64] = "";
    if (playbackOpen_)
        snprintf(play, sizeof play, ", playback %d ch, %s", got.playback.channels,
                 got.linked ? "linked" : "not linked");
    else if (setup_.playback.channels > 0)
        snprintf(play, sizeof play, ", playback not opened (unused)");
    logf("streaming: %s, capture %d ch %s at %.0f Hz, period %d frames, buffer %d%s%s", desc_.name.c_str(),
         setup_.capture.channels, sampleFormatName(setup_.capture.format), setup_.rate, setup_.period_frames,
         setup_.buffer_frames, play, attempts_.load() > 1 ? " (after failed attempts)" : "");
    lastLogged_ = -1;
    if (!connected_) {
        connected_ = true;
        if (cb_.connection) cb_.connection(true);
    }
}

void AlsaBackend::fail(AlsaPcm::Status st, const char* why) {
    const bool wasRunning = running_.exchange(false);
    pcm_->close();
    const double now = hooks_.clock();
    // A stream that ran long enough ends the episode of failures: start again at the short wait.
    if (wasRunning && now - streamStart_ >= kStableSeconds) retryWait_ = kFirstRetrySeconds;
    nextAttempt_ = now + retryWait_;
    const double waited = retryWait_;
    retryWait_ = std::min(retryWait_ * 2.0, kMaxRetrySeconds);
    if (connected_) {
        connected_ = false;
        if (cb_.connection) cb_.connection(false);
    }
    if (lastLogged_ == int(st)) return;   // the same failure again: already said
    lastLogged_ = int(st);
    if (st == AlsaPcm::Status::Gone)
        logf("device gone (%s); not connected, trying again in %.0f s", why, waited);
    else
        logf("cannot run the stream (%s: %s); not connected, trying again in %.0f s", alsaStatusName(st), why,
             waited);
}

bool AlsaBackend::handle(AlsaPcm::Status st, const char* what) {
    if (st == AlsaPcm::Status::Xrun || st == AlsaPcm::Status::Suspended) {
        const double now = hooks_.clock();
        const uint64_t n = xruns_.fetch_add(1, std::memory_order_relaxed) + 1;
        if (now - lastXrun_ >= kXrunEpisodeSeconds)
            logf("xrun (%s while %s, %llu so far); recovered in place, still connected", alsaStatusName(st), what,
                 (unsigned long long)n);
        lastXrun_ = now;
        const AlsaPcm::Status r = pcm_->recover(st, prefill_);
        if (r == AlsaPcm::Status::Ok) return true;
        fail(r, "recovering from an xrun");
        return false;
    }
    fail(st, what);
    return false;
}

void AlsaBackend::io(bool may_wait) {
    const AlsaPcm::Status ready = pcm_->wait(may_wait ? kWaitMs : 0);
    if (ready != AlsaPcm::Status::Ok && ready != AlsaPcm::Status::Again) {
        handle(ready, "waiting for capture");
        return;
    }
    const bool gotData = ready == AlsaPcm::Status::Ok && readRounds();
    if (!running_.load(std::memory_order_relaxed) || gotData) return;   // an error closed it, or data came
    // Nothing came: whether wait() timed out or said ready and read() then gave nothing (review F2), the stall rule
    // applies, and the thread does not spin on a ready-but-empty capture.
    if (hooks_.clock() - lastData_ > kStallSeconds) {
        fail(AlsaPcm::Status::Failed, "no capture data for 2 s");
        return;
    }
    if (may_wait && ready == AlsaPcm::Status::Ok) {
        std::unique_lock<std::mutex> l(waitMutex_);
        wake_.wait_for(l, std::chrono::milliseconds(kEmptyReadPauseMs), [this] { return stopping_.load(); });
    }
}

bool AlsaBackend::readRounds() {
    AlsaPcm::Status st;
    bool any = false;
    const int cch = setup_.capture.channels, pch = playbackOpen_ ? setup_.playback.channels : 0;
    // A few periods at most per round, so that stop() is seen soon even on a PCM that never runs dry (null).
    for (int round = 0; round < 4; ++round) {
        int got = 0;
        double now = 0.0;
        bool hw = false;
        st = pcm_->read(inBytes_.data(), setup_.period_frames, got, now, hw);
        if (st == AlsaPcm::Status::Again || (st == AlsaPcm::Status::Ok && got <= 0)) break;
        if (st != AlsaPcm::Status::Ok) { handle(st, "reading capture"); return any; }
        any = true;
        lastData_ = hooks_.clock();
        (hw ? hwStamps_ : fallbackStamps_).fetch_add(1, std::memory_order_relaxed);
        decodeSamples(setup_.capture.format, inBytes_.data(), inFrames_.data(), size_t(got) * size_t(cch));
        if (cb_.captured) cb_.captured(inFrames_.data(), got, now);

        if (pch > 0) {
            int filled = cb_.wantPlayback ? cb_.wantPlayback(outFrames_.data(), got, now) : 0;
            filled = std::min(std::max(filled, 0), got);
            std::fill(outFrames_.begin() + ptrdiff_t(filled) * pch, outFrames_.begin() + ptrdiff_t(got) * pch, 0.0f);
            encodeSamples(setup_.playback.format, outFrames_.data(), outBytes_.data(), size_t(got) * size_t(pch));
            int written = 0;
            st = pcm_->write(outBytes_.data(), got, written);
            // Again (playback full): those frames are dropped; capture is the clock, playback follows it.
            if (st != AlsaPcm::Status::Ok && st != AlsaPcm::Status::Again) {
                handle(st, "writing playback");
                break;
            }
        }
    }
    return any;
}

// ---------------------------------------------------------------------------------------------------------------

unsigned chooseAlsaRate(const std::function<bool(unsigned)>& offered) {
    for (unsigned r : {48000u, 96000u, 88200u, 64000u, 44100u, 32000u, 24000u, 22050u, 16000u, 11025u, 8000u})
        if (offered(r)) return r;
    return 0;
}

AlsaPcm::Request alsaRequest(Profile p) {
    AlsaPcm::Request r;
    r.period_us = p == Profile::Safe ? 2000 : 1000;
    r.periods = 4;
    return r;
}

DeviceDescription alsaDescribe(const UsbDeviceInfo& u, const AlsaPcm::Setup& s) {
    DeviceDescription d;
    if (!u.product.empty()) {
        d.name = u.product;
    } else {
        char b[32];
        snprintf(b, sizeof b, "USB audio %04x:%04x", unsigned(u.vid), unsigned(u.pid));
        d.name = b;
    }
    d.serial = u.serial;
    d.rate = s.rate;
    d.transfer_frames = s.period_frames;
    auto pairs = [](const char* prefix, int channels, std::vector<SourceInfo>& out) {
        for (int c = 0; c < channels; c += 2) {
            SourceInfo info{};
            if (c + 1 < channels) snprintf(info.name, sizeof info.name, "%s %d-%d", prefix, c + 1, c + 2);
            else snprintf(info.name, sizeof info.name, "%s %d", prefix, c + 1);
            info.channels = uint8_t(c + 1 < channels ? 2 : 1);
            out.push_back(info);
        }
    };
    pairs("Input", s.capture.channels, d.sources);
    pairs("Output", s.playback.channels, d.destinations);
    return d;
}

std::unique_ptr<AlsaBackend> makeAlsaBackend(const UsbDeviceInfo& u, const AlsaPcm::Request& req,
                                             std::unique_ptr<AlsaPcm> pcm, AlsaBackend::Hooks hooks) {
    auto say = [&](const std::string& line) {
        if (hooks.log) hooks.log(line.c_str());
        else if (Log* l = Log::global()) l->line("%s", line.c_str());
    };
    const std::string who = u.product.empty() ? std::string("the device") : "\"" + u.product + "\"";
    AlsaPcm::Setup setup;
    std::string why;
    const AlsaPcm::Status st = pcm->open(req, setup, why);
    pcm->close();
    if (st != AlsaPcm::Status::Ok) {
        say("cannot open " + who + " through ALSA (" + alsaStatusName(st) + ": " + why + ")");
        return nullptr;
    }
    if (setup.capture.channels <= 0) {
        say(who + " has no capture stream; not served");
        return nullptr;
    }
    if (setup.capture.channels > AlsaPcm::Request::kMaxCaptureChannels ||
        setup.playback.channels > AlsaPcm::Request::kMaxPlaybackChannels) {
        say(who + " has more channels than a segment holds; not served");
        return nullptr;
    }
    return std::make_unique<AlsaBackend>(alsaDescribe(u, setup), req, setup, std::move(pcm), std::move(hooks));
}

std::unique_ptr<Backend> makeAlsaBackend(const UsbDeviceInfo& u, Profile profile, std::unique_ptr<AlsaPcm> pcm,
                                         AlsaBackend::Hooks hooks) {
    return makeAlsaBackend(u, alsaRequest(profile), std::move(pcm), std::move(hooks));
}

bool classCompliantServes(const UsbDeviceInfo& u) {
    if (!u.has_audio_streaming || maschineOwnAudio(u)) return false;   // Maschine's own interface: never ours
    if (u.vid == kElektronVid && obServes(u)) return false;   // Overbridge mode: the Overbridge back end's
    return true;
}

} // namespace bridge
