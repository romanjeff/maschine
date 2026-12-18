// See AlsaPcmLib.h.
#include "daemon/AlsaPcmLib.h"

#include "daemon/Log.h"
#include "daemon/UsbSysfs.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <thread>
#include <time.h>

// alsa-lib's <alsa/error.h> declares snd_lib_error_set_local after its extern "C" block has closed (1.2.6 and 1.2.11
// alike), so in C++ that declaration names a mangled symbol that does not exist. This is the same function under
// its real (C) symbol name.
extern "C" snd_local_error_handler_t bridge_snd_lib_error_set_local(snd_local_error_handler_t)
    __asm__("snd_lib_error_set_local");

namespace bridge {

namespace {

snd_pcm_format_t toAlsa(SampleFormat f) {
    switch (f) {
    case SampleFormat::S16_LE: return SND_PCM_FORMAT_S16_LE;
    case SampleFormat::S24_3LE: return SND_PCM_FORMAT_S24_3LE;
    case SampleFormat::S24_LE: return SND_PCM_FORMAT_S24_LE;
    case SampleFormat::S32_LE: return SND_PCM_FORMAT_S32_LE;
    }
    return SND_PCM_FORMAT_UNKNOWN;
}

double monoNow() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return double(ts.tv_sec) + double(ts.tv_nsec) * 1e-9;
}

std::string alsaError(const std::string& what, int e) { return what + ": " + snd_strerror(e); }

// alsa-lib's own error messages (review F3): into bridged's log (rt(): this can run on the I/O thread), else to
// stderr as alsa-lib's default does. Without it they would bypass the log.
//
// Installed with snd_lib_error_set_local (thread-local, for the duration of each AlsaLibPcm call), not with
// snd_lib_error_set_handler: a global handler also receives alsa-lib's debug messages (SNDMSG, which the default
// handler shows only with LIBASOUND_DEBUG set), e.g. "invalid frames 0" from the file plug-in on every read, and
// would flood the log. The local one gets only what alsa-lib's default handler would print.
void alsaLibError(const char* file, int line, const char* function, int err, const char* fmt, va_list ap)
    __attribute__((format(printf, 5, 0)));
void alsaLibError(const char* file, int line, const char* function, int err, const char* fmt, va_list ap) {
    char text[200];
    vsnprintf(text, sizeof text, fmt, ap);
    const char* why = err ? snd_strerror(err) : "";
    if (Log* l = Log::global())
        l->rt("ALSA lib %s: %s%s%s", function ? function : "?", text, err ? ": " : "", why);
    else
        fprintf(stderr, "ALSA lib %s:%d:(%s) %s%s%s\n", file ? file : "?", line, function ? function : "?", text,
                err ? ": " : "", why);
}

struct HwParams {
    snd_pcm_hw_params_t* p = nullptr;
    HwParams() { snd_pcm_hw_params_malloc(&p); }
    ~HwParams() { if (p) snd_pcm_hw_params_free(p); }
};

struct SwParams {
    snd_pcm_sw_params_t* p = nullptr;
    SwParams() { snd_pcm_sw_params_malloc(&p); }
    ~SwParams() { if (p) snd_pcm_sw_params_free(p); }
};

struct Granted {
    AlsaPcm::Direction dir;
    unsigned rate = 0;
    snd_pcm_uframes_t period = 0, buffer = 0;
};

// One stream's hw params. fixed_rate / want_period > 0: that rate exactly, that period (nearest); else the rate rule
// of R48 and the request's period.
int configureHw(snd_pcm_t* pcm, const AlsaPcm::Request& req, int want_channels, int max_channels, unsigned fixed_rate,
                snd_pcm_uframes_t want_period, Granted& g, std::string& why) {
    HwParams hw;
    if (!hw.p) { why = "out of memory"; return -ENOMEM; }
    int e = snd_pcm_hw_params_any(pcm, hw.p);
    if (e < 0) { why = alsaError("no configuration", e); return e; }
    snd_pcm_hw_params_set_rate_resample(pcm, hw.p, 0);   // never ALSA's resampler (hw: has none anyway)
    e = snd_pcm_hw_params_set_access(pcm, hw.p, SND_PCM_ACCESS_RW_INTERLEAVED);
    if (e < 0) { why = alsaError("no interleaved access", e); return e; }

    bool haveFormat = false;
    for (SampleFormat f : req.formats) {
        if (snd_pcm_hw_params_test_format(pcm, hw.p, toAlsa(f)) == 0) {
            g.dir.format = f;
            haveFormat = true;
            break;
        }
    }
    if (!haveFormat) {
        why = "none of the sample formats S16_LE, S24_3LE, S24_LE, S32_LE (as asked) is offered";
        return -EINVAL;
    }
    e = snd_pcm_hw_params_set_format(pcm, hw.p, toAlsa(g.dir.format));
    if (e < 0) { why = alsaError("format", e); return e; }

    unsigned channels = unsigned(want_channels);
    if (want_channels <= 0) {
        unsigned most = 0;
        e = snd_pcm_hw_params_get_channels_max(hw.p, &most);
        if (e < 0) { why = alsaError("channels", e); return e; }
        channels = std::min(most, unsigned(max_channels));
    }
    e = snd_pcm_hw_params_set_channels(pcm, hw.p, channels);
    if (e < 0) { why = alsaError("channels " + std::to_string(channels), e); return e; }
    g.dir.channels = int(channels);

    unsigned rate = fixed_rate;
    if (rate == 0) {
        // R48: 48 kHz when offered, else the highest offered up to 96 kHz.
        rate = chooseAlsaRate([&](unsigned r) { return snd_pcm_hw_params_test_rate(pcm, hw.p, r, 0) == 0; });
        if (rate == 0) { why = "no sample rate up to 96 kHz is offered"; return -EINVAL; }
    }
    e = snd_pcm_hw_params_set_rate(pcm, hw.p, rate, 0);
    if (e < 0) { why = alsaError("rate " + std::to_string(rate), e); return e; }

    snd_pcm_uframes_t period = want_period;
    if (period == 0) period = snd_pcm_uframes_t(std::lround(double(rate) * req.period_us * 1e-6));
    int dir = 0;
    e = snd_pcm_hw_params_set_period_size_near(pcm, hw.p, &period, &dir);
    if (e < 0) { why = alsaError("period", e); return e; }
    snd_pcm_uframes_t buffer = period * snd_pcm_uframes_t(std::max(req.periods, 2));
    e = snd_pcm_hw_params_set_buffer_size_near(pcm, hw.p, &buffer);
    if (e < 0) { why = alsaError("buffer", e); return e; }
    e = snd_pcm_hw_params(pcm, hw.p);
    if (e < 0) { why = alsaError("hw params", e); return e; }

    snd_pcm_hw_params_get_period_size(hw.p, &g.period, &dir);
    snd_pcm_hw_params_get_buffer_size(hw.p, &g.buffer);
    snd_pcm_hw_params_get_rate(hw.p, &g.rate, &dir);
    return 0;
}

// Timestamps on CLOCK_MONOTONIC, one period wakes a waiter, started explicitly, xrun when the buffer runs over.
int configureSw(snd_pcm_t* pcm, snd_pcm_uframes_t period, snd_pcm_uframes_t buffer, std::string& why) {
    SwParams sw;
    if (!sw.p) { why = "out of memory"; return -ENOMEM; }
    int e = snd_pcm_sw_params_current(pcm, sw.p);
    if (e < 0) { why = alsaError("sw params", e); return e; }
    // A PCM that cannot time-stamp (a plug-in) is fine: read() then falls back to clock_gettime.
    snd_pcm_sw_params_set_tstamp_mode(pcm, sw.p, SND_PCM_TSTAMP_ENABLE);
    snd_pcm_sw_params_set_tstamp_type(pcm, sw.p, SND_PCM_TSTAMP_TYPE_MONOTONIC);
    snd_pcm_uframes_t boundary = 0;
    snd_pcm_sw_params_get_boundary(sw.p, &boundary);
    if ((e = snd_pcm_sw_params_set_avail_min(pcm, sw.p, period)) < 0 ||
        (e = snd_pcm_sw_params_set_start_threshold(pcm, sw.p, boundary)) < 0 ||
        (e = snd_pcm_sw_params_set_stop_threshold(pcm, sw.p, buffer)) < 0 || (e = snd_pcm_sw_params(pcm, sw.p)) < 0) {
        why = alsaError("sw params", e);
        return e;
    }
    return 0;
}

// alsa-lib's messages go to alsaLibError while it lives (on this thread).
struct ErrorsToLog {
    snd_local_error_handler_t prev;
    ErrorsToLog() : prev(bridge_snd_lib_error_set_local(alsaLibError)) {}
    ~ErrorsToLog() { bridge_snd_lib_error_set_local(prev); }
    ErrorsToLog(const ErrorsToLog&) = delete;
    ErrorsToLog& operator=(const ErrorsToLog&) = delete;
};

} // namespace

AlsaPcm::Status AlsaLibPcm::classify(int e) {
    if (e >= 0) return Status::Ok;
    switch (-e) {
    case EAGAIN: return Status::Again;
    case EPIPE: return Status::Xrun;
    case ESTRPIPE: return Status::Suspended;
    case ENODEV:
    case EBADFD:
    case ENOTTY:
    case ENXIO:
    case ENOENT:
    case ESHUTDOWN: return Status::Gone;
    default: return Status::Failed;
    }
}

AlsaLibPcm::AlsaLibPcm(Resolve resolve, std::string config_file)
    : resolve_(std::move(resolve)), configFile_(std::move(config_file)) {}

AlsaLibPcm::~AlsaLibPcm() { close(); }

int AlsaLibPcm::openPcm(snd_pcm_t** pcm, const std::string& name, bool capture) {
    const snd_pcm_stream_t stream = capture ? SND_PCM_STREAM_CAPTURE : SND_PCM_STREAM_PLAYBACK;
    if (config_) return snd_pcm_open_lconf(pcm, name.c_str(), stream, SND_PCM_NONBLOCK, config_);
    return snd_pcm_open(pcm, name.c_str(), stream, SND_PCM_NONBLOCK);
}

AlsaPcm::Status AlsaLibPcm::open(const Request& req, Setup& setup, std::string& why) {
    ErrorsToLog errors;
    close();
    Names n;
    if (!resolve_ || !resolve_(n, why)) return Status::Gone;
    if (!configFile_.empty()) {
        int e = snd_config_top(&config_);
        snd_input_t* in = nullptr;
        if (e >= 0) e = snd_input_stdio_open(&in, configFile_.c_str(), "r");
        if (e >= 0) {
            e = snd_config_load(config_, in);
            snd_input_close(in);
        }
        if (e < 0) {
            why = alsaError("ALSA configuration " + configFile_, e);
            close();
            return Status::Failed;
        }
    }

    Setup s;
    Granted cap;
    int e = openPcm(&cap_, n.capture, true);
    if (e < 0) {
        cap_ = nullptr;
        why = alsaError("capture " + n.capture, e);
        close();
        return classify(e);
    }
    std::string w;
    if ((e = configureHw(cap_, req, req.capture_channels, Request::kMaxCaptureChannels, 0, 0, cap, w)) < 0 ||
        (e = configureSw(cap_, cap.period, cap.buffer, w)) < 0) {
        why = "capture " + n.capture + ": " + w;
        close();
        return classify(e) == Status::Gone ? Status::Gone : Status::Failed;
    }
    s.capture = cap.dir;
    s.rate = cap.rate;
    s.period_frames = int(cap.period);
    s.buffer_frames = int(cap.buffer);

    if (req.playback && !n.playback.empty()) {
        e = openPcm(&play_, n.playback, false);
        if (e == -ENOENT) {
            play_ = nullptr;   // the card has no playback stream
        } else if (e < 0) {
            play_ = nullptr;
            why = alsaError("playback " + n.playback, e);
            close();
            return classify(e);
        } else {
            Granted pb;
            // The same rate and period as capture: playback follows the capture reads frame for frame.
            if ((e = configureHw(play_, req, req.playback_channels, Request::kMaxPlaybackChannels, cap.rate,
                                 cap.period, pb, w)) < 0 ||
                (e = configureSw(play_, pb.period, pb.buffer, w)) < 0) {
                why = "playback " + n.playback + ": " + w;
                close();
                return classify(e) == Status::Gone ? Status::Gone : Status::Failed;
            }
            s.playback = pb.dir;
            s.linked = snd_pcm_link(cap_, play_) == 0;
            silence_.assign(size_t(pb.buffer) * size_t(pb.dir.channels) * size_t(sampleBytes(pb.dir.format)), 0);
        }
    }
    setup_ = s;
    setup = s;
    return Status::Ok;
}

AlsaPcm::Status AlsaLibPcm::prefillAndStart(int prefill_frames) {
    if (play_) {
        const int bytesPerFrame = setup_.playback.channels * sampleBytes(setup_.playback.format);
        const int room = bytesPerFrame > 0 ? int(silence_.size()) / bytesPerFrame : 0;
        int left = std::min(prefill_frames, room);
        while (left > 0) {
            const snd_pcm_sframes_t n = snd_pcm_writei(play_, silence_.data(), snd_pcm_uframes_t(left));
            if (n < 0) return classify(int(n));
            if (n == 0) break;
            left -= int(n);
        }
    }
    int e = snd_pcm_start(cap_);   // linked: playback too
    if (e < 0) return classify(e);
    if (play_ && !setup_.linked) {
        e = snd_pcm_start(play_);
        if (e < 0) return classify(e);
    }
    return Status::Ok;
}

AlsaPcm::Status AlsaLibPcm::start(int prefill_frames) {
    ErrorsToLog errors;
    if (!cap_) return Status::Failed;
    return prefillAndStart(prefill_frames);
}

AlsaPcm::Status AlsaLibPcm::wait(int timeout_ms) {
    ErrorsToLog errors;
    if (!cap_) return Status::Failed;
    const int e = snd_pcm_wait(cap_, timeout_ms);
    if (e < 0) return classify(e);
    return e > 0 ? Status::Ok : Status::Again;
}

AlsaPcm::Status AlsaLibPcm::read(uint8_t* data, int frames, int& got, double& now, bool& hw) {
    ErrorsToLog errors;
    got = 0;
    hw = false;
    if (!cap_) return Status::Failed;
    snd_pcm_uframes_t avail = 0;
    snd_htimestamp_t ts{};
    const int te = snd_pcm_htimestamp(cap_, &avail, &ts);
    const snd_pcm_sframes_t n = snd_pcm_readi(cap_, data, snd_pcm_uframes_t(frames));
    if (n < 0) return classify(int(n));
    if (n == 0) return Status::Again;
    got = int(n);
    const double t = te == 0 ? double(ts.tv_sec) + double(ts.tv_nsec) * 1e-9 : 0.0;
    now = readTime(t, long(avail), long(n), setup_.rate, monoNow(), hw);
    return Status::Ok;
}

double AlsaLibPcm::readTime(double ts, long avail, long n, double rate, double wall, bool& hw) {
    hw = false;
    if (ts <= 0.0 || rate <= 0.0) return wall;
    const double t = ts + double(n - avail) / rate;
    if (std::fabs(t - wall) >= 1.0) return wall;
    hw = true;
    return std::min(t, wall);
}

AlsaPcm::Status AlsaLibPcm::write(const uint8_t* data, int frames, int& written) {
    ErrorsToLog errors;
    written = 0;
    if (!play_) return Status::Ok;
    const snd_pcm_sframes_t n = snd_pcm_writei(play_, data, snd_pcm_uframes_t(frames));
    if (n < 0) return classify(int(n));
    written = int(n);
    return Status::Ok;
}

AlsaPcm::Status AlsaLibPcm::recover(Status st, int prefill_frames) {
    ErrorsToLog errors;
    if (!cap_) return Status::Failed;
    if (st == Status::Suspended) {
        // Resume if the driver can (snd-usb-audio cannot: -ENOSYS), else start over below.
        int e = -EAGAIN;
        for (int i = 0; i < 50 && e == -EAGAIN; ++i) {
            e = snd_pcm_resume(cap_);
            if (e == -EAGAIN) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (e == 0 && (!play_ || setup_.linked || snd_pcm_resume(play_) == 0)) return Status::Ok;
    }
    // Linked streams stop and prepare together; doing both anyway is harmless (prepare from PREPARED is allowed).
    snd_pcm_drop(cap_);
    if (play_) snd_pcm_drop(play_);
    int e = snd_pcm_prepare(cap_);
    if (e < 0) return classify(e);
    if (play_ && (e = snd_pcm_prepare(play_)) < 0) return classify(e);
    return prefillAndStart(prefill_frames);
}

void AlsaLibPcm::close() {
    ErrorsToLog errors;
    if (cap_ && play_ && setup_.linked) snd_pcm_unlink(cap_);
    if (play_) snd_pcm_close(play_);
    if (cap_) snd_pcm_close(cap_);
    play_ = cap_ = nullptr;
    setup_ = Setup{};
    if (config_) snd_config_delete(config_);
    config_ = nullptr;
}

DeviceMatcher classCompliantMatcher(const std::string& sysfs_root) {
    DeviceMatcher m;
    m.kind = "class-compliant";
    m.matches = [](const UsbDeviceInfo& u) { return classCompliantServes(u); };
    m.make = [sysfs_root](const UsbDeviceInfo& u, const DeviceConfig& c) -> std::unique_ptr<Backend> {
        // A hot-plug is reported before snd-usb-audio has made the card: give it up to 5 s.
        for (int i = 0; i < 50 && findUsbSoundCard(usbSoundCards(sysfs_root), u) < 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        AlsaLibPcm::Resolve resolve = [sysfs_root, u](AlsaLibPcm::Names& n, std::string& why) {
            const std::vector<UsbSoundCard> cards = usbSoundCards(sysfs_root);
            const int i = findUsbSoundCard(cards, u);
            if (i < 0) {
                char b[160];
                snprintf(b, sizeof b, "no ALSA card for \"%s\" (%04x:%04x) in %s/class/sound", u.product.c_str(),
                         unsigned(u.vid), unsigned(u.pid), sysfs_root.c_str());
                why = b;
                return false;
            }
            n.capture = n.playback = "hw:" + std::to_string(cards[size_t(i)].card);
            return true;
        };
        return makeAlsaBackend(u, c.profile, std::make_unique<AlsaLibPcm>(std::move(resolve)));
    };
    return m;
}

} // namespace bridge
