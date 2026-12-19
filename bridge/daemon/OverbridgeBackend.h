// The Overbridge back end: one Elektron box in Overbridge mode as a Backend (core/Backend.h).
//
// Derived from Overwitch's engine (https://github.com/dagargo/overwitch, commit
// 2412fe69497d0ded49c1536dc434df18d21be65d, src/engine.c: Copyright (C) 2019 Stefan Rehm, (C) 2021 David García
// Goñi, (C) 2026 Ladislav Rauch, (C) 2026 Zach Denton), MIT-licensed: the notice is in
// LICENSE-Overwitch-engine-MIT and applies to the portions taken from engine.c. This file as a whole is GPLv3 as all
// of bridge/daemon/.
//
// What is kept from Overwitch: the transfer layout and sizes (ObCodec.h), blocks per transfer, three isochronous
// transfers in flight per direction for v3, each resubmitted from its own completion, the order (IN submitted before
// OUT), the v3 clock reflection. What is not (R36): its DLL, resampler and ring buffers; and for v2 / 2.1 its one
// interrupt transfer per direction (ruling 59): three IN and two OUT stay in flight, and an IN transfer is resubmitted
// before captured() runs, so the endpoint always has a request pending (ob::kV2InTransfers).
// Every IN transfer goes to captured() as raw 48 kHz device frames with `now` = its completion time, and every OUT
// transfer is filled by wantPlayback() (silence without one); DeviceEngine does DLL, drift and resampling.
//
// Threads. start() starts one USB thread (SCHED_FIFO kUsbPriority, R42); it opens the device, submits the transfers
// and handles libusb's events, so every callback (captured, wantPlayback, connection) runs on it. Buffers are made
// when the stream opens, never in a callback.
//
// Failures (spec 7.6, R41). Opening, claiming, an alt setting or a submit can fail. Then the stream is closed,
// connection(false) is called once (DeviceEngine shows "not connected"), one log line says why, and the next attempt
// is 30 s later at the earliest, never sooner, for "USB bandwidth refused" (ENOSPC, LIBUSB_ERROR_NO_MEM) and "device
// gone" (LIBUSB_ERROR_NO_DEVICE). Any other failure ("cannot start the stream: <why>") is tried once more after 2 s,
// then every 30 s (kFirstFailedRetrySeconds); the quick retry is used again only after a stream ran. Retries that
// fail the same way log nothing more; the attempt that works logs one line and calls connection(true).
//
// Diagnostics (ruling 59): the USB thread keeps relaxed atomic counters (transfers, failures, short transfers, the
// v2 device frame counter's gaps, callback and resubmit times); usbStats() / diagnostics() read them from another
// thread, once a minute in the worker's "usb:" line. Nothing on the USB thread locks, allocates or makes a syscall
// for them (two vDSO clock reads per IN completion, one per OUT).
//
// The USB side is an ObUsb: the libusb one (ObUsbLibusb.h) in bridged, a fake in the tests.
#pragma once

#include "core/Backend.h"
#include "daemon/ObCodec.h"
#include "daemon/ObDevices.h"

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
    std::function<void(const char*)> log;       // one line; default Log::global()->rt()
    bool manual = false;                        // tests: no thread; the caller runs poll()
};

class OverbridgeBackend : public Backend, private ObUsb::Sink {
public:
    using Hooks = ObHooks;
    static constexpr double kRetrySeconds = 30.0;
    // A generic failure (not bandwidth, not a gone device), e.g. a claim racing snd-usb-audio's probe right after a
    // hot-plug, is tried once more after this, then every kRetrySeconds like the others.
    static constexpr double kFirstFailedRetrySeconds = 2.0;

    OverbridgeBackend(const ObDevice&, const UsbDeviceInfo&, Profile, std::unique_ptr<ObUsb>, Hooks = {});
    ~OverbridgeBackend() override;

    DeviceDescription describe() const override { return desc_; }
    bool start(Callbacks, std::string& why) override;
    void stop() override;

    // Manual mode: one step of the USB thread without waiting (an attempt if one is due, else pump(0)).
    void poll();

    // What the USB thread counted since start() or the last reset (any thread; reset: the next period starts now).
    struct UsbStats {
        double seconds;
        uint64_t inTransfers, inExpected;   // completed IN transfers; how many the nominal rate gives in `seconds`
        uint64_t inShort, inFailed, outTransfers, outFailed;
        // v2 / 2.1: blocks whose device frame counter did not advance by 7 over the previous block, those of them that
        // were the first block of a transfer, and the frames those gaps skipped (forward steps only).
        uint64_t counterIrregular, counterIrregularAtStart, lostFrames;
        int lastStep;                       // the newest irregular counter step, -1 none
        // ... and the index of its block in the transfer, -1 none. A device that keeps its oldest blocks when its
        // FIFO overflows shows the gap at the FIFO's depth, one that keeps the newest at 0.
        int lastGapBlock;
        // IN: from the completion's time to the end of captured() / to the resubmit; the longest time between two
        // IN completions. OUT: completion to resubmitted.
        double inHandlingMeanUs, inHandlingMaxUs, inResubmitMeanUs, inResubmitMaxUs, inIntervalMaxUs, outHandlingMaxUs;
    };
    UsbStats usbStats(bool reset);
    std::string diagnostics() override;   // one line of usbStats(true)

    ObUsb::Plan plan() const { return plan_; }
    int attempts() const { return attempts_.load(std::memory_order_relaxed); }
    bool streaming() const { return running_.load(std::memory_order_relaxed); }

private:
    void threadMain();
    void step(bool may_wait);
    void attempt();
    void fail(ObUsb::Status, const char* why);
    void completed(const ObUsb::Completion&) override;
    int inV2(const ObUsb::Completion&);
    int inV3(const ObUsb::Completion&);
    void fillOut(int slot, int frames, double now);
    void resubmit(bool in, int slot);
    void logf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));

    const ObDevice& dev_;
    DeviceDescription desc_;
    ObUsb::Plan plan_;
    std::unique_ptr<ObUsb> usb_;
    Hooks hooks_;
    int blocks_ = 0, framesPerTransfer_ = 0;

    // Callbacks and the USB thread's state.
    Callbacks cb_;
    std::vector<float> inFrames_, outFrames_;   // made in the constructor
    bool connected_ = true;                     // as DeviceEngine assumes before the first connection()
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

    struct Counters {   // written by the USB thread, read (and reset) by usbStats()
        std::atomic<uint64_t> inOk{0}, inShort{0}, inFailed{0}, outOk{0}, outFailed{0};
        std::atomic<uint64_t> irregular{0}, irregularAtStart{0}, lostFrames{0};
        std::atomic<int> lastStep{-1}, lastGapBlock{-1};
        std::atomic<uint64_t> inHandlingNs{0}, inHandlingMaxNs{0}, inResubmitNs{0}, inResubmitMaxNs{0};
        std::atomic<uint64_t> inIntervalMaxNs{0}, outHandlingMaxNs{0};
        std::atomic<double> since{0.0};
    } usb_stats_;

    std::atomic<bool> running_{false}, stopping_{false}, started_{false};
    std::atomic<int> attempts_{0};
    std::mutex waitMutex_;
    std::condition_variable wake_;
    std::thread thread_;
};

// The back end for a device and profile, or nullptr (logged through `log`, default Log::global()) if obDeviceFor()
// refuses it.
std::unique_ptr<Backend> makeOverbridgeBackend(const UsbDeviceInfo&, Profile, std::unique_ptr<ObUsb>,
                                               OverbridgeBackend::Hooks = {});

} // namespace bridge
