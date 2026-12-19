// The ALSA back end: one class-compliant USB audio device (snd-usb-audio) as a Backend (core/Backend.h).
//
// Which device (R47). The class-compliant matcher takes a device that has a USB Audio Class streaming interface
// (class 1, subclass 2) and is not an Elektron box the Overbridge table serves (in Overbridge mode those show only
// MIDI to snd-usb-audio). Its ALSA card is found through sysfs (UsbSysfs.h), never by opening the USB device.
//
// The streams (R48, R49). hw:<card>, never plughw: no ALSA-side resampling or format conversion (DeviceEngine does
// drift and resampling). RW interleaved access. Sample formats S16_LE, S24_3LE, S24_LE and S32_LE either way,
// converted here (decodeSamples / encodeSamples). Rate: 48000 if the device offers it, else the highest it offers up
// to 96000; reported in the description. Period 1 ms where the device allows it (else the nearest it allows),
// buffer 4 periods; profile safe doubles both. transfer_frames = the period the device gave. Capture is required.
// Playback is opened only if the card has it and start() was given a wantPlayback (an unfed playback could only
// underrun and stop or restart capture; DeviceEngine in Part 1 gives none, so the outputs are described but not
// opened). Then it is linked to capture (snd_pcm_link, where the driver allows it), runs at the same rate and
// period, starts prefilled with silence to the buffer less one period (prefillFrames), and gets as many frames as
// each capture read delivered.
//
// Clock samples (R50). Timestamps are CLOCK_MONOTONIC (tstamp type MONOTONIC) from snd_pcm_htimestamp: the time of
// the hardware pointer's last update and the frames available then, so `now` of a read is that time moved by the
// frames read beyond or short of it. A PCM that gives no timestamp, or one more than a second away from
// clock_gettime(CLOCK_MONOTONIC), falls back to clock_gettime at the read (counted in timestamps()).
//
// Threads (R46). start() starts one I/O thread (SCHED_FIFO kUsbPriority); every callback runs on it. It waits on
// capture with a 100 ms timeout, so stop() returns within about that; while a suspended device is being resumed
// (AlsaLibPcm::recover tries for up to 0.5 s), stop() can take that long. Buffers are made in the constructor;
// nothing on the I/O path allocates.
//
// Errors (R51).
//  - An xrun or a suspend (-EPIPE, -ESTRPIPE) is recovered in place (resume or prepare, prefill, start): no
//    connection(false). One log line per episode (xruns closer than 10 s apart are one episode).
//  - A gone device (-ENODEV, -EBADFD, ...), any other error, or no capture data for 2 s (whether wait() timed out or
//    said ready and read() gave nothing; the latter pauses 1 ms rather than spin): the streams are closed,
//    connection(false) is called once, one log line says why, and the next attempt is 1 s later, then 2, 4, 8, 16,
//    30 s, never sooner (the supervisor also restarts the worker on hot-plug). The wait goes back to 1 s once a
//    stream has run for 10 s. Retries that fail the same way log nothing more; the attempt that works logs one line
//    and calls connection(true).
//
// The ALSA side is an AlsaPcm: alsa-lib's (AlsaPcmLib.h) in bridged and in the tests of null and file PCMs, a fake in
// the tests of errors.
#pragma once

#include "core/Backend.h"
#include "daemon/Config.h"
#include "daemon/Matcher.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bridge {

// ---------------------------------------------------------------------------------------------------------------
// Sample formats: little-endian signed integers. S24_LE is 24 bits in the low three bytes of four (the top byte is
// ignored on input and written as the sign on output).

enum class SampleFormat { S16_LE, S24_3LE, S24_LE, S32_LE };

int sampleBytes(SampleFormat);
const char* sampleFormatName(SampleFormat);
// n samples (frames * channels) of device bytes to floats: x / 2^(bits-1), so full scale negative is exactly -1.
void decodeSamples(SampleFormat, const uint8_t* in, float* out, size_t n);
// n floats to device bytes: rounded to the nearest step, clamped to the format's range (+1.0 gives the largest
// positive value), NaN gives 0.
void encodeSamples(SampleFormat, const float* in, uint8_t* out, size_t n);

// ---------------------------------------------------------------------------------------------------------------
// The ALSA side, thin, so that the back end's logic is testable without a device.

class AlsaPcm {
public:
    enum class Status {
        Ok,
        Again,       // nothing yet (timeout, -EAGAIN)
        Xrun,        // -EPIPE
        Suspended,   // -ESTRPIPE
        Gone,        // -ENODEV, -EBADFD, -ENOTTY, -ENXIO, -ENOENT, or no card for the device
        Failed,      // anything else
    };

    struct Request {
        std::vector<SampleFormat> formats{SampleFormat::S32_LE, SampleFormat::S24_3LE, SampleFormat::S24_LE,
                                          SampleFormat::S16_LE};   // the first the device offers wins
        int period_us = 1000;     // the period wanted; the nearest the device allows is taken
        int periods = 4;          // buffer = periods * period
        int capture_channels = 0, playback_channels = 0;   // 0: the most the device offers (capped below)
        bool playback = true;     // false: capture only, even if the card has playback (Setup.playback.channels 0)
        static constexpr int kMaxCaptureChannels = 128, kMaxPlaybackChannels = 32;   // the segment's limits
    };
    struct Direction {
        int channels = 0;   // 0: the device has no such stream
        SampleFormat format = SampleFormat::S16_LE;
    };
    struct Setup {
        Direction capture, playback;
        double rate = 0;
        int period_frames = 0, buffer_frames = 0;
        bool linked = false;   // capture and playback start and stop together (snd_pcm_link)
    };

    virtual ~AlsaPcm() = default;
    // Opens the device's capture stream (required) and its playback stream (if it has one and request.playback) for
    // `request`, prepared and not started; `setup` is what was granted. On failure everything is closed again.
    virtual Status open(const Request&, Setup&, std::string& why) = 0;
    // Writes `prefill_frames` of silence to playback (if open) and starts both streams.
    virtual Status start(int prefill_frames) = 0;
    // Waits up to timeout_ms (0: does not wait) until capture has frames: Ok, Again or an error.
    virtual Status wait(int timeout_ms) = 0;
    // Reads at most `frames` capture frames into `data` (the device's format, interleaved) without waiting. `got`:
    // frames read (0 with Again). `now`: when the last of them arrived, seconds of CLOCK_MONOTONIC; `hw`: whether
    // that came from the device's timestamp (else clock_gettime at the read).
    virtual Status read(uint8_t* data, int frames, int& got, double& now, bool& hw) = 0;
    // Writes at most `frames` playback frames without waiting; `written` frames went.
    virtual Status write(const uint8_t* data, int frames, int& written) = 0;
    // After Xrun or Suspended: both streams running again (resume, or drop + prepare + prefill + start).
    virtual Status recover(Status, int prefill_frames) = 0;
    virtual void close() = 0;   // idempotent
};

const char* alsaStatusName(AlsaPcm::Status);

// AlsaBackend::Hooks (outside the class: gcc refuses a nested struct with member initializers as a default argument
// of its own class).
struct AlsaHooks {
    std::function<double()> clock;              // seconds; default CLOCK_MONOTONIC
    std::function<void(const char*)> log;       // one line; default Log::global()->rt()
    bool manual = false;                        // tests: no thread; the caller runs poll()
};

class AlsaBackend : public Backend {
public:
    using Hooks = AlsaHooks;
    static constexpr double kFirstRetrySeconds = 1.0, kMaxRetrySeconds = 30.0;
    static constexpr double kStableSeconds = 10.0;      // a stream that ran this long resets the retry wait
    static constexpr double kStallSeconds = 2.0;        // no capture data this long: the stream is restarted
    static constexpr double kXrunEpisodeSeconds = 10.0; // xruns closer than this are one episode (one log line)
    static constexpr int kWaitMs = 100;                 // the longest the I/O thread waits (stop() needs this)
    static constexpr int kEmptyReadPauseMs = 1;         // wait() said ready but read() gave nothing: pause, no spin
    // Playback's prefill (silence before start and after an xrun): the buffer less one period.
    static int prefillFrames(const AlsaPcm::Setup&);

    // `setup`: what the first open granted (makeAlsaBackend probes it); every later open must grant the same.
    AlsaBackend(DeviceDescription, AlsaPcm::Request, AlsaPcm::Setup, std::unique_ptr<AlsaPcm>, Hooks = {});
    ~AlsaBackend() override;

    DeviceDescription describe() const override { return desc_; }
    bool start(Callbacks, std::string& why) override;
    void stop() override;

    // Manual mode: one step of the I/O thread without waiting (an attempt if one is due, else wait(0) and the reads).
    void poll();

    AlsaPcm::Setup setup() const { return setup_; }
    int attempts() const { return attempts_.load(std::memory_order_relaxed); }
    bool streaming() const { return running_.load(std::memory_order_relaxed); }
    uint64_t xruns() const { return xruns_.load(std::memory_order_relaxed); }
    // Reads whose `now` came from the device's timestamp, and from clock_gettime.
    uint64_t hwTimestamps() const { return hwStamps_.load(std::memory_order_relaxed); }
    uint64_t fallbackTimestamps() const { return fallbackStamps_.load(std::memory_order_relaxed); }
    double nextAttemptAt() const { return nextAttempt_; }   // manual mode (tests)

private:
    void threadMain();
    void step(bool may_wait);
    void attempt();
    void io(bool may_wait);
    bool readRounds();   // the reads (and playback writes) after wait() said ready; true: some data came
    bool handle(AlsaPcm::Status, const char* what);   // false: the stream was closed
    void fail(AlsaPcm::Status, const char* why);
    void logf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));

    DeviceDescription desc_;
    AlsaPcm::Request request_;
    AlsaPcm::Setup setup_;
    std::unique_ptr<AlsaPcm> pcm_;
    Hooks hooks_;
    int prefill_ = 0;

    // Callbacks and the I/O thread's state.
    Callbacks cb_;
    std::vector<uint8_t> inBytes_, outBytes_;   // one period, made in the constructor
    std::vector<float> inFrames_, outFrames_;
    bool connected_ = true;                     // as DeviceEngine assumes before the first connection()
    int lastLogged_ = -1;                       // the failure kind already logged in this episode
    bool playbackOpen_ = false;                 // this stream has playback (asked for and granted)
    double retryWait_ = kFirstRetrySeconds;
    double nextAttempt_ = 0.0, streamStart_ = 0.0, lastData_ = 0.0, lastXrun_ = -1e9;

    std::atomic<bool> running_{false}, stopping_{false}, started_{false};
    std::atomic<int> attempts_{0};
    std::atomic<uint64_t> xruns_{0}, hwStamps_{0}, fallbackStamps_{0};
    std::mutex waitMutex_;
    std::condition_variable wake_;
    std::thread thread_;
};

// What a Profile asks for: low 1 ms periods, safe 2 ms (R49: twice the period and the buffer).
AlsaPcm::Request alsaRequest(Profile);

// The rate rule of R48: 48000 if offered, else the highest standard rate offered up to 96000; 0 if none is.
unsigned chooseAlsaRate(const std::function<bool(unsigned rate)>& offered);

// The description of a device with a granted setup: name = its product string (else "USB audio <vid>:<pid>"),
// serial = its serial; sources "Input 1-2", "Input 3-4", ... (stereo pairs, a last odd channel mono "Input 7"),
// destinations "Output 1-2", ... the same way; rate and transfer_frames (= the period) from the setup.
DeviceDescription alsaDescribe(const UsbDeviceInfo&, const AlsaPcm::Setup&);

// Opens the device once to learn its setup (then closes it) and makes the back end; nullptr (logged through
// hooks.log, default Log::global()) if it cannot be opened or has no capture stream.
std::unique_ptr<Backend> makeAlsaBackend(const UsbDeviceInfo&, Profile, std::unique_ptr<AlsaPcm>,
                                         AlsaBackend::Hooks = {});
// The same with an explicit request (tests: channel counts and formats of a null PCM).
std::unique_ptr<AlsaBackend> makeAlsaBackend(const UsbDeviceInfo&, const AlsaPcm::Request&, std::unique_ptr<AlsaPcm>,
                                             AlsaBackend::Hooks = {});

// The class-compliant matcher's predicate: a USB Audio Class streaming interface, not an Elektron box in Overbridge
// mode (obServes()), and not the Maschine+'s own audio interface (maschineOwnAudio(), Matcher.h).
bool classCompliantServes(const UsbDeviceInfo&);

} // namespace bridge
