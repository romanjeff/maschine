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
        p.in_transfers = p.out_transfers = 1;
        p.in_length = blocks * ob::v2BlockLen(d.outputs, d.output_count);
        p.out_length = blocks * ob::v2BlockLen(d.inputs, d.input_count);
        p.timeout_ms = ob::kV2TimeoutMs;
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

// Every completion, on the USB thread (inside pump()).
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
        if (transferErrors_++ % kErrorReportPeriod == 0)
            logf("%s transfer failed (%llu so far); the stream goes on", c.in ? "IN" : "OUT",
                 (unsigned long long)transferErrors_);
    }
    if (c.in) {
        if (c.status == ObUsb::Status::Ok) {
            if (dev_.version == ObVersion::V3) inV3(c);
            else inV2(c);
        }
    } else if (c.status == ObUsb::Status::Ok || dev_.version != ObVersion::V3) {
        // v2 refills OUT even after an error (cb_xfr_audio_out_v2), v3 only after a completed transfer.
        const int frames = dev_.version == ObVersion::V3 ? v3Clock_.next(v3Synchronized_, plan_.out_packets)
                                                         : framesPerTransfer_;
        fillOut(c.slot, frames, c.now);
    }
    resubmit(c.in, c.slot);   // the cycle goes on even if this transfer failed (Overwitch)
}

void OverbridgeBackend::inV2(const ObUsb::Completion& c) {
    ob::v2Decode(dev_.version, dev_.outputs, dev_.output_count, c.data, c.actual_length, blocks_, inFrames_.data());
    if (cb_.captured) cb_.captured(inFrames_.data(), framesPerTransfer_, c.now);
}

void OverbridgeBackend::inV3(const ObUsb::Completion& c) {
    std::fill(inFrames_.begin(), inFrames_.end(), 0.0f);
    const int valid = c.packet_length
                          ? ob::v3Decode(dev_.output_count, c.data, c.packet_length, plan_.in_packets, inFrames_.data())
                          : 0;
    if (!v3Synchronized_) {
        if (valid < framesPerTransfer_ - 1 || valid > framesPerTransfer_ + 1) return;
        v3Synchronized_ = true;
        logf("v3 stream synchronized");
    }
    // After synchronization the device's own count is followed (it is the clock), unless the transfer was empty.
    const bool timing = valid > 0 && valid <= plan_.in_packets * ob::kV3InMaxFrames;
    const int frames = timing ? valid : framesPerTransfer_;
    v3Clock_.push(frames);
    if (cb_.captured) cb_.captured(inFrames_.data(), frames, c.now);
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
