// The Overbridge back end: one Elektron box in Overbridge mode as a Backend (core/Backend.h).
//
// Derived from Overwitch's engine (https://github.com/dagargo/overwitch, commit
// 2412fe69497d0ded49c1536dc434df18d21be65d, src/engine.c: Copyright (C) 2019 Stefan Rehm, (C) 2021 David García
// Goñi, (C) 2026 Ladislav Rauch, (C) 2026 Zach Denton), MIT-licensed: the notice is in
// LICENSE-Overwitch-engine-MIT and applies to the portions taken from engine.c. This file as a whole is GPLv3 as all
// of bridge/daemon/.
//
// What is kept from Overwitch: the transfer layout and sizes (ObCodec.h), blocks per transfer, the transfers in
// flight (v2 / 2.1: one interrupt transfer per direction; v3: three isochronous ones), each resubmitted from its own
// completion, the order (IN submitted before OUT), the v3 clock reflection, and its split of the work (ruling 60):
// the USB callback only converts and queues, the heavy work runs on another thread (Overwitch: the JACK thread).
// What is not (R36): its DLL, resampler and ring buffers; DeviceEngine does DLL, drift and resampling.
// Every IN transfer goes to captured() as raw 48 kHz device frames with `now` = its completion time, and every OUT
// transfer carries frames that wantPlayback() gave (silence without one).
//
// Threads (ruling 60). start() starts two threads per back end (= per worker, per device):
//  - The processing thread (SCHED_FIFO kProcessPriority 75): pops the IN queue and runs every callback: captured()
//    (DeviceEngine: drift loop, resampler, rings), lost(), connection(), and wantPlayback() to keep the OUT queue
//    two transfers ahead. Nothing in its steady state locks, allocates or logs except through Log::rt().
//  - The USB thread (SCHED_FIFO kUsbPriority 80, R42): opens the device, submits the transfers, handles libusb's
//    events. An IN completion copies the transfer out (memcpy), resubmits it (the buffer is never touched after
//    that), reads the v2 frame counter, decodes into the IN queue's next slot, publishes the slot {frames,
//    completion time, stream, frames lost before it} and wakes the processing thread (Realtime.h Wake: a futex call
//    only if it sleeps). An OUT completion pops frames from the OUT queue (silence and an underrun count if it is
//    short and a wantPlayback() was given), encodes and resubmits. It never runs captured(), wantPlayback() or
//    connection().
//  Copy, resubmit, then decode: with one IN transfer in flight its buffer cannot be read after the resubmit, and the
//  decode (about 40 us at 48 channels x 168 frames on the PC) would otherwise delay the next request by that much.
//  The IN queue (kInRing transfers, about 47 ms at low and 112 ms at safe) is there so that a stall of the processing
//  thread of 20-22 ms (Maschine) ends in a clean catch-up; when it is full, a transfer's frames are counted, not
//  queued, and reach DeviceEngine as lost() before the next frames, which it treats as a break (re-sync, fade).
//  The stream: attempt() and fail() bump a stream generation (each one a change of the connected state: odd =
//  disconnected); the processing thread delivers connection() for every step and drops queued transfers of an
//  older stream, so no captured() follows connection(false) until connection(true).
//  stop(): the USB thread is joined first (nothing is queued after that), the device closed, then the processing
//  thread (it exits without draining). Buffers and queues are made in the constructor, never in a callback.
//
// In flight (ruling 60): v2 / 2.1 default to Overwitch's one IN and one OUT interrupt transfer; config.json's
// experimental "usb_in_flight" / "usb_out_flight" (1-4, ObFlight) override that for an A/B on the device. More IN
// transfers keep a request pending while the USB thread is held off (by Maschine's FIFO 84/85 threads, IRQs): the
// device's FIFO holds only about 0.29 ms. The interrupt timeout is 10 ms + the transfers a queued request waits
// behind. v3 always keeps 3 / 3.
//
// Failures (spec 7.6, R41). Opening, claiming, an alt setting or a submit can fail. Then the stream is closed,
// connection(false) is called once (DeviceEngine shows "not connected"), one log line says why, and the next attempt
// is 30 s later at the earliest, never sooner, for "USB bandwidth refused" (ENOSPC, LIBUSB_ERROR_NO_MEM) and "device
// gone" (LIBUSB_ERROR_NO_DEVICE). Any other failure ("cannot start the stream: <why>") is tried once more after 2 s,
// then every 30 s (kFirstFailedRetrySeconds); the quick retry is used again only after a stream ran. Retries that
// fail the same way log nothing more; the attempt that works logs one line and calls connection(true).
//
// Diagnostics (rulings 59, 60): both threads keep relaxed atomic counters (transfers, failures, short transfers, the
// v2 device frame counter's gaps, callback, resubmit and processing times, the IN queue's high-water mark and
// overflows, processing lag, OUT underruns, futex wakes); usbStats() / diagnostics() read them from another thread,
// once a minute in the worker's "usb:" line (bridge/README.md lists its fields). No lock, allocation or system call
// on the USB or processing thread for them (vDSO clock reads only).
//
// The USB side is an ObUsb: the libusb one (ObUsbLibusb.h) in bridged, a fake in the tests.
#pragma once

#include "core/Backend.h"
#include "daemon/ObCodec.h"
#include "daemon/ObDevices.h"
#include "daemon/Realtime.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bridge {

class ObUsb {
public:
    enum class Status { Ok, Bandwidth, NoDevice, Failed, Cancelled };

    // What the stream needs: the transfers of each direction and their sizes.
    struct Plan {
        ObVersion version = ObVersion::V2;
        int in_transfers = 1, out_transfers = 1;   // in flight per direction
        int in_length = 0, out_length = 0;         // bytes per transfer
        int in_packets = 0, out_packets = 0;       // isochronous packets per transfer; 0 = interrupt transfers
        unsigned timeout_ms = 0;                   // interrupt transfers only
    };

    // A finished transfer. data is the transfer's buffer (buffer(in, slot)). Isochronous: packet_length[i] is what
    // packet i (at data + i * length / packets) received, < 0 if it failed.
    struct Completion {
        bool in;
        int slot;
        Status status;            // Ok, Failed (error, stall, timeout, overflow), NoDevice or Cancelled
        const uint8_t* data;
        int actual_length;
        const int* packet_length;
        double now;               // completion time, seconds of CLOCK_MONOTONIC
    };

    class Sink {
    public:
        virtual ~Sink() = default;
        virtual void completed(const Completion&) = 0;   // called from pump() (and close(), with Cancelled)
    };

    virtual ~ObUsb() = default;
    // Opens and claims the device's Overbridge interfaces for `plan` and makes the transfers and their buffers.
    virtual Status open(const ObDevice&, const Plan&, Sink*, std::string& why) = 0;
    virtual uint8_t* buffer(bool in, int slot) = 0;   // valid from open() to close()
    virtual Status submit(bool in, int slot) = 0;
    // Handles USB events for up to timeout_ms; completions call the sink on this thread.
    virtual Status pump(int timeout_ms) = 0;
    virtual void wake() = 0;    // any thread: makes a running pump() return soon
    // Cancels what is in flight, waits for it (completions come as Cancelled or are ignored), releases what open()
    // claimed. Idempotent.
    virtual void close() = 0;
};

// libusb's submit or alt-setting error (and errno right after it) as an ObUsb status. The values are libusb's
// (ObUsbLibusb.cpp checks them against libusb.h): -11 NO_MEM -> Bandwidth, -4 NO_DEVICE -> NoDevice, any error with
// errno ENOSPC (the kernel's "no bandwidth", which libusb reports as IO or OTHER) -> Bandwidth.
ObUsb::Status obClassifyUsbError(int libusb_error, int err_no);

// OverbridgeBackend::Hooks (outside the class: gcc refuses a nested struct with member initializers as a default
// argument of its own class).
struct ObHooks {
    std::function<double()> clock;              // seconds; default CLOCK_MONOTONIC
    std::function<double()> processClock;       // the processing thread's (times and lag); default: clock
    std::function<void(const char*)> log;       // one line; default Log::global()->rt()
    bool manual = false;                        // tests: no thread; the caller runs poll()
    bool manualProcess = false;                 // manual tests: poll() leaves the queue to processOne()
};

// Interrupt transfers in flight per direction for v2 / 2.1 (config.json "usb_in_flight" / "usb_out_flight",
// experimental, ruling 60). 0 = the default (ob::kV2InTransfers / kV2OutTransfers, 1 and 1); else 1..kMax.
struct ObFlight {
    static constexpr int kMax = 4;
    int in = 0, out = 0;
    bool set() const { return in != 0 || out != 0; }
};

class OverbridgeBackend : public Backend, private ObUsb::Sink {
public:
    using Hooks = ObHooks;
    static constexpr double kRetrySeconds = 30.0;
    // A generic failure (not bandwidth, not a gone device), e.g. a claim racing snd-usb-audio's probe right after a
    // hot-plug, is tried once more after this, then every kRetrySeconds like the others.
    static constexpr double kFirstFailedRetrySeconds = 2.0;
    // IN queue depth in transfers (a power of 2): about 47 ms at low (70 frames per transfer), 112 ms at safe.
    static constexpr uint32_t kInRing = 32;
    // The processing thread's longest sleep (stop() and fail() wake it sooner). Kept well below the IN queue's 47 ms
    // at low: Wake's no-lost-wake argument rests on x86's full barrier at the seq_cst store (Realtime.h), so if a
    // wake were ever missed, this bounds the delay to a fraction of the queue instead of overflowing it.
    static constexpr int kWaitMs = 10;

    OverbridgeBackend(const ObDevice&, const UsbDeviceInfo&, Profile, std::unique_ptr<ObUsb>, Hooks = {},
                      ObFlight = {});
    ~OverbridgeBackend() override;

    DeviceDescription describe() const override { return desc_; }
    bool start(Callbacks, std::string& why) override;
    void stop() override;

    // Manual mode: one step of the USB thread without waiting (an attempt if one is due, else pump(0)); then, unless
    // Hooks::manualProcess, everything the processing thread would do now.
    void poll();
    // Manual mode: one step of the processing thread: the oldest queued IN transfer (with the connection changes
    // before it), or, with none queued, the connection changes only. Returns whether it handled a transfer.
    bool processOne();
    int inQueued() const;   // IN transfers queued for the processing thread
    // Manual mode (the processing thread's side): the completion time of the oldest queued IN transfer, -1 if none.
    double oldestQueuedTime() const;

    // What the threads counted since start() or the last reset (any thread; reset: the next period starts now).
    struct UsbStats {
        double seconds;                     // the period
        double streamSeconds;               // of it, streaming (from a stream's start to its failure)
        uint64_t inTransfers, inExpected;   // completed IN transfers; how many the nominal rate gives in streamSeconds
        uint64_t inShort, inFailed, outTransfers, outFailed;
        // v2 / 2.1: blocks whose device frame counter did not advance by 7 over the previous block, those of them that
        // were the first block of a transfer, and the frames those gaps skipped (forward steps only).
        uint64_t counterIrregular, counterIrregularAtStart, lostFrames;
        int lastStep;                       // the newest irregular counter step, -1 none
        // ... and the index of its block in the transfer, -1 none. A device that keeps its oldest blocks when its
        // FIFO overflows shows the gap at the FIFO's depth, one that keeps the newest at 0.
        int lastGapBlock;
        // USB thread. IN: from the completion's time to the end of the callback (decode, resubmit, queue) / to the
        // resubmit; the longest time between two IN completions. OUT: completion to resubmitted.
        double inCallbackMeanUs, inCallbackMaxUs, inResubmitMeanUs, inResubmitMaxUs, inIntervalMaxUs, outCallbackMaxUs;
        // The IN queue: most transfers queued at once; transfers (and their frames) that found it full.
        uint32_t ringHigh;
        uint64_t overflows, overflowFrames;
        // Processing thread: per IN transfer, captured() plus the OUT top-up; lag = completion to processing start
        // (wake-up latency plus any backlog), and how many lagged more than 2 ms.
        double processMeanUs, processMaxUs, lagMeanUs, lagMaxUs;
        uint64_t lagOver2ms;
        uint64_t outUnderruns, outUnderrunFrames;   // OUT transfers sent short of wantPlayback()'s frames (silence)
        uint64_t wakes;                             // futex wake calls (the processing thread was asleep)
    };
    UsbStats usbStats(bool reset);
    std::string diagnostics() override;   // one line of usbStats(true)

    ObUsb::Plan plan() const { return plan_; }
    int attempts() const { return attempts_.load(std::memory_order_relaxed); }
    bool streaming() const { return running_.load(std::memory_order_relaxed); }

private:
    // One queued IN transfer; its frames are in pool_ at the same index.
    struct InItem {
        double now;            // completion time
        int32_t frames;
        uint32_t gen;          // streamGen_ when it completed
        int32_t lostBefore;    // frames that found the queue full since the previous item
        double lostNow;        // completion time of the last of those
    };

    void threadMain();
    void processMain();
    void processItem(const InItem&, const float* frames);
    void syncConnection(uint32_t gen);
    void step(bool may_wait);
    void attempt();
    void fail(ObUsb::Status, const char* why);
    void completed(const ObUsb::Completion&) override;
    void completedIn(const ObUsb::Completion&);
    void completedOut(const ObUsb::Completion&);
    int inV2(const ObUsb::Completion&, float* out);   // out == nullptr: the counter only
    int inV3(const ObUsb::Completion&, float* out);
    void encodeOut(int slot, int frames);
    void topUpOut(double now);
    void resubmit(bool in, int slot);
    void setGen(uint32_t gen);
    void logf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));

    const ObDevice& dev_;
    DeviceDescription desc_;
    ObFlight flight_;
    ObUsb::Plan plan_;
    std::unique_ptr<ObUsb> usb_;
    Hooks hooks_;
    int blocks_ = 0, framesPerTransfer_ = 0, maxInFrames_ = 0, maxOutFrames_ = 0;

    Callbacks cb_;   // set by start() before any thread runs

    // USB thread's state.
    std::vector<float> outFrames_;              // one OUT transfer's frames, made in the constructor
    bool connected_ = true;                     // the state wanted (as DeviceEngine assumes before connection())
    ObUsb::Status failure_ = ObUsb::Status::Ok; // set by a completion, handled after pump()
    const char* failureWhy_ = "";               // a literal: completions must not allocate (R42)
    int lastLogged_ = -1;                       // the failure kind already logged in this episode
    bool quickRetryUsed_ = false;               // kFirstFailedRetrySeconds already used in this episode
    double nextAttempt_ = 0.0;
    uint16_t outCounter_ = 0;
    bool v3Synchronized_ = false;
    ob::ObV3Clock v3Clock_;
    uint64_t transferErrors_ = 0;
    uint16_t lastCounter_ = 0;                  // the device's frame counter of the last block (v2)
    bool haveCounter_ = false;
    double lastInNow_ = 0.0;                    // the last IN completion's time (0: none in this stream)
    int32_t pendingLost_ = 0;                   // frames that found the IN queue full, for the next item
    double pendingLostNow_ = 0.0;
    std::vector<uint8_t> inRaw_;                // the IN transfer copied out before its resubmit
    std::vector<int> inRawPackets_;             // ... and its isochronous packet lengths

    // The stream generation: bumped by every change of connected_ (odd: disconnected). USB thread writes.
    std::atomic<uint32_t> streamGen_{0};

    // IN queue (single producer: USB thread; single consumer: processing thread).
    std::vector<InItem> inItems_;
    std::vector<float> inPool_;                 // kInRing slots of maxInFrames_ x output_count floats
    size_t inSlotFloats_ = 0;
    std::atomic<uint32_t> inHead_{0}, inTail_{0};
    Wake wake_;

    // OUT queue of frames (single producer: processing thread; single consumer: USB thread). Power-of-2 frames.
    std::vector<float> outRing_;
    uint32_t outCap_ = 0;
    std::atomic<uint32_t> outHead_{0}, outTail_{0};
    std::vector<float> outScratch_;             // one wantPlayback() call

    // Processing thread's state.
    uint32_t lastGen_ = 0;

    struct Counters {   // written by the USB thread or (proc*, lag*) the processing thread, read by usbStats()
        std::atomic<uint64_t> inOk{0}, inShort{0}, inFailed{0}, outOk{0}, outFailed{0};
        std::atomic<uint64_t> irregular{0}, irregularAtStart{0}, lostFrames{0};
        std::atomic<int> lastStep{-1}, lastGapBlock{-1};
        std::atomic<uint64_t> inCallbackNs{0}, inCallbackMaxNs{0}, inResubmitNs{0}, inResubmitMaxNs{0};
        std::atomic<uint64_t> inIntervalMaxNs{0}, outCallbackMaxNs{0};
        std::atomic<uint32_t> ringHigh{0};
        std::atomic<uint64_t> overflows{0}, overflowFrames{0}, outUnderruns{0}, outUnderrunFrames{0};
        std::atomic<uint64_t> processed{0}, processNs{0}, processMaxNs{0}, lagNs{0}, lagMaxNs{0}, lagOver2ms{0};
        std::atomic<uint64_t> wakesAtReset{0};
    } usb_stats_;
    // Streaming time of the period (attempt() / fail() on the USB thread, usbStats() on another; not in a callback).
    std::mutex timeMutex_;
    double periodStart_ = 0.0, streamStart_ = -1.0, streamedInPeriod_ = 0.0;

    std::atomic<bool> running_{false}, stopping_{false}, started_{false};
    std::atomic<int> attempts_{0};
    std::mutex waitMutex_;
    std::condition_variable waitCv_;
    std::thread thread_, processThread_;
};

// The back end for a device and profile, or nullptr (logged through `log`, default Log::global()) if obDeviceFor()
// refuses it.
std::unique_ptr<Backend> makeOverbridgeBackend(const UsbDeviceInfo&, Profile, std::unique_ptr<ObUsb>,
                                               OverbridgeBackend::Hooks = {}, ObFlight = {});

} // namespace bridge
