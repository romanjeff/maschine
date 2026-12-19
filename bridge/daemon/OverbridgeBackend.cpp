// See OverbridgeBackend.h. Derived from Overwitch (commit 2412fe69497d0ded49c1536dc434df18d21be65d), src/engine.c:
// run_audio, prepare_v2/v3, the cb_xfr_audio_{in,out}_{v2,v3} callbacks, set_usb_input_data_xfr_v3,
// set_usb_output_data_xfr_v3. Copyright (C) 2019 Stefan Rehm, (C) 2021 David García Goñi, (C) 2026 Ladislav Rauch,
// (C) 2026 Zach Denton, under the MIT licence whose permission notice is in LICENSE-Overwitch-engine-MIT (it applies
// to the portions from engine.c); this file as a whole is GPLv3 as all of bridge/daemon/.
#include "daemon/OverbridgeBackend.h"

#include "daemon/Log.h"
#include "daemon/Realtime.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace bridge {

namespace {

double monotonicSeconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

constexpr int kPumpMs = 100;              // the longest the USB thread waits for events (stop() wakes it sooner)
constexpr uint64_t kErrorReportPeriod = 1000;   // OB1_ERROR_REPORT_PERIOD: one log line per this many errors

ObUsb::Plan makePlan(const ObDevice& d, int blocks) {
    ObUsb::Plan p;
    p.version = d.version;
    if (d.version == ObVersion::V3) {
        p.in_transfers = p.out_transfers = ob::kV3Transfers;
        p.in_packets = blocks;
        p.in_length = blocks * ob::kV3InPacketLen;
        p.out_packets = blocks * ob::kV3InFrames / ob::kV3OutFrames;
        p.out_length = p.out_packets * ob::kV3OutPacketLen;
        p.timeout_ms = 0;   // isochronous transfers have none
    } else {
        p.in_transfers = ob::kV2InTransfers;
        p.out_transfers = ob::kV2OutTransfers;
        p.in_length = blocks * ob::v2BlockLen(d.outputs, d.output_count);
        p.out_length = blocks * ob::v2BlockLen(d.inputs, d.input_count);
        // libusb's timeout runs from the submit, and a queued request first waits for the ones ahead of it: those
        // transfers' audio on top of Overwitch's 10 ms (low 10 + 3 = 13 ms, safe 10 + 7 = 17 ms).
        const double transferMs = 1000.0 * blocks * obFramesPerBlock(d.version) / kObRate;
        const int ahead = std::max(p.in_transfers, p.out_transfers) - 1;
        p.timeout_ms = ob::kV2TimeoutMs + unsigned(std::ceil(ahead * transferMs - 1e-9));
    }
    return p;
}

} // namespace

ObUsb::Status obClassifyUsbError(int libusb_error, int err_no) {
    if (libusb_error == 0) return ObUsb::Status::Ok;
    if (err_no == ENOSPC || libusb_error == -11) return ObUsb::Status::Bandwidth;   // LIBUSB_ERROR_NO_MEM
    if (libusb_error == -4) return ObUsb::Status::NoDevice;                         // LIBUSB_ERROR_NO_DEVICE
    return ObUsb::Status::Failed;
}

OverbridgeBackend::OverbridgeBackend(const ObDevice& d, const UsbDeviceInfo& u, Profile profile,
                                     std::unique_ptr<ObUsb> usb, Hooks hooks)
    : dev_(d), desc_(obDescribe(d, u, profile)), usb_(std::move(usb)), hooks_(std::move(hooks)) {
    blocks_ = obBlocksPerTransfer(d, profile);
    framesPerTransfer_ = blocks_ * obFramesPerBlock(d.version);
    plan_ = makePlan(d, blocks_);
    if (!hooks_.clock) hooks_.clock = monotonicSeconds;
    // Room for the largest transfer either way: v3 IN can carry 7 frames per packet, v3 OUT 49 per packet.
    const int inFrames = d.version == ObVersion::V3 ? blocks_ * ob::kV3InMaxFrames : framesPerTransfer_;
    const int outFrames = d.version == ObVersion::V3 ? plan_.out_packets * ob::kV3OutMaxFrames : framesPerTransfer_;
    inFrames_.assign(size_t(inFrames) * size_t(d.output_count), 0.0f);
    outFrames_.assign(size_t(outFrames) * size_t(d.input_count), 0.0f);
    v3Clock_.reset(framesPerTransfer_);
}

OverbridgeBackend::~OverbridgeBackend() { stop(); }

void OverbridgeBackend::logf(const char* fmt, ...) {
    char text[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (hooks_.log) hooks_.log(text);
    else if (Log* l = Log::global()) l->rt("%s", text);
}

bool OverbridgeBackend::start(Callbacks cb, std::string& why) {
    if (started_.load() || stopping_.load()) { why = "already started"; return false; }
    cb_ = std::move(cb);
    nextAttempt_ = hooks_.clock();   // the first attempt at once
    usb_stats_.since.store(nextAttempt_);
    started_ = true;
    if (!hooks_.manual) thread_ = std::thread([this] { threadMain(); });
    return true;
}

void OverbridgeBackend::stop() {
    if (!started_.load() || stopping_.exchange(true)) return;
    {
        std::lock_guard<std::mutex> l(waitMutex_);   // so a thread about to wait sees stopping_
    }
    wake_.notify_all();
    usb_->wake();
    if (thread_.joinable()) thread_.join();
    running_ = false;   // before close(): completions it drains are ignored
    usb_->close();
}

void OverbridgeBackend::poll() {
    if (hooks_.manual && started_.load() && !stopping_.load()) step(false);
}

void OverbridgeBackend::threadMain() {
    std::string why;
    if (setRealtime(kUsbPriority, why)) logf("USB thread: SCHED_FIFO %d", kUsbPriority);
    else logf("USB thread: %s; running at normal priority", why.c_str());
    while (!stopping_.load(std::memory_order_relaxed)) step(true);
}

void OverbridgeBackend::step(bool may_wait) {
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
    const ObUsb::Status st = usb_->pump(may_wait ? kPumpMs : 0);
    if (failure_ == ObUsb::Status::Ok && st != ObUsb::Status::Ok && st != ObUsb::Status::Cancelled) {
        failure_ = st;
        failureWhy_ = "handling USB events";
    }
    if (failure_ != ObUsb::Status::Ok) fail(failure_, failureWhy_);
}

void OverbridgeBackend::attempt() {
    attempts_.fetch_add(1, std::memory_order_relaxed);
    std::string why;
    ObUsb::Status st = usb_->open(dev_, plan_, this, why);
    if (st != ObUsb::Status::Ok) { fail(st, why.c_str()); return; }

    // Engine state of a fresh stream (Overwitch: init_mem_v2/v3 and prepare_v2/v3).
    failure_ = ObUsb::Status::Ok;
    outCounter_ = 0;
    v3Synchronized_ = false;
    haveCounter_ = false;
    lastInNow_ = 0.0;
    v3Clock_.reset(framesPerTransfer_);
    for (int s = 0; s < plan_.out_transfers; ++s) {
        uint8_t* b = usb_->buffer(false, s);
        memset(b, 0, size_t(plan_.out_length));
        if (dev_.version == ObVersion::V3) {
            // Tonverk wants valid framing before any audio: framed silence with a running counter.
            std::fill(outFrames_.begin(), outFrames_.end(), 0.0f);
            ob::v3Encode(dev_.input_count, outFrames_.data(), framesPerTransfer_, b, plan_.out_packets, outCounter_);
        } else {
            // Overwitch sends its first OUT transfer as zeros with only the block headers set.
            const int blockLen = ob::v2BlockLen(dev_.inputs, dev_.input_count);
            for (int k = 0; k < blocks_; ++k) {
                b[size_t(k * blockLen)] = uint8_t(ob::kV2HostHeader >> 8);
                b[size_t(k * blockLen) + 1] = uint8_t(ob::kV2HostHeader);
            }
        }
    }
    running_ = true;   // completions are ours from here on
    for (int s = 0; s < plan_.in_transfers && st == ObUsb::Status::Ok; ++s) st = usb_->submit(true, s);
    for (int s = 0; s < plan_.out_transfers && st == ObUsb::Status::Ok; ++s) st = usb_->submit(false, s);
    if (st != ObUsb::Status::Ok) { fail(st, "submitting the first transfers"); return; }

    logf("streaming: %s, Overbridge %s, %d %s of %d frames per transfer%s", dev_.name,
         dev_.version == ObVersion::V3 ? "3" : dev_.version == ObVersion::V2_1 ? "2.1" : "2", blocks_,
         dev_.version == ObVersion::V3 ? "packets" : "blocks", obFramesPerBlock(dev_.version),
         attempts_.load() > 1 ? " (after failed attempts)" : "");
    lastLogged_ = -1;
    quickRetryUsed_ = false;
    if (!connected_) {
        connected_ = true;
        if (cb_.connection) cb_.connection(true);
    }
}

void OverbridgeBackend::fail(ObUsb::Status st, const char* why) {
    running_ = false;
    usb_->close();
    failure_ = ObUsb::Status::Ok;
    // R41's 30 s for bandwidth and a gone device; a generic failure gets one quick retry first.
    const bool quick = st == ObUsb::Status::Failed && !quickRetryUsed_;
    if (quick) quickRetryUsed_ = true;
    nextAttempt_ = hooks_.clock() + (quick ? kFirstFailedRetrySeconds : kRetrySeconds);
    if (connected_) {
        connected_ = false;
        if (cb_.connection) cb_.connection(false);
    }
    if (lastLogged_ == int(st)) return;   // the same failure again: already said
    lastLogged_ = int(st);
    switch (st) {
    case ObUsb::Status::Bandwidth:
        logf("USB bandwidth refused (%s); not connected, trying again every %.0f s", why, kRetrySeconds);
        break;
    case ObUsb::Status::NoDevice:
        logf("device gone (%s); not connected", why);
        break;
    default:
        if (quick)
            logf("cannot start the stream: %s; not connected, trying again in %.0f s, then every %.0f s", why,
                 kFirstFailedRetrySeconds, kRetrySeconds);
        else
            logf("cannot start the stream: %s; not connected, trying again every %.0f s", why, kRetrySeconds);
        break;
    }
}

void OverbridgeBackend::resubmit(bool in, int slot) {
    const ObUsb::Status st = usb_->submit(in, slot);
    if (st != ObUsb::Status::Ok && failure_ == ObUsb::Status::Ok) {
        failure_ = st;
        failureWhy_ = in ? "resubmitting an IN transfer" : "resubmitting an OUT transfer";
    }
}

namespace {

uint64_t nanos(double from, double to) { return to > from ? uint64_t((to - from) * 1e9) : 0; }

// Single writer (the USB thread); a reset racing it may lose one value: diagnostics only.
void raiseMax(std::atomic<uint64_t>& max, uint64_t v) {
    if (v > max.load(std::memory_order_relaxed)) max.store(v, std::memory_order_relaxed);
}

void bump(std::atomic<uint64_t>& a, uint64_t v) { a.fetch_add(v, std::memory_order_relaxed); }

} // namespace

// Every completion, on the USB thread (inside pump()). An IN transfer is decoded into inFrames_ and resubmitted
// before captured() runs (DeviceEngine: drift loop, resampler, rings), so the requests queued behind it plus this one
// keep the endpoint drained however long that takes (ruling 59). OUT must be filled before it goes back; the other
// OUT transfer in flight covers that time.
void OverbridgeBackend::completed(const ObUsb::Completion& c) {
    if (!running_.load(std::memory_order_relaxed) || stopping_.load(std::memory_order_relaxed) ||
        failure_ != ObUsb::Status::Ok || c.status == ObUsb::Status::Cancelled)
        return;
    if (c.status == ObUsb::Status::NoDevice) {
        failure_ = ObUsb::Status::NoDevice;
        failureWhy_ = c.in ? "IN transfer" : "OUT transfer";
        return;
    }
    if (c.status != ObUsb::Status::Ok) {
        bump(c.in ? usb_stats_.inFailed : usb_stats_.outFailed, 1);
        if (transferErrors_++ % kErrorReportPeriod == 0)
            logf("%s transfer failed (%llu so far); the stream goes on", c.in ? "IN" : "OUT",
                 (unsigned long long)transferErrors_);
    }
    if (c.in) {
        int frames = -1;
        if (c.status == ObUsb::Status::Ok) frames = dev_.version == ObVersion::V3 ? inV3(c) : inV2(c);
        else haveCounter_ = false;   // what it carried is our loss, counted as failed, not as the device's
        resubmit(true, c.slot);   // the cycle goes on even if this transfer failed (Overwitch)
        const double resubmitted = hooks_.clock();
        if (frames >= 0 && cb_.captured) cb_.captured(inFrames_.data(), frames, c.now);
        const double done = hooks_.clock();
        if (c.status == ObUsb::Status::Ok) bump(usb_stats_.inOk, 1);
        bump(usb_stats_.inHandlingNs, nanos(c.now, done));
        raiseMax(usb_stats_.inHandlingMaxNs, nanos(c.now, done));
        bump(usb_stats_.inResubmitNs, nanos(c.now, resubmitted));
        raiseMax(usb_stats_.inResubmitMaxNs, nanos(c.now, resubmitted));
        if (lastInNow_ > 0.0) raiseMax(usb_stats_.inIntervalMaxNs, nanos(lastInNow_, c.now));
        lastInNow_ = c.now;
        return;
    }
    if (c.status == ObUsb::Status::Ok || dev_.version != ObVersion::V3) {
        // v2 refills OUT even after an error (cb_xfr_audio_out_v2), v3 only after a completed transfer.
        const int frames = dev_.version == ObVersion::V3 ? v3Clock_.next(v3Synchronized_, plan_.out_packets)
                                                         : framesPerTransfer_;
        fillOut(c.slot, frames, c.now);
    }
    resubmit(false, c.slot);
    if (c.status == ObUsb::Status::Ok) bump(usb_stats_.outOk, 1);
    raiseMax(usb_stats_.outHandlingMaxNs, nanos(c.now, hooks_.clock()));
}

// Decodes into inFrames_; returns the frames for captured().
int OverbridgeBackend::inV2(const ObUsb::Completion& c) {
    ob::v2Decode(dev_.version, dev_.outputs, dev_.output_count, c.data, c.actual_length, blocks_, inFrames_.data());
    if (c.actual_length < plan_.in_length) bump(usb_stats_.inShort, 1);
    // The device's frame counter (header bytes 2-3, big-endian): +7 per block when nothing was lost. Diagnostics
    // only (Overwitch does not read it for v2); the frames still go on as delivered.
    const int blockLen = ob::v2BlockLen(dev_.outputs, dev_.output_count);
    const int whole = std::min(blocks_, c.actual_length < 0 ? 0 : c.actual_length / blockLen);
    for (int b = 0; b < whole; ++b) {
        const uint8_t* h = c.data + size_t(b) * size_t(blockLen);
        const uint16_t counter = uint16_t(h[2] << 8 | h[3]);
        if (haveCounter_) {
            const uint16_t step = uint16_t(counter - lastCounter_);
            if (step != ob::kV2FramesPerBlock) {
                bump(usb_stats_.irregular, 1);
                if (b == 0) bump(usb_stats_.irregularAtStart, 1);
                if (step > ob::kV2FramesPerBlock && step < 0x8000)
                    bump(usb_stats_.lostFrames, uint64_t(step - ob::kV2FramesPerBlock));
                usb_stats_.lastStep.store(step, std::memory_order_relaxed);
                usb_stats_.lastGapBlock.store(b, std::memory_order_relaxed);
            }
        }
        lastCounter_ = counter;
        haveCounter_ = true;
    }
    if (whole < blocks_) haveCounter_ = false;   // a gap of our own (short transfer): not the device's
    return framesPerTransfer_;
}

// Decodes into inFrames_; returns the frames for captured(), or -1 (not synchronized yet: nothing to deliver).
int OverbridgeBackend::inV3(const ObUsb::Completion& c) {
    std::fill(inFrames_.begin(), inFrames_.end(), 0.0f);
    const int valid = c.packet_length
                          ? ob::v3Decode(dev_.output_count, c.data, c.packet_length, plan_.in_packets, inFrames_.data())
                          : 0;
    if (!v3Synchronized_) {
        if (valid < framesPerTransfer_ - 1 || valid > framesPerTransfer_ + 1) return -1;
        v3Synchronized_ = true;
        logf("v3 stream synchronized");
    }
    // After synchronization the device's own count is followed (it is the clock), unless the transfer was empty.
    const bool timing = valid > 0 && valid <= plan_.in_packets * ob::kV3InMaxFrames;
    const int frames = timing ? valid : framesPerTransfer_;
    v3Clock_.push(frames);
    return frames;
}

OverbridgeBackend::UsbStats OverbridgeBackend::usbStats(bool reset) {
    auto take = [reset](std::atomic<uint64_t>& a) {
        return reset ? a.exchange(0, std::memory_order_relaxed) : a.load(std::memory_order_relaxed);
    };
    UsbStats s{};
    const double now = hooks_.clock();
    s.seconds = now - (reset ? usb_stats_.since.exchange(now) : usb_stats_.since.load());
    s.inTransfers = take(usb_stats_.inOk);
    s.inExpected = framesPerTransfer_ > 0 && s.seconds > 0.0
                       ? uint64_t(std::llround(s.seconds * kObRate / framesPerTransfer_))
                       : 0;
    s.inShort = take(usb_stats_.inShort);
    s.inFailed = take(usb_stats_.inFailed);
    s.outTransfers = take(usb_stats_.outOk);
    s.outFailed = take(usb_stats_.outFailed);
    s.counterIrregular = take(usb_stats_.irregular);
    s.counterIrregularAtStart = take(usb_stats_.irregularAtStart);
    s.lostFrames = take(usb_stats_.lostFrames);
    s.lastStep = reset ? usb_stats_.lastStep.exchange(-1) : usb_stats_.lastStep.load();
    s.lastGapBlock = reset ? usb_stats_.lastGapBlock.exchange(-1) : usb_stats_.lastGapBlock.load();
    const uint64_t handled = s.inTransfers + s.inFailed;
    const double handling = double(take(usb_stats_.inHandlingNs)), resubmit = double(take(usb_stats_.inResubmitNs));
    s.inHandlingMeanUs = handled ? handling / double(handled) / 1e3 : 0.0;
    s.inResubmitMeanUs = handled ? resubmit / double(handled) / 1e3 : 0.0;
    s.inHandlingMaxUs = double(take(usb_stats_.inHandlingMaxNs)) / 1e3;
    s.inResubmitMaxUs = double(take(usb_stats_.inResubmitMaxNs)) / 1e3;
    s.inIntervalMaxUs = double(take(usb_stats_.inIntervalMaxNs)) / 1e3;
    s.outHandlingMaxUs = double(take(usb_stats_.outHandlingMaxNs)) / 1e3;
    return s;
}

std::string OverbridgeBackend::diagnostics() {
    const UsbStats s = usbStats(true);
    char text[600];
    snprintf(text, sizeof text,
             "IN %llu of %llu expected (%.1f %%), %llu short, %llu failed, %d in flight; OUT %llu, %llu failed, %d in "
             "flight; device counter: %llu irregular (%llu at a transfer start), %llu frames lost, last step %d at "
             "block %d; IN callback mean %.0f max %.0f us, completion to resubmit mean %.0f max %.0f us, completion "
             "interval max %.0f us (nominal %.0f); OUT callback max %.0f us",
             (unsigned long long)s.inTransfers, (unsigned long long)s.inExpected,
             s.inExpected ? 100.0 * double(s.inTransfers) / double(s.inExpected) : 0.0,
             (unsigned long long)s.inShort, (unsigned long long)s.inFailed, plan_.in_transfers,
             (unsigned long long)s.outTransfers, (unsigned long long)s.outFailed, plan_.out_transfers,
             (unsigned long long)s.counterIrregular, (unsigned long long)s.counterIrregularAtStart,
             (unsigned long long)s.lostFrames, s.lastStep, s.lastGapBlock, s.inHandlingMeanUs, s.inHandlingMaxUs,
             s.inResubmitMeanUs, s.inResubmitMaxUs, s.inIntervalMaxUs, 1e6 * framesPerTransfer_ / kObRate,
             s.outHandlingMaxUs);
    return text;
}

void OverbridgeBackend::fillOut(int slot, int frames, double now) {
    const int channels = dev_.input_count;
    int filled = 0;
    if (cb_.wantPlayback) filled = cb_.wantPlayback(outFrames_.data(), frames, now);
    if (filled < 0 || filled > frames) filled = filled < 0 ? 0 : frames;
    if (filled < frames)
        std::fill(outFrames_.begin() + ptrdiff_t(filled) * channels, outFrames_.begin() + ptrdiff_t(frames) * channels,
                  0.0f);
    uint8_t* b = usb_->buffer(false, slot);
    if (dev_.version == ObVersion::V3)
        ob::v3Encode(channels, outFrames_.data(), frames, b, plan_.out_packets, outCounter_);
    else
        ob::v2Encode(dev_.version, dev_.inputs, dev_.input_count, outFrames_.data(), blocks_, b, outCounter_);
}

std::unique_ptr<Backend> makeOverbridgeBackend(const UsbDeviceInfo& u, Profile profile, std::unique_ptr<ObUsb> usb,
                                               OverbridgeBackend::Hooks hooks) {
    std::string why;
    const ObDevice* d = obDeviceFor(u, why);
    if (!d) {
        if (hooks.log) hooks.log(why.c_str());
        else if (Log* l = Log::global()) l->line("%s", why.c_str());
        return nullptr;
    }
    return std::make_unique<OverbridgeBackend>(*d, u, profile, std::move(usb), std::move(hooks));
}

} // namespace bridge
