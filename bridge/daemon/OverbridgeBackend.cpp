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
constexpr double kLagReported = 0.002;    // processing lag beyond this is counted in the "usb:" line

uint32_t pow2AtLeast(uint32_t n) {
    uint32_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

int flightOr(int v, int fallback) { return v >= 1 && v <= ObFlight::kMax ? v : fallback; }

ObUsb::Plan makePlan(const ObDevice& d, int blocks, ObFlight flight) {
    ObUsb::Plan p;
    p.version = d.version;
    if (d.version == ObVersion::V3) {
        p.in_transfers = p.out_transfers = ob::kV3Transfers;   // the knob is for v2 / 2.1 only
        p.in_packets = blocks;
        p.in_length = blocks * ob::kV3InPacketLen;
        p.out_packets = blocks * ob::kV3InFrames / ob::kV3OutFrames;
        p.out_length = p.out_packets * ob::kV3OutPacketLen;
        p.timeout_ms = 0;   // isochronous transfers have none
    } else {
        p.in_transfers = flightOr(flight.in, ob::kV2InTransfers);
        p.out_transfers = flightOr(flight.out, ob::kV2OutTransfers);
        p.in_length = blocks * ob::v2BlockLen(d.outputs, d.output_count);
        p.out_length = blocks * ob::v2BlockLen(d.inputs, d.input_count);
        // libusb's timeout runs from the submit, and a queued request first waits for the ones ahead of it: those
        // transfers' audio on top of Overwitch's 10 ms (1 / 1: 10 ms; 3 in flight: low 13 ms, safe 17 ms).
        const double transferMs = 1000.0 * blocks * obFramesPerBlock(d.version) / kObRate;
        const int ahead = std::max(p.in_transfers, p.out_transfers) - 1;
        p.timeout_ms = ob::kV2TimeoutMs + unsigned(std::ceil(ahead * transferMs - 1e-9));
    }
    return p;
}

uint64_t nanos(double from, double to) { return to > from ? uint64_t((to - from) * 1e9) : 0; }

// Single writer per counter; a reset racing it may lose one value: diagnostics only.
void raiseMax(std::atomic<uint64_t>& max, uint64_t v) {
    if (v > max.load(std::memory_order_relaxed)) max.store(v, std::memory_order_relaxed);
}
void raiseMax(std::atomic<uint32_t>& max, uint32_t v) {
    if (v > max.load(std::memory_order_relaxed)) max.store(v, std::memory_order_relaxed);
}

void bump(std::atomic<uint64_t>& a, uint64_t v) { a.fetch_add(v, std::memory_order_relaxed); }

} // namespace

ObUsb::Status obClassifyUsbError(int libusb_error, int err_no) {
    if (libusb_error == 0) return ObUsb::Status::Ok;
    if (err_no == ENOSPC || libusb_error == -11) return ObUsb::Status::Bandwidth;   // LIBUSB_ERROR_NO_MEM
    if (libusb_error == -4) return ObUsb::Status::NoDevice;                         // LIBUSB_ERROR_NO_DEVICE
    return ObUsb::Status::Failed;
}

OverbridgeBackend::OverbridgeBackend(const ObDevice& d, const UsbDeviceInfo& u, Profile profile,
                                     std::unique_ptr<ObUsb> usb, Hooks hooks, ObFlight flight)
    : dev_(d), desc_(obDescribe(d, u, profile)), flight_(flight), usb_(std::move(usb)), hooks_(std::move(hooks)) {
    blocks_ = obBlocksPerTransfer(d, profile);
    framesPerTransfer_ = blocks_ * obFramesPerBlock(d.version);
    plan_ = makePlan(d, blocks_, flight_);
    if (!hooks_.clock) hooks_.clock = monotonicSeconds;
    if (!hooks_.processClock) hooks_.processClock = hooks_.clock;
    // Room for the largest transfer either way: v3 IN can carry 7 frames per packet, v3 OUT 49 per packet.
    maxInFrames_ = d.version == ObVersion::V3 ? blocks_ * ob::kV3InMaxFrames : framesPerTransfer_;
    maxOutFrames_ = d.version == ObVersion::V3 ? plan_.out_packets * ob::kV3OutMaxFrames : framesPerTransfer_;
    const size_t inCh = size_t(std::max(d.output_count, 1)), outCh = size_t(std::max(d.input_count, 1));
    outFrames_.assign(size_t(maxOutFrames_) * outCh, 0.0f);
    // The queues: made and written once here (the daemon does not mlockall; this touches every page now, not in a
    // callback). 48 channels at safe: 32 x 168 x 48 x 4 bytes = 1 MB.
    inSlotFloats_ = size_t(maxInFrames_) * inCh;
    inPool_.assign(size_t(kInRing) * inSlotFloats_, 0.0f);
    inItems_.assign(kInRing, InItem{});
    outCap_ = pow2AtLeast(uint32_t((std::max(plan_.out_transfers, 1) + 3) * maxOutFrames_));
    outRing_.assign(size_t(outCap_) * outCh, 0.0f);
    outScratch_.assign(size_t(maxOutFrames_) * outCh, 0.0f);
    inRaw_.assign(size_t(std::max(plan_.in_length, 1)), 0);
    inRawPackets_.assign(size_t(std::max(plan_.in_packets, 1)), 0);
    v3Clock_.reset(framesPerTransfer_);
}

OverbridgeBackend::~OverbridgeBackend() { stop(); }

void OverbridgeBackend::logf(const char* fmt, ...) {
    char text[240];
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
    if (dev_.version == ObVersion::V3 && flight_.set())
        logf("usb_in_flight / usb_out_flight (config.json) are for Overbridge 2 only; %s keeps %d IN / %d OUT",
             dev_.name, plan_.in_transfers, plan_.out_transfers);
    nextAttempt_ = hooks_.clock();   // the first attempt at once
    {
        std::lock_guard<std::mutex> l(timeMutex_);
        periodStart_ = nextAttempt_;
        streamStart_ = -1.0;
        streamedInPeriod_ = 0.0;
    }
    started_ = true;
    if (!hooks_.manual) {
        // The consumer first: it is there before anything can be queued.
        processThread_ = std::thread([this] { processMain(); });
        thread_ = std::thread([this] { threadMain(); });
    }
    return true;
}

void OverbridgeBackend::stop() {
    if (!started_.load() || stopping_.exchange(true)) return;
    {
        std::lock_guard<std::mutex> l(waitMutex_);   // so a thread about to wait sees stopping_
    }
    waitCv_.notify_all();
    usb_->wake();
    wake_.post();
    // The producer first: after this join nothing is queued any more, so the consumer cannot miss a wake-up.
    if (thread_.joinable()) thread_.join();
    running_ = false;   // before close(): completions it drains are ignored
    usb_->close();
    wake_.post();
    if (processThread_.joinable()) processThread_.join();   // it leaves without draining the queue
}

void OverbridgeBackend::poll() {
    if (!hooks_.manual || !started_.load() || stopping_.load()) return;
    step(false);
    if (!hooks_.manualProcess)
        while (processOne()) {
        }
}

int OverbridgeBackend::inQueued() const {
    return int(inTail_.load(std::memory_order_acquire) - inHead_.load(std::memory_order_acquire));
}

double OverbridgeBackend::oldestQueuedTime() const {
    const uint32_t h = inHead_.load(std::memory_order_relaxed);
    if (h == inTail_.load(std::memory_order_acquire)) return -1.0;
    return inItems_[h % kInRing].now;
}

void OverbridgeBackend::threadMain() {
    std::string why;
    if (setRealtime(kUsbPriority, why)) logf("USB thread: SCHED_FIFO %d", kUsbPriority);
    else logf("USB thread: %s; running at normal priority", why.c_str());
    while (!stopping_.load(std::memory_order_relaxed)) step(true);
}

// ---- processing thread ----

void OverbridgeBackend::processMain() {
    std::string why;
    if (setRealtime(kProcessPriority, why)) logf("processing thread: SCHED_FIFO %d", kProcessPriority);
    else logf("processing thread: %s; running at normal priority", why.c_str());
    while (!stopping_.load(std::memory_order_acquire)) {
        const uint32_t seen = wake_.sequence();
        while (!stopping_.load(std::memory_order_relaxed) && processOne()) {
        }
        if (stopping_.load(std::memory_order_acquire)) break;
        // Empty, and the connection is up to date. Sleep unless something came meanwhile (Realtime.h Wake).
        wake_.prepareWait();
        if (inQueued() == 0 && !stopping_.load(std::memory_order_acquire)) wake_.wait(seen, kWaitMs);
        wake_.doneWaiting();
    }
}

bool OverbridgeBackend::processOne() {
    const uint32_t h = inHead_.load(std::memory_order_relaxed);
    if (h == inTail_.load(std::memory_order_acquire)) {
        syncConnection(streamGen_.load(std::memory_order_acquire));
        return false;
    }
    const uint32_t i = h % kInRing;
    processItem(inItems_[i], inPool_.data() + size_t(i) * inSlotFloats_);
    inHead_.store(h + 1, std::memory_order_release);
    return true;
}

// Every step of the stream generation is one change of the connected state (odd: disconnected).
void OverbridgeBackend::syncConnection(uint32_t gen) {
    while (int32_t(gen - lastGen_) > 0) {
        ++lastGen_;
        if (cb_.connection) cb_.connection(lastGen_ % 2 == 0);
    }
}

void OverbridgeBackend::processItem(const InItem& it, const float* frames) {
    if (int32_t(it.gen - lastGen_) < 0) return;   // a transfer of a stream that has failed since: never delivered
    syncConnection(it.gen);
    const double start = hooks_.processClock();
    const uint64_t lag = nanos(it.now, start);
    bump(usb_stats_.lagNs, lag);
    raiseMax(usb_stats_.lagMaxNs, lag);
    if (lag > uint64_t(kLagReported * 1e9)) bump(usb_stats_.lagOver2ms, 1);
    if (it.lostBefore > 0 && cb_.lost) cb_.lost(it.lostBefore, it.lostNow);
    if (cb_.captured) cb_.captured(frames, it.frames, it.now);
    topUpOut(it.now);
    const uint64_t took = nanos(start, hooks_.processClock());
    bump(usb_stats_.processed, 1);
    bump(usb_stats_.processNs, took);
    raiseMax(usb_stats_.processMaxNs, took);
}

// Keeps the OUT queue two transfers ahead (only with a wantPlayback(); Part 1 gives none).
void OverbridgeBackend::topUpOut(double now) {
    if (!cb_.wantPlayback) return;
    const size_t ch = size_t(std::max(dev_.input_count, 1));
    const uint32_t want = uint32_t(2 * framesPerTransfer_);
    for (int guard = 0; guard < 4; ++guard) {
        const uint32_t t = outTail_.load(std::memory_order_relaxed);
        const uint32_t used = t - outHead_.load(std::memory_order_acquire);
        if (used >= want) break;
        const int n = int(std::min<uint32_t>(uint32_t(framesPerTransfer_), outCap_ - used));
        if (n <= 0) break;
        int filled = cb_.wantPlayback(outScratch_.data(), n, now);
        if (filled < 0 || filled > n) filled = filled < 0 ? 0 : n;
        std::fill(outScratch_.begin() + ptrdiff_t(size_t(filled) * ch), outScratch_.begin() + ptrdiff_t(size_t(n) * ch),
                  0.0f);
        const uint32_t at = t & (outCap_ - 1);
        const uint32_t first = std::min<uint32_t>(uint32_t(n), outCap_ - at);
        std::copy_n(outScratch_.data(), size_t(first) * ch, outRing_.data() + size_t(at) * ch);
        std::copy_n(outScratch_.data() + size_t(first) * ch, size_t(uint32_t(n) - first) * ch, outRing_.data());
        outTail_.store(t + uint32_t(n), std::memory_order_release);
    }
}

// ---- USB thread ----

void OverbridgeBackend::step(bool may_wait) {
    if (!running_.load(std::memory_order_relaxed)) {
        const double now = hooks_.clock();
        if (now >= nextAttempt_) {
            attempt();
        } else if (may_wait) {
            const double wait = std::min(nextAttempt_ - now, 1.0);
            std::unique_lock<std::mutex> l(waitMutex_);
            waitCv_.wait_for(l, std::chrono::duration<double>(wait), [this] { return stopping_.load(); });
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

void OverbridgeBackend::setGen(uint32_t gen) {
    streamGen_.store(gen, std::memory_order_release);
    wake_.post();   // the processing thread delivers connection() even with nothing queued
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
    pendingLost_ = 0;
    v3Clock_.reset(framesPerTransfer_);
    // What the last stream left in the OUT queue is dropped (this thread is its consumer).
    outHead_.store(outTail_.load(std::memory_order_acquire), std::memory_order_release);
    // Every OUT slot goes out as framed silence with a running counter (v2: 0, 7 x blocks, ... per slot, as the
    // stream goes on; Tonverk wants valid framing before any audio).
    std::fill(outFrames_.begin(), outFrames_.end(), 0.0f);
    for (int s = 0; s < plan_.out_transfers; ++s) {
        uint8_t* b = usb_->buffer(false, s);
        memset(b, 0, size_t(plan_.out_length));
        encodeOut(s, framesPerTransfer_);
    }
    running_ = true;   // completions are ours from here on (they come only from pump())
    for (int s = 0; s < plan_.in_transfers && st == ObUsb::Status::Ok; ++s) st = usb_->submit(true, s);
    for (int s = 0; s < plan_.out_transfers && st == ObUsb::Status::Ok; ++s) st = usb_->submit(false, s);
    if (st != ObUsb::Status::Ok) { fail(st, "submitting the first transfers"); return; }
    {
        std::lock_guard<std::mutex> l(timeMutex_);
        streamStart_ = hooks_.clock();
    }

    logf("streaming: %s, Overbridge %s, %d %s of %d frames per transfer, %d IN / %d OUT in flight%s%s", dev_.name,
         dev_.version == ObVersion::V3 ? "3" : dev_.version == ObVersion::V2_1 ? "2.1" : "2", blocks_,
         dev_.version == ObVersion::V3 ? "packets" : "blocks", obFramesPerBlock(dev_.version), plan_.in_transfers,
         plan_.out_transfers,
         flight_.set() && dev_.version != ObVersion::V3 ? " (usb_*_flight from config.json, experimental)" : "",
         attempts_.load() > 1 ? " (after failed attempts)" : "");
    lastLogged_ = -1;
    quickRetryUsed_ = false;
    if (!connected_) {
        connected_ = true;
        setGen(streamGen_.load(std::memory_order_relaxed) + 1);
    }
}

void OverbridgeBackend::fail(ObUsb::Status st, const char* why) {
    running_ = false;
    usb_->close();
    failure_ = ObUsb::Status::Ok;
    const double now = hooks_.clock();
    {
        std::lock_guard<std::mutex> l(timeMutex_);
        if (streamStart_ >= 0.0) streamedInPeriod_ += std::max(0.0, now - std::max(streamStart_, periodStart_));
        streamStart_ = -1.0;
    }
    // R41's 30 s for bandwidth and a gone device; a generic failure gets one quick retry first.
    const bool quick = st == ObUsb::Status::Failed && !quickRetryUsed_;
    if (quick) quickRetryUsed_ = true;
    nextAttempt_ = now + (quick ? kFirstFailedRetrySeconds : kRetrySeconds);
    if (connected_) {
        connected_ = false;
        setGen(streamGen_.load(std::memory_order_relaxed) + 1);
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

// Every completion, on the USB thread (inside pump()). Only conversion, the resubmit and the queues: no callback of
// the engine runs here (ruling 60).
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
    if (c.in) completedIn(c);
    else completedOut(c);
}

// Copy the transfer out (a memcpy: a few us), resubmit at once, then decode the copy into the IN queue's next slot
// (or, with the queue full, only read its counter) and publish. The decode (about 40 us at 48 channels and 168
// frames on the PC, some 5x that on the Atom) therefore never delays the next request to the device; the transfer's
// buffer is never touched after the resubmit.
void OverbridgeBackend::completedIn(const ObUsb::Completion& c) {
    ObUsb::Completion copy = c;
    if (c.status == ObUsb::Status::Ok) {
        const size_t len = dev_.version == ObVersion::V3 ? size_t(plan_.in_length)   // packets at fixed offsets
                                                         : size_t(std::clamp(c.actual_length, 0, plan_.in_length));
        memcpy(inRaw_.data(), c.data, len);
        if (c.packet_length) std::copy_n(c.packet_length, plan_.in_packets, inRawPackets_.data());
        copy.data = inRaw_.data();
        copy.packet_length = c.packet_length ? inRawPackets_.data() : nullptr;
    }
    resubmit(true, c.slot);      // the cycle goes on even if this transfer failed (Overwitch)
    const double resubmitted = hooks_.clock();
    const uint32_t tail = inTail_.load(std::memory_order_relaxed);
    const uint32_t queued = tail - inHead_.load(std::memory_order_acquire);
    const bool room = queued < kInRing;
    float* slot = room ? inPool_.data() + size_t(tail % kInRing) * inSlotFloats_ : nullptr;
    int frames = -1;
    if (c.status == ObUsb::Status::Ok) frames = dev_.version == ObVersion::V3 ? inV3(copy, slot) : inV2(copy, slot);
    else haveCounter_ = false;   // what it carried is our loss, counted as failed, not as the device's
    if (frames > 0) {
        if (room) {
            inItems_[tail % kInRing] = InItem{c.now, frames, streamGen_.load(std::memory_order_relaxed), pendingLost_,
                                             pendingLostNow_};
            pendingLost_ = 0;
            inTail_.store(tail + 1, std::memory_order_release);
            raiseMax(usb_stats_.ringHigh, queued + 1);
            wake_.post();
        } else {
            // The processing thread is too far behind: the frames are counted and reach the engine as lost().
            bump(usb_stats_.overflows, 1);
            bump(usb_stats_.overflowFrames, uint64_t(frames));
            if (pendingLost_ < (1 << 30)) pendingLost_ += frames;   // a stuck consumer must not overflow it
            pendingLostNow_ = c.now;
        }
    }
    const double done = hooks_.clock();
    if (c.status == ObUsb::Status::Ok) bump(usb_stats_.inOk, 1);
    bump(usb_stats_.inCallbackNs, nanos(c.now, done));
    raiseMax(usb_stats_.inCallbackMaxNs, nanos(c.now, done));
    bump(usb_stats_.inResubmitNs, nanos(c.now, resubmitted));
    raiseMax(usb_stats_.inResubmitMaxNs, nanos(c.now, resubmitted));
    if (lastInNow_ > 0.0) raiseMax(usb_stats_.inIntervalMaxNs, nanos(lastInNow_, c.now));
    lastInNow_ = c.now;
}

// OUT must be filled before it goes back (one buffer per transfer): pop, encode, resubmit.
void OverbridgeBackend::completedOut(const ObUsb::Completion& c) {
    if (c.status == ObUsb::Status::Ok || dev_.version != ObVersion::V3) {
        // v2 refills OUT even after an error (cb_xfr_audio_out_v2), v3 only after a completed transfer.
        const int frames = dev_.version == ObVersion::V3 ? v3Clock_.next(v3Synchronized_, plan_.out_packets)
                                                         : framesPerTransfer_;
        const size_t ch = size_t(std::max(dev_.input_count, 1));
        int n = 0;
        if (cb_.wantPlayback) {
            const uint32_t h = outHead_.load(std::memory_order_relaxed);
            const uint32_t avail = outTail_.load(std::memory_order_acquire) - h;
            n = int(std::min<uint32_t>(avail, uint32_t(frames)));
            const uint32_t at = h & (outCap_ - 1);
            const uint32_t first = std::min<uint32_t>(uint32_t(n), outCap_ - at);
            std::copy_n(outRing_.data() + size_t(at) * ch, size_t(first) * ch, outFrames_.data());
            std::copy_n(outRing_.data(), size_t(uint32_t(n) - first) * ch, outFrames_.data() + size_t(first) * ch);
            outHead_.store(h + uint32_t(n), std::memory_order_release);
            if (n < frames) {
                bump(usb_stats_.outUnderruns, 1);
                bump(usb_stats_.outUnderrunFrames, uint64_t(frames - n));
            }
        }
        std::fill(outFrames_.begin() + ptrdiff_t(size_t(n) * ch), outFrames_.begin() + ptrdiff_t(size_t(frames) * ch),
                  0.0f);
        encodeOut(c.slot, frames);
    }
    resubmit(false, c.slot);
    if (c.status == ObUsb::Status::Ok) bump(usb_stats_.outOk, 1);
    raiseMax(usb_stats_.outCallbackMaxNs, nanos(c.now, hooks_.clock()));
}

// Decodes into `out` (nullptr: the queue is full, only the counter is read); returns the frames.
int OverbridgeBackend::inV2(const ObUsb::Completion& c, float* out) {
    if (out) ob::v2Decode(dev_.version, dev_.outputs, dev_.output_count, c.data, c.actual_length, blocks_, out);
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

// Decodes into `out` (nullptr: only counts); returns the frames, or -1 (not synchronized yet: nothing to deliver).
int OverbridgeBackend::inV3(const ObUsb::Completion& c, float* out) {
    float none = 0.0f;
    const int valid = !c.packet_length ? 0
                      : out ? ob::v3Decode(dev_.output_count, c.data, c.packet_length, plan_.in_packets, out)
                            : ob::v3Decode(0, c.data, c.packet_length, plan_.in_packets, &none);
    if (!v3Synchronized_) {
        if (valid < framesPerTransfer_ - 1 || valid > framesPerTransfer_ + 1) return -1;
        v3Synchronized_ = true;
        logf("v3 stream synchronized");
    }
    // After synchronization the device's own count is followed (it is the clock), unless the transfer was empty.
    const bool timing = valid > 0 && valid <= plan_.in_packets * ob::kV3InMaxFrames;
    const int frames = timing ? valid : framesPerTransfer_;
    if (out && frames > valid)
        std::fill(out + size_t(valid) * size_t(dev_.output_count), out + size_t(frames) * size_t(dev_.output_count),
                  0.0f);
    v3Clock_.push(frames);
    return frames;
}

void OverbridgeBackend::encodeOut(int slot, int frames) {
    uint8_t* b = usb_->buffer(false, slot);
    if (dev_.version == ObVersion::V3)
        ob::v3Encode(dev_.input_count, outFrames_.data(), frames, b, plan_.out_packets, outCounter_);
    else
        ob::v2Encode(dev_.version, dev_.inputs, dev_.input_count, outFrames_.data(), blocks_, b, outCounter_);
}

// ---- diagnostics ----

OverbridgeBackend::UsbStats OverbridgeBackend::usbStats(bool reset) {
    auto take = [reset](auto& a) {
        return reset ? a.exchange(0, std::memory_order_relaxed) : a.load(std::memory_order_relaxed);
    };
    UsbStats s{};
    const double now = hooks_.clock();
    {
        std::lock_guard<std::mutex> l(timeMutex_);
        s.seconds = now - periodStart_;
        s.streamSeconds = streamedInPeriod_ + (streamStart_ >= 0.0 ? std::max(0.0, now - std::max(streamStart_,
                                                                                                    periodStart_))
                                                                   : 0.0);
        if (reset) {
            periodStart_ = now;
            streamedInPeriod_ = 0.0;
        }
    }
    s.inTransfers = take(usb_stats_.inOk);
    s.inExpected = framesPerTransfer_ > 0 && s.streamSeconds > 0.0
                       ? uint64_t(std::llround(s.streamSeconds * kObRate / framesPerTransfer_))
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
    const double callback = double(take(usb_stats_.inCallbackNs)), resubmit = double(take(usb_stats_.inResubmitNs));
    s.inCallbackMeanUs = handled ? callback / double(handled) / 1e3 : 0.0;
    s.inResubmitMeanUs = handled ? resubmit / double(handled) / 1e3 : 0.0;
    s.inCallbackMaxUs = double(take(usb_stats_.inCallbackMaxNs)) / 1e3;
    s.inResubmitMaxUs = double(take(usb_stats_.inResubmitMaxNs)) / 1e3;
    s.inIntervalMaxUs = double(take(usb_stats_.inIntervalMaxNs)) / 1e3;
    s.outCallbackMaxUs = double(take(usb_stats_.outCallbackMaxNs)) / 1e3;
    s.ringHigh = take(usb_stats_.ringHigh);
    s.overflows = take(usb_stats_.overflows);
    s.overflowFrames = take(usb_stats_.overflowFrames);
    const uint64_t processed = take(usb_stats_.processed);
    const double processNs = double(take(usb_stats_.processNs)), lagNs = double(take(usb_stats_.lagNs));
    s.processMeanUs = processed ? processNs / double(processed) / 1e3 : 0.0;
    s.lagMeanUs = processed ? lagNs / double(processed) / 1e3 : 0.0;
    s.processMaxUs = double(take(usb_stats_.processMaxNs)) / 1e3;
    s.lagMaxUs = double(take(usb_stats_.lagMaxNs)) / 1e3;
    s.lagOver2ms = take(usb_stats_.lagOver2ms);
    s.outUnderruns = take(usb_stats_.outUnderruns);
    s.outUnderrunFrames = take(usb_stats_.outUnderrunFrames);
    const uint64_t wakes = wake_.wakeCalls();
    s.wakes = wakes - (reset ? usb_stats_.wakesAtReset.exchange(wakes) : usb_stats_.wakesAtReset.load());
    return s;
}

std::string OverbridgeBackend::diagnostics() {
    const UsbStats s = usbStats(true);
    char text[1200];
    snprintf(text, sizeof text,
             "IN %llu of %llu expected (%.1f %%) in %.1f s streaming, %llu short, %llu failed, %d in flight; OUT %llu, "
             "%llu failed, %d in flight, %llu underruns (%llu frames); device counter: %llu irregular (%llu at a "
             "transfer start), %llu frames lost, last step %d at block %d; IN callback mean %.0f max %.0f us, "
             "completion to resubmit mean %.0f max %.0f us, completion interval max %.0f us (nominal %.0f); OUT "
             "callback max %.0f us; queue max %u of %u, overflows %llu (%llu frames); processing mean %.0f max %.0f "
             "us, lag mean %.0f max %.0f us, %llu over 2 ms; wakes %llu",
             (unsigned long long)s.inTransfers, (unsigned long long)s.inExpected,
             s.inExpected ? 100.0 * double(s.inTransfers) / double(s.inExpected) : 0.0, s.streamSeconds,
             (unsigned long long)s.inShort, (unsigned long long)s.inFailed, plan_.in_transfers,
             (unsigned long long)s.outTransfers, (unsigned long long)s.outFailed, plan_.out_transfers,
             (unsigned long long)s.outUnderruns, (unsigned long long)s.outUnderrunFrames,
             (unsigned long long)s.counterIrregular, (unsigned long long)s.counterIrregularAtStart,
             (unsigned long long)s.lostFrames, s.lastStep, s.lastGapBlock, s.inCallbackMeanUs, s.inCallbackMaxUs,
             s.inResubmitMeanUs, s.inResubmitMaxUs, s.inIntervalMaxUs, 1e6 * framesPerTransfer_ / kObRate,
             s.outCallbackMaxUs, s.ringHigh, kInRing, (unsigned long long)s.overflows,
             (unsigned long long)s.overflowFrames, s.processMeanUs, s.processMaxUs, s.lagMeanUs, s.lagMaxUs,
             (unsigned long long)s.lagOver2ms, (unsigned long long)s.wakes);
    return text;
}

std::unique_ptr<Backend> makeOverbridgeBackend(const UsbDeviceInfo& u, Profile profile, std::unique_ptr<ObUsb> usb,
                                               OverbridgeBackend::Hooks hooks, ObFlight flight) {
    std::string why;
    const ObDevice* d = obDeviceFor(u, why);
    if (!d) {
        if (hooks.log) hooks.log(why.c_str());
        else if (Log* l = Log::global()) l->line("%s", why.c_str());
        return nullptr;
    }
    return std::make_unique<OverbridgeBackend>(*d, u, profile, std::move(usb), std::move(hooks), flight);
}

} // namespace bridge
