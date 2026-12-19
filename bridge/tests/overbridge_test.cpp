// The Overbridge back end without a USB device: the device table, the wire formats with hand-made transfers in
// Overwitch's layout (engine.h), and the stream logic against a fake ObUsb in manual mode (no thread, a test clock).
#include "core/Resampler.h"
#include "daemon/DeviceEngine.h"
#include "daemon/ObCodec.h"
#include "daemon/ObDevices.h"
#include "daemon/OverbridgeBackend.h"
#include "tests/Check.h"
#include "tests/ShmTest.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <random>
#include <string>
#include <vector>

using namespace bridge;

#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
constexpr bool kSanitized = true;    // timings mean nothing under the sanitizers
#else
constexpr bool kSanitized = false;
#endif

// ---------------------------------------------------------------------------------------------------------------
// Helpers

class FakeUsb : public ObUsb {
public:
    struct Pending {
        bool in;
        int slot;
        Status status;
        std::vector<uint8_t> bytes;   // copied into the IN buffer first (IN only)
        int actual;
        std::vector<int> packets;     // isochronous packet lengths
        double now;
    };
    std::deque<Status> openResults, submitResults;   // empty: Ok
    int opens = 0, closes = 0, submits = 0;
    Plan plan;
    Sink* sink = nullptr;
    bool isOpen = false;
    std::vector<std::vector<uint8_t>> in, out;
    std::vector<std::pair<bool, int>> submitted;
    std::deque<Pending> pending;

    Status open(const ObDevice&, const Plan& p, Sink* s, std::string& why) override {
        ++opens;
        const Status st = next(openResults);
        if (st != Status::Ok) { why = "fake open refused"; return st; }
        plan = p;
        sink = s;
        in.assign(size_t(p.in_transfers), std::vector<uint8_t>(size_t(p.in_length), 0));
        out.assign(size_t(p.out_transfers), std::vector<uint8_t>(size_t(p.out_length), 0));
        isOpen = true;
        return Status::Ok;
    }
    uint8_t* buffer(bool isIn, int slot) override { return (isIn ? in : out)[size_t(slot)].data(); }
    Status submit(bool isIn, int slot) override {
        ++submits;
        submitted.push_back({isIn, slot});
        return next(submitResults);
    }
    Status pump(int timeout_ms) override {
        if (pending.empty() && timeout_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        while (!pending.empty()) {
            Pending p = std::move(pending.front());
            pending.pop_front();
            if (p.in && !p.bytes.empty()) memcpy(in[size_t(p.slot)].data(), p.bytes.data(), p.bytes.size());
            const Completion c{p.in, p.slot, p.status, buffer(p.in, p.slot), p.actual,
                               p.packets.empty() ? nullptr : p.packets.data(), p.now};
            sink->completed(c);
        }
        return Status::Ok;
    }
    void wake() override {}
    void close() override {
        if (isOpen) ++closes;
        isOpen = false;
    }

    void completeIn(int slot, std::vector<uint8_t> bytes, double now, int actual = -1, std::vector<int> packets = {},
                    Status st = Status::Ok) {
        const int a = actual >= 0 ? actual : int(bytes.size());
        pending.push_back({true, slot, st, std::move(bytes), a, std::move(packets), now});
    }
    void completeOut(int slot, double now, Status st = Status::Ok) {
        pending.push_back({false, slot, st, {}, plan.out_length, {}, now});
    }

private:
    static Status next(std::deque<Status>& q) {
        if (q.empty()) return Status::Ok;
        const Status s = q.front();
        q.pop_front();
        return s;
    }
};

struct Harness {
    double t = 0.0;
    std::vector<std::string> lines;
    FakeUsb* usb = nullptr;
    std::unique_ptr<OverbridgeBackend> backend;

    Harness(uint16_t pid, Profile profile = Profile::Low, ObFlight flight = {}) {
        UsbDeviceInfo u;
        u.vid = kElektronVid;
        u.pid = pid;
        u.serial = "SER123";
        u.product = obDeviceByPid(pid) ? obDeviceByPid(pid)->name : "?";
        auto fake = std::make_unique<FakeUsb>();
        usb = fake.get();
        OverbridgeBackend::Hooks h;
        h.clock = [this] { return t; };
        h.log = [this](const char* line) { lines.push_back(line); };
        h.manual = true;
        backend = std::make_unique<OverbridgeBackend>(*obDeviceByPid(pid), u, profile, std::move(fake), h, flight);
    }
    int count(const char* text) const {
        int n = 0;
        for (const std::string& l : lines) n += l.find(text) != std::string::npos;
        return n;
    }
};

static void putBe16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
    b[at] = uint8_t(v >> 8);
    b[at + 1] = uint8_t(v);
}
static uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
static uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
static int32_t le32(const uint8_t* p) {
    return int32_t(uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24);
}
static void putLe16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
static void putLe32(uint8_t* p, int32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = uint8_t(uint32_t(v) >> (8 * i));
}

// A distinct sample per frame and track with a zero low byte (so a 3-byte track carries it whole).
static int32_t pattern(int frame, int track) {
    const int32_t v = int32_t(uint32_t(track + 1) << 24 | uint32_t(frame & 0xff) << 16 | uint32_t(0x5a) << 8);
    return ((frame + track) & 1) ? -v : v;
}
static float toFloat(int32_t v) { return float(double(v) / double(INT32_MAX)); }
static bool near(float a, float b, float tol = 1e-6f) { return std::fabs(a - b) <= tol; }

// A v2 IN transfer as the device sends it (engine.h): per block 0x0700, a counter, 28 unknown bytes, 7 frames.
static std::vector<uint8_t> makeV2In(const ObDevice& d, int blocks, bool v21_garbage_byte) {
    const int blockLen = ob::v2BlockLen(d.outputs, d.output_count);
    std::vector<uint8_t> b(size_t(blocks * blockLen), 0);
    for (int k = 0; k < blocks; ++k) {
        const size_t at = size_t(k * blockLen);
        putBe16(b, at, 0x0700);
        putBe16(b, at + 2, uint16_t(k * 7));
        for (int i = 4; i < 32; ++i) b[at + size_t(i)] = 0xa5;
        size_t s = at + 32;
        for (int f = 0; f < 7; ++f)
            for (int t = 0; t < d.output_count; ++t) {
                const uint32_t v = uint32_t(pattern(k * 7 + f, t));
                const int size = d.outputs[t].size;
                if (size == 4 && d.version == ObVersion::V2_1) {
                    // One byte the device does not use, then the 24-bit sample.
                    b[s] = v21_garbage_byte ? 0x7f : 0;
                    b[s + 1] = uint8_t(v >> 24); b[s + 2] = uint8_t(v >> 16); b[s + 3] = uint8_t(v >> 8);
                } else {
                    for (int i = 0; i < size; ++i) b[s + size_t(i)] = uint8_t(v >> (24 - 8 * i));
                }
                s += size_t(size);
            }
    }
    return b;
}

// What Overwitch makes of pattern() on a track (engine.c, ow_engine_read_usb_input_blocks_v2).
static float expectedV2(const ObDevice& d, int frame, int track) {
    const uint32_t v = uint32_t(pattern(frame, track));
    if (d.version == ObVersion::V2_1 && d.outputs[track].size == 4) {
        const uint32_t low = (v >> 8) & 0xff;
        return toFloat(int32_t((v & 0xffffff00u) | ((low & 0x80) ? 0xffu : 0u)));
    }
    return toFloat(int32_t(v));
}

static int channelsOf(const std::vector<SourceInfo>& s) {
    int n = 0;
    for (const SourceInfo& i : s) n += i.channels;
    return n;
}

static std::vector<std::string> names(const std::vector<SourceInfo>& s) {
    std::vector<std::string> n;
    for (const SourceInfo& i : s) n.push_back(i.name);
    return n;
}

// A timed model of an Overbridge 2 device on a high-speed bus, for the stream's pacing (the Syntakt on the
// Maschine+, 2026-12-18: 0.7 % / 4.8 % of the frames missing). Time is *t, the harness clock: the USB thread's
// time. The reference (modelReference) advances it by the work done in its callbacks; the back end's callbacks take
// none of it (the processing side has its own timeline, ModelRig), but a stall can hold the USB thread off.
//   Device: makes one 7-frame block every 7/48000 s into a FIFO of fifoBlocks; a block made while the FIFO is full
//   is lost, but its frame counter (header bytes 2-3) still advances, so the next block shows the gap. It plays one
//   OUT block per block period from a FIFO of the same size (an empty one is an underrun, once playback started).
//   Host controller: every pollSeconds (a microframe) it moves one block from the device into the oldest pending IN
//   request (one submitted at or before that time), and one block of the oldest pending OUT request into the device
//   if it has room. A request with all its blocks completes; its callback runs `latency` later, and never before the
//   USB thread is free (*t). While no IN request is pending, nothing drains the device's FIFO.
struct ModelUsb : ObUsb {
    explicit ModelUsb(double* clock) : t(clock) {}
    double* t;
    double blockSeconds = 7.0 / 48000.0, pollSeconds = 125e-6, latency = 50e-6;
    int fifoBlocks = 2;
    // The USB thread held off: stallSeconds more before every stallEvery-th IN callback (0: never).
    int stallEvery = 0;
    double stallSeconds = 0.0;
    uint64_t inCallbacks = 0, stalls = 0;
    Plan plan;
    Sink* sink = nullptr;
    int inBlockLen = 0, inBlocks = 0, outBlocks = 0;
    std::vector<std::vector<uint8_t>> in, out;
    struct Req { int slot; double at; int filled; };
    std::deque<Req> inQ, outQ;
    struct Done { bool in; int slot; double at; };
    double maxAge = 0.0;   // the longest a request waited from submit to completion (libusb's timeout runs from submit)
    std::deque<Done> done;
    double nextBlock = 0.0, nextPoll = 0.0;
    uint16_t counter = 0;
    std::deque<uint16_t> fifo;
    int outFifo = 0;
    bool playing = false;
    uint64_t made = 0, lost = 0, outUnderruns = 0;
    size_t maxInQueued = 0;

    Status open(const ObDevice& d, const Plan& p, Sink* s, std::string&) override {
        plan = p;
        sink = s;
        inBlockLen = ob::v2BlockLen(d.outputs, d.output_count);
        inBlocks = p.in_length / inBlockLen;
        outBlocks = p.out_length / ob::v2BlockLen(d.inputs, d.input_count);
        in.assign(size_t(p.in_transfers), std::vector<uint8_t>(size_t(p.in_length), 0));
        out.assign(size_t(p.out_transfers), std::vector<uint8_t>(size_t(p.out_length), 0));
        nextBlock = *t + blockSeconds;
        nextPoll = *t;
        return Status::Ok;
    }
    uint8_t* buffer(bool isIn, int slot) override { return (isIn ? in : out)[size_t(slot)].data(); }
    Status submit(bool isIn, int slot) override {
        (isIn ? inQ : outQ).push_back({slot, *t, 0});
        maxInQueued = std::max(maxInQueued, inQ.size());
        return Status::Ok;
    }
    // Runs the bus up to the next completion and delivers it.
    Status pump(int) override {
        for (int guard = 0; done.empty() && guard < 1000000; ++guard) {
            if (inQ.empty() && outQ.empty()) return Status::Ok;
            if (nextBlock <= nextPoll) {
                makeBlock();
            } else {
                tick(nextPoll);
                nextPoll += pollSeconds;
            }
        }
        if (done.empty()) return Status::Ok;
        const Done d = done.front();
        done.pop_front();
        *t = std::max(*t, d.at + latency);
        if (d.in && stallEvery > 0 && ++inCallbacks % uint64_t(stallEvery) == 0) {
            *t += stallSeconds;
            ++stalls;
        }
        const Completion c{d.in, d.slot, Status::Ok, buffer(d.in, d.slot), d.in ? plan.in_length : plan.out_length,
                           nullptr, *t};
        sink->completed(c);
        return Status::Ok;
    }
    void wake() override {}
    void close() override {}

private:
    void makeBlock() {
        if (int(fifo.size()) < fifoBlocks) fifo.push_back(counter);
        else ++lost;
        counter = uint16_t(counter + 7);
        ++made;
        if (playing) {
            if (outFifo > 0) --outFifo;
            else ++outUnderruns;
        }
        nextBlock += blockSeconds;
    }
    void tick(double when) {
        if (!inQ.empty() && inQ.front().at <= when && !fifo.empty()) {
            Req& r = inQ.front();
            uint8_t* b = in[size_t(r.slot)].data() + size_t(r.filled) * size_t(inBlockLen);
            memset(b, 0, size_t(inBlockLen));
            b[0] = 0x07;
            b[2] = uint8_t(fifo.front() >> 8);
            b[3] = uint8_t(fifo.front());
            fifo.pop_front();
            if (++r.filled == inBlocks) {
                maxAge = std::max(maxAge, when - r.at);
                done.push_back({true, r.slot, when});
                inQ.pop_front();
            }
        }
        if (!outQ.empty() && outQ.front().at <= when && outFifo < fifoBlocks) {
            Req& r = outQ.front();
            ++outFifo;
            playing = true;
            if (++r.filled == outBlocks) {
                maxAge = std::max(maxAge, when - r.at);
                done.push_back({false, r.slot, when});
                outQ.pop_front();
            }
        }
    }
};

// ---------------------------------------------------------------------------------------------------------------
// Tests

// Spec 7.6 / R41: a refused submit -> not connected, one log line, no retry within 30 s; then it recovers.
static void bandwidthRefusalIsReported() {
    // libusb's errors as the libusb layer sees them.
    CHECK(obClassifyUsbError(-11, 0) == ObUsb::Status::Bandwidth);        // LIBUSB_ERROR_NO_MEM
    CHECK(obClassifyUsbError(-1, ENOSPC) == ObUsb::Status::Bandwidth);    // LIBUSB_ERROR_IO, errno ENOSPC
    CHECK(obClassifyUsbError(-99, ENOSPC) == ObUsb::Status::Bandwidth);   // LIBUSB_ERROR_OTHER, errno ENOSPC
    CHECK(obClassifyUsbError(-4, 0) == ObUsb::Status::NoDevice);          // LIBUSB_ERROR_NO_DEVICE
    CHECK(obClassifyUsbError(-1, EIO) == ObUsb::Status::Failed);

    Harness h(0x0b4a);   // Syntakt
    const DeviceDescription desc = h.backend->describe();
    TempDir dir;
    SegmentLayout layout;
    layout.rate = 48000;
    layout.device_name = desc.name;
    layout.serial = "SER123";
    layout.sources = desc.sources;
    layout.destinations = desc.destinations;
    layout.ring_frames = 48000;
    std::string why;
    std::unique_ptr<Segment> seg = Segment::create(layout, why, dir.path);
    CHECK(seg != nullptr);
    if (!seg) { printf("segment: %s\n", why.c_str()); return; }
    std::vector<int> all;
    for (size_t i = 0; i < desc.sources.size(); ++i) all.push_back(int(i));
    DeviceEngine engine(*h.backend, *seg, 128 + 70, all);

    h.usb->submitResults = {ObUsb::Status::Bandwidth};          // the first IN submit is refused
    CHECK(engine.start(why));
    h.backend->poll();
    CHECK(h.backend->attempts() == 1);
    CHECK(!h.backend->streaming());
    CHECK(seg->header().state.load() == 3);                     // "not connected"
    CHECK(h.count("USB bandwidth refused") == 1);
    CHECK(h.usb->closes == 1);                                  // what was claimed is given back

    // Nothing before 30 s, however often the thread comes round.
    for (int i = 0; i < 1000; ++i) {
        h.t = 29.99 * i / 999.0;
        h.backend->poll();
    }
    CHECK(h.backend->attempts() == 1);
    CHECK(h.usb->opens == 1);

    // 30 s: refused again (Bandwidth from the open itself this time): no second line, still not connected.
    h.t = 30.0;
    h.usb->openResults = {ObUsb::Status::Bandwidth};
    h.backend->poll();
    CHECK(h.backend->attempts() == 2);
    CHECK(h.count("USB bandwidth refused") == 1);
    CHECK(seg->header().state.load() == 3);
    h.t = 59.0;
    h.backend->poll();
    CHECK(h.backend->attempts() == 2);

    // 60 s: granted. The stream runs, and the first transfer takes "not connected" away.
    h.t = 60.0;
    h.backend->poll();
    CHECK(h.backend->attempts() == 3);
    CHECK(h.backend->streaming());
    CHECK(h.lines.size() >= 2);
    const ObDevice& d = *obDeviceByPid(0x0b4a);
    h.usb->completeIn(0, makeV2In(d, 10, false), 60.001);
    h.backend->poll();
    CHECK(seg->header().state.load() != 3);
    engine.stop();
    CHECK(h.usb->closes == 2);

    // A device that is gone: "device gone", not connected, the same 30 s.
    Harness g(0x0b4a);
    int down = 0, up = 0;
    Backend::Callbacks cb;
    cb.connection = [&](bool c) { (c ? up : down)++; };
    g.usb->submitResults = {ObUsb::Status::Ok, ObUsb::Status::Ok};
    CHECK(g.backend->start(cb, why));
    g.backend->poll();
    CHECK(g.backend->streaming());
    g.usb->completeIn(0, {}, 0.01, 0, {}, ObUsb::Status::NoDevice);   // the device left mid-stream
    g.backend->poll();
    CHECK(!g.backend->streaming());
    CHECK(g.count("device gone") == 1);
    CHECK(down == 1 && up == 0);
    g.t = 29.0;
    g.backend->poll();
    CHECK(g.backend->attempts() == 1);
    g.backend->stop();
    g.backend->stop();
    printf("bandwidthRefusalIsReported: %zu log lines, first: %s\n", h.lines.size(),
           h.lines.empty() ? "-" : h.lines[0].c_str());
}

static void checkV2Decode(uint16_t pid) {
    Harness h(pid);
    const ObDevice& d = *obDeviceByPid(pid);
    const int channels = d.output_count;
    std::vector<float> got;
    int count = -1, calls = 0;
    double when = 0;
    std::pair<bool, int> lastSubmitAtCapture{false, -1};
    Backend::Callbacks cb;
    cb.captured = [&](const float* f, int n, double now) {
        got.assign(f, f + size_t(n) * size_t(channels));
        count = n;
        when = now;
        ++calls;
        lastSubmitAtCapture = h.usb->submitted.back();
    };
    std::string why;
    CHECK(h.backend->start(cb, why));
    h.backend->poll();
    CHECK(h.backend->streaming());
    // Interrupt transfers, one IN and one OUT in flight by default (Overwitch; ruling 60), IN submitted first.
    CHECK(h.usb->plan.in_packets == 0 && h.usb->plan.in_transfers == 1 && h.usb->plan.out_transfers == 1);
    CHECK(h.usb->plan.in_length == 10 * ob::v2BlockLen(d.outputs, d.output_count));
    CHECK(h.usb->plan.timeout_ms == 10);   // Overwitch's 10 ms: no request waits behind another
    CHECK((h.usb->submitted == std::vector<std::pair<bool, int>>{{true, 0}, {false, 0}}));

    h.usb->completeIn(0, makeV2In(d, 10, true), 1.25);
    h.backend->poll();
    CHECK(calls == 1 && count == 70 && when == 1.25);
    int bad = 0;
    for (int f = 0; f < 70 && count == 70; ++f)
        for (int t = 0; t < channels; ++t)
            if (!near(got[size_t(f * channels + t)], expectedV2(d, f, t), 0.0f)) {
                if (bad++ < 3)
                    printf("  %s frame %d track %d (%s, %d bytes): %.9f, expected %.9f\n", d.name, f, t,
                           d.outputs[t].name, d.outputs[t].size, got[size_t(f * channels + t)], expectedV2(d, f, t));
            }
    CHECK(bad == 0);
    // The IN transfer is resubmitted from its completion, before captured() runs (on the processing side).
    CHECK(lastSubmitAtCapture == std::make_pair(true, 0));
    CHECK(!h.usb->submitted.empty() && h.usb->submitted.back() == std::make_pair(true, 0));
    // The device's frame counter ran by 7 per block (makeV2In): nothing irregular, nothing short.
    OverbridgeBackend::UsbStats st = h.backend->usbStats(false);
    CHECK(st.inTransfers == 1 && st.inShort == 0 && st.counterIrregular == 0 && st.lostFrames == 0);
    CHECK(st.lastStep == -1);

    // A short transfer: the blocks that came whole are decoded, the rest is silence, the frame count stays nominal.
    const int blockLen = ob::v2BlockLen(d.outputs, d.output_count);
    h.usb->completeIn(0, makeV2In(d, 10, true), 1.5, 3 * blockLen + blockLen / 2);
    h.backend->poll();
    CHECK(calls == 2 && count == 70);
    bool zeros = true, data = true;
    for (int f = 0; f < 70; ++f)
        for (int t = 0; t < channels; ++t) {
            const float v = got[size_t(f * channels + t)];
            if (f < 21) data = data && v == expectedV2(d, f, t);
            else zeros = zeros && v == 0.0f;
        }
    CHECK(data && zeros);
    // Counted: one short transfer; its counter went back from 63 to 0 at its first block (irregular, nothing lost).
    st = h.backend->usbStats(false);
    CHECK(st.inTransfers == 2 && st.inShort == 1);
    CHECK(st.counterIrregular == 1 && st.counterIrregularAtStart == 1 && st.lostFrames == 0);
    CHECK(st.lastStep == uint16_t(0 - 63));
    // A transfer that failed (a timeout) delivers nothing and is resubmitted.
    const int submits = h.usb->submits;
    h.usb->completeIn(0, {}, 1.75, 0, {}, ObUsb::Status::Failed);
    h.backend->poll();
    CHECK(calls == 2 && h.usb->submits == submits + 1 && h.backend->streaming());
    // After the short transfer the counter is followed afresh; a block 14 frames on shows 7 lost.
    std::vector<uint8_t> next = makeV2In(d, 10, true);
    for (int k = 0; k < 10; ++k) putBe16(next, size_t(k * blockLen + 2), uint16_t(500 + 7 * k + (k >= 4 ? 7 : 0)));
    h.usb->completeIn(0, next, 2.0);
    h.backend->poll();
    st = h.backend->usbStats(true);
    CHECK(st.inFailed == 1 && st.inTransfers == 3);
    CHECK(st.counterIrregular == 2 && st.counterIrregularAtStart == 1 && st.lostFrames == 7 && st.lastStep == 14);
    CHECK(st.lastGapBlock == 4);
    const std::string line = h.backend->diagnostics();   // a fresh period: all zero
    CHECK(line.find("IN 0 of ") == 0 && line.find("1 in flight") != std::string::npos &&
          line.find("0 frames lost, last step -1 at block -1") != std::string::npos &&
          line.find("queue max 0 of 32, overflows 0 (0 frames)") != std::string::npos);
    h.backend->stop();
    printf("decodesV2TransferIntoTracks: %s, %d channels in %d bytes per frame\n", d.name, channels,
           ob::frameBytes(d.outputs, d.output_count));
}

static void decodesV2TransferIntoTracks() {
    checkV2Decode(0x0b4a);   // Syntakt: version 2, 20 tracks of 4 bytes
    checkV2Decode(0x0b34);   // Digitone II: version 2.1, 14 tracks of 4 bytes, 28 of 3
    const ObDevice& dn = *obDeviceByPid(0x0b34);
    int three = 0;
    for (int t = 0; t < dn.output_count; ++t) three += dn.outputs[t].size == 3;
    CHECK(three == 28);
}

static float playValue(int frame, int channel) {
    return float(((channel + 1) * 0.11 - frame * 0.0031) * ((frame + channel) & 1 ? -1.0 : 1.0));
}

static void checkV2Encode(uint16_t pid) {
    Harness h(pid);
    const ObDevice& d = *obDeviceByPid(pid);
    const int channels = d.input_count;
    int asked = -1;
    Backend::Callbacks cb;
    cb.wantPlayback = [&](float* f, int n, double) {
        asked = n;
        for (int i = 0; i < n; ++i)
            for (int c = 0; c < channels; ++c) f[i * channels + c] = playValue(i, c);
        return n;
    };
    std::string why;
    CHECK(h.backend->start(cb, why));
    h.backend->poll();
    CHECK(h.backend->streaming());
    const int blockLen = ob::v2BlockLen(d.inputs, d.input_count);
    CHECK(h.usb->plan.out_length == 10 * blockLen);
    // Before the first completion: framed silence, the counter running from 0 by 7 per block (ruling 60: not every
    // slot at 0 as in Overwitch, where only one is in flight).
    for (int k = 0; k < 10; ++k)
        CHECK(be16(&h.usb->out[0][size_t(k * blockLen)]) == 0x07ff && be16(&h.usb->out[0][size_t(k * blockLen) + 2]) == 7 * k &&
              be32(&h.usb->out[0][size_t(k * blockLen) + 32]) == 0);
    // IN is submitted before OUT (engine.c prepare_v2).
    CHECK(h.usb->submitted.size() == 2 && h.usb->submitted[0].first && !h.usb->submitted[1].first);

    for (int round = 0; round < 2; ++round) {
        // The processing side keeps the OUT queue two transfers ahead after each IN transfer (ruling 60).
        h.usb->completeIn(0, makeV2In(*obDeviceByPid(pid), 10, false), 0.4 + round);
        h.backend->poll();
        h.usb->completeOut(0, 0.5 + round);
        h.backend->poll();
        CHECK(asked == 70);
        const uint8_t* b = h.usb->out[0].data();
        int bad = 0;
        for (int k = 0; k < 10; ++k) {
            const uint8_t* blk = b + k * blockLen;
            if (be16(blk) != 0x07ff || be16(blk + 2) != uint16_t(70 * (round + 1) + 7 * k)) ++bad;
            const uint8_t* s = blk + 32;
            for (int f = 0; f < 7; ++f)
                for (int c = 0; c < channels; ++c) {
                    const int32_t v = int32_t(double(playValue(k * 7 + f, c)) * double(INT32_MAX));
                    uint32_t want = uint32_t(v), have = be32(s);
                    if (d.version == ObVersion::V2_1) want = uint32_t(v >> 8);   // sign byte, then 24 bits
                    if (d.inputs[c].size != 4) { printf("unexpected input size\n"); ++bad; }
                    if (have != want && bad++ < 3)
                        printf("  %s block %d frame %d ch %d: %08x, expected %08x\n", d.name, k, f, c, have, want);
                    s += 4;
                }
        }
        CHECK(bad == 0);
        CHECK(h.usb->submitted.back() == std::make_pair(false, 0));
    }
    CHECK(h.backend->usbStats(false).outUnderruns == 0);
    // Two in flight by the knob: the second slot starts where the first ends (counter 70).
    {
        Harness two(pid, Profile::Low, ObFlight{1, 2});
        CHECK(two.backend->start({}, why));
        two.backend->poll();
        CHECK(two.usb->plan.in_transfers == 1 && two.usb->plan.out_transfers == 2);
        CHECK(two.usb->plan.timeout_ms == 12);   // 10 ms + one 1.46 ms transfer ahead
        for (int k = 0; k < 10 && two.usb->out.size() == 2; ++k)
            CHECK(be16(&two.usb->out[1][size_t(k * blockLen) + 2]) == 70 + 7 * k);
        CHECK(two.count("1 IN / 2 OUT in flight (usb_*_flight from config.json, experimental)") == 1);
        two.backend->stop();
    }
    h.backend->stop();
    printf("encodesV2Destinations: %s, %d channels\n", d.name, channels);
}

static void encodesV2Destinations() {
    checkV2Encode(0x0b4a);   // Syntakt, version 2
    checkV2Encode(0x0b34);   // Digitone II, version 2.1

    // 3-byte and 4-byte tracks of version 2.1 side by side, and full scale.
    const ObTrack tracks[] = {{"A", 3}, {"B", 4}};
    const int blockLen = ob::v2BlockLen(tracks, 2);
    CHECK(blockLen == 32 + 7 * 7);
    std::vector<float> in(14, 0.0f);
    in[0] = 0.5f; in[1] = -0.25f;               // frame 0
    in[2] = 1.0f; in[3] = -1.0f;                // frame 1: full scale
    in[4] = 3.0f; in[5] = std::nanf("");        // frame 2: clamped, NaN -> 0
    std::vector<uint8_t> b(size_t(blockLen), 0);
    uint16_t counter = 100;
    ob::v2Encode(ObVersion::V2_1, tracks, 2, in.data(), 1, b.data(), counter);
    CHECK(counter == 107);
    CHECK(be16(&b[0]) == 0x07ff && be16(&b[2]) == 100);
    const uint8_t* s = &b[32];
    const int32_t half = int32_t(0.5 * INT32_MAX), quarter = int32_t(-0.25 * INT32_MAX);
    CHECK(s[0] == uint8_t(half >> 24) && s[1] == uint8_t(half >> 16) && s[2] == uint8_t(half >> 8));
    CHECK(be32(s + 3) == uint32_t(quarter >> 8));
    CHECK(s[7] == 0x7f && s[8] == 0xff && s[9] == 0xff);                         // +1.0 in 3 bytes
    CHECK(be32(s + 10) == uint32_t(int32_t(-INT32_MAX) >> 8));                    // -1.0, 2.1 4-byte
    CHECK(s[14] == 0x7f && s[15] == 0xff && s[16] == 0xff);                       // 3.0 -> +1.0
    CHECK(be32(s + 17) == 0);                                                     // NaN -> 0
    // Round trip through the decoder: within the 24-bit resolution.
    std::vector<float> back(14, 9.0f);
    ob::v2Decode(ObVersion::V2_1, tracks, 2, b.data(), blockLen, 1, back.data());
    CHECK(near(back[0], 0.5f, 1e-6f) && near(back[1], -0.25f, 1e-6f) && near(back[2], 1.0f, 1e-6f) &&
          near(back[3], -1.0f, 1e-6f) && back[13] == 0.0f);
}

static void deviceTableNamesMatchManual() {
    CHECK(obDeviceCount() == 15);
    CHECK(std::string(kObDevicesJsonSha256) == "bc27529f72a2c033f82726627094867cdde46da5aecb387ed6b5b84ac7dbb1d2");

    const ObDevice* st = obDeviceByPid(0x0b4a);
    const ObDevice* a4 = obDeviceByPid(0x0b47);
    const ObDevice* dn = obDeviceByPid(0x0b34);
    const ObDevice* heat = obDeviceByPid(0x0b53);
    const ObDevice* tv = obDeviceByPid(0x0b2a);
    CHECK(st && a4 && dn && heat && tv);
    if (!st || !a4 || !dn || !heat || !tv) return;
    CHECK(std::string(st->name) == "Syntakt" && st->version == ObVersion::V2);
    CHECK(std::string(a4->name) == "Analog Four MKII" && a4->version == ObVersion::V2);
    CHECK(std::string(dn->name) == "Digitone II" && dn->version == ObVersion::V2_1);
    CHECK(std::string(heat->name) == "Analog Heat +FX");
    CHECK(std::string(tv->name) == "Tonverk" && tv->version == ObVersion::V3);

    // Syntakt: Main L/R, Analog FX L/R, Track 9-12 (Syntakt manual, Overbridge chapter).
    const std::vector<SourceInfo> sd = obDestinations(*st);
    CHECK((names(sd) == std::vector<std::string>{"Main", "Analog FX", "Track 9", "Track 10", "Track 11", "Track 12"}));
    const int stCh[] = {2, 2, 1, 1, 1, 1}, stTrig[] = {0, 0, 1, 1, 1, 1};
    for (size_t i = 0; i < sd.size() && i < 6; ++i) CHECK(sd[i].channels == stCh[i] && sd[i].needs_trig == stTrig[i]);
    const std::vector<SourceInfo> ss = obSources(*st);
    CHECK((names(ss) == std::vector<std::string>{"Main", "Track 1", "Track 2", "Track 3", "Track 4", "Track 5",
                                                  "Track 6", "Track 7", "Track 8", "Track 9", "Track 10", "Track 11",
                                                  "Track 12", "Analog FX", "Delay/Reverb", "Input"}));
    CHECK(channelsOf(ss) == 20 && channelsOf(sd) == 8);

    // Digitone II: Main, Delay, Reverb, Chorus (stereo each).
    const std::vector<SourceInfo> dd = obDestinations(*dn);
    CHECK((names(dd) == std::vector<std::string>{"Main", "Delay", "Reverb", "Chorus"}));
    for (const SourceInfo& s : dd) CHECK(s.channels == 2 && s.needs_trig == 0);
    const std::vector<SourceInfo> ds = obSources(*dn);
    CHECK(ds.size() == 21 && channelsOf(ds) == 42 && std::string(ds[1].name) == "Track 1" &&
          std::string(ds[16].name) == "Track 16" && std::string(ds[20].name) == "Input");

    // Analog Heat +FX: Main L/R and FX Send L/R.
    CHECK((names(obDestinations(*heat)) == std::vector<std::string>{"Main", "FX Send"}));
    CHECK((names(obSources(*heat)) == std::vector<std::string>{"Main", "FX Return"}));

    // Analog Four MKII: the synth track inputs sound only while the track plays a note.
    const std::vector<SourceInfo> ad = obDestinations(*a4);
    CHECK((names(ad) == std::vector<std::string>{"Main", "Synth Track 1", "Synth Track 2", "Synth Track 3",
                                                  "Synth Track 4"}));
    for (size_t i = 0; i < ad.size(); ++i) CHECK(ad[i].needs_trig == (i > 0 ? 1 : 0));

    // Every device: the channels add up to the table's tracks; names fit and are unique; only the two marked.
    int trig = 0;
    for (int i = 0; i < obDeviceCount(); ++i) {
        const ObDevice& d = obDeviceAt(i);
        const std::vector<SourceInfo> s = obSources(d), t = obDestinations(d);
        CHECK(channelsOf(s) == d.output_count && channelsOf(t) == d.input_count);
        for (const auto* list : {&s, &t}) {
            const std::vector<std::string> n = names(*list);
            for (size_t a = 0; a < n.size(); ++a) {
                CHECK(!n[a].empty() && n[a].size() <= 47 && n[a].find("  ") == std::string::npos);
                for (size_t b = a + 1; b < n.size(); ++b) CHECK(n[a] != n[b]);
            }
        }
        for (const SourceInfo& x : t) trig += x.needs_trig;
        for (const SourceInfo& x : s) CHECK(x.needs_trig == 0);
    }
    CHECK(trig == 8);

    // Descriptions and transfer sizes per profile (R36, R37).
    UsbDeviceInfo u;
    u.vid = kElektronVid;
    u.pid = 0x0b4a;
    u.serial = "ST01";
    const DeviceDescription low = obDescribe(*st, u, Profile::Low), safe = obDescribe(*st, u, Profile::Safe);
    CHECK(low.name == "Syntakt" && low.serial == "ST01" && low.rate == 48000.0);
    CHECK(low.transfer_frames == 70 && safe.transfer_frames == 168);
    CHECK(obDescribe(*tv, u, Profile::Low).transfer_frames == 144 && obDescribe(*tv, u, Profile::Safe).transfer_frames == 144);
    printf("deviceTableNamesMatchManual: %d devices, Syntakt %zu sources / %zu destinations\n", obDeviceCount(),
           ss.size(), sd.size());
}

static void unknownPidIsRefusedWithName() {
    UsbDeviceInfo u;
    u.vid = kElektronVid;
    u.pid = 0x0bff;
    u.product = "Model:Cycles";
    u.serial = "MC01";
    std::string why;
    CHECK(obDeviceFor(u, why) == nullptr);
    CHECK(why.find("Model:Cycles") != std::string::npos && why.find("1935:0bff") != std::string::npos);
    CHECK(!obServes(u));
    std::vector<std::string> lines;
    OverbridgeBackend::Hooks h;
    h.log = [&](const char* l) { lines.push_back(l); };
    h.manual = true;
    CHECK(makeOverbridgeBackend(u, Profile::Low, std::make_unique<FakeUsb>(), h) == nullptr);
    CHECK(lines.size() == 1 && lines[0].find("Model:Cycles") != std::string::npos);
    printf("unknownPidIsRefusedWithName: %s\n", why.c_str());

    // Overbridge 1 is in the table but not served; another vendor is not ours.
    u.pid = 0x0b4b;
    u.product = "Analog Four";
    why.clear();
    CHECK(obDeviceFor(u, why) == nullptr && why.find("Analog Four") != std::string::npos &&
          why.find("Overbridge 1") != std::string::npos);
    u.vid = 0x17cc;
    u.pid = 0x0b4a;
    CHECK(!obServes(u));
    u.vid = kElektronVid;
    CHECK(obServes(u));
    CHECK(makeOverbridgeBackend(u, Profile::Low, std::make_unique<FakeUsb>(), h) != nullptr);
}

// R39: the Tonverk path, from hand-made transfers only, and only for the PIDs the table marks version 3.
static void v3TransfersFollowTheTable() {
    {
        Harness s(0x0b4a);
        std::string why;
        CHECK(s.backend->start({}, why));
        s.backend->poll();
        CHECK(s.usb->plan.version == ObVersion::V2 && s.usb->plan.in_packets == 0);
        s.backend->stop();
    }
    Harness h(0x0b2a);
    const ObDevice& d = *obDeviceByPid(0x0b2a);
    const int channels = d.output_count;
    std::vector<float> got;
    std::vector<int> counts;
    Backend::Callbacks cb;
    cb.captured = [&](const float* f, int n, double) {
        got.assign(f, f + size_t(n) * size_t(channels));
        counts.push_back(n);
    };
    cb.wantPlayback = [&](float* f, int n, double) {
        for (int i = 0; i < n * 2; ++i) f[i] = 0.25f;
        return n;
    };
    std::string why;
    CHECK(h.backend->start(cb, why));
    h.backend->poll();
    const ObUsb::Plan p = h.usb->plan;
    CHECK(p.version == ObVersion::V3 && p.in_transfers == 3 && p.out_transfers == 3);
    CHECK(p.in_packets == 24 && p.in_length == 24 * 1012 && p.out_packets == 3 && p.out_length == 3 * 396);
    CHECK(h.usb->submitted.size() == 6);
    // OUT transfers go out as framed silence of 48 frames per packet before any audio.
    const uint8_t* o = h.usb->out[0].data();
    CHECK(le16(o) == 0xff30 && le16(o + 2) == 48 && le16(o + 396) == 0xff30 && le16(o + 398) == 96);

    // An IN transfer: packet i carries frames[i] frames of 36 channels.
    auto makeIn = [&](const std::vector<int>& frames, std::vector<int>& lengths) {
        std::vector<uint8_t> b(size_t(24 * 1012), 0);
        lengths.assign(24, 0);
        int frame = 0;
        for (int i = 0; i < 24; ++i) {
            uint8_t* pk = &b[size_t(i * 1012)];
            putLe16(pk, uint16_t(frames[size_t(i)]));
            putLe16(pk + 2, 0x1234);
            for (int f = 0; f < frames[size_t(i)]; ++f, ++frame)
                for (int c = 0; c < 36; ++c) putLe32(pk + 4 + (f * 36 + c) * 4, pattern(frame, c));
            lengths[size_t(i)] = 4 + frames[size_t(i)] * 36 * 4;
        }
        return b;
    };
    std::vector<int> lengths;
    // Not yet synchronized: 100 frames are not 144 +- 1, so nothing is delivered.
    std::vector<int> fr(24, 6);
    for (int i = 0; i < 8; ++i) fr[size_t(i)] = 1;   // 8 + 16 * 6 = 104
    fr[23] = 2;                                       // 100
    std::vector<uint8_t> b = makeIn(fr, lengths);
    h.usb->completeIn(0, b, 0.003, int(b.size()), lengths);
    h.backend->poll();
    CHECK(counts.empty());
    // 144 frames: synchronized; every frame's first `channels` channels.
    fr.assign(24, 6);
    b = makeIn(fr, lengths);
    h.usb->completeIn(1, b, 0.006, int(b.size()), lengths);
    h.backend->poll();
    CHECK(counts.size() == 1 && counts.back() == 144);
    bool ok = got.size() == size_t(144 * channels);
    for (int f = 0; f < 144 && ok; ++f)
        for (int c = 0; c < channels; ++c) ok = ok && got[size_t(f * channels + c)] == toFloat(pattern(f, c));
    CHECK(ok);
    // 145 frames (one packet of 7), and a failed packet that is skipped: 145 - 6 = 139.
    fr[3] = 7;
    b = makeIn(fr, lengths);
    lengths[10] = -1;
    h.usb->completeIn(2, b, 0.009, int(b.size()), lengths);
    h.backend->poll();
    CHECK(counts.size() == 2 && counts.back() == 139);
    // Frame 18 of the delivered ones is frame 18 of the transfer (packet 3 has 7); after packet 9, one packet is gone.
    CHECK(got[size_t(18 * channels)] == toFloat(pattern(18, 0)));
    CHECK(got[size_t(61 * channels)] == toFloat(pattern(67, 0)));
    // OUT: the first three after sync reflect the clock of three transfers before (nominal), then 144, then 139.
    // Each OUT after an IN transfer: the processing side tops the OUT queue up after every IN (ruling 60).
    std::vector<int> outFrames;
    for (int k = 0; k < 5; ++k) {
        fr.assign(24, 6);
        b = makeIn(fr, lengths);
        h.usb->completeIn(k % 3, b, 0.0095 + k * 0.003, int(b.size()), lengths);
        h.usb->completeOut(k % 3, 0.01 + k * 0.003);
        h.backend->poll();
        const uint8_t* q = h.usb->out[size_t(k % 3)].data();
        outFrames.push_back((le16(q) & 0xff) + (le16(q + 396) & 0xff) + (le16(q + 792) & 0xff));
        CHECK((le16(q) & 0xff00) == 0xff00);
        CHECK(le32(q + 4) == int32_t(0.25 * INT32_MAX));
    }
    CHECK((outFrames == std::vector<int>{144, 144, 144, 144, 139}));
    CHECK(h.backend->usbStats(false).outUnderruns == 0);
    h.backend->stop();

    // The encoder by itself: 145 frames -> 49, 48, 48 with a running counter; unused slots zero.
    std::vector<float> in(size_t(145 * 2), -0.5f);
    std::vector<uint8_t> out(size_t(3 * 396), 0xee);
    uint16_t counter = 1000;
    ob::v3Encode(2, in.data(), 145, out.data(), 3, counter);
    CHECK(le16(&out[0]) == 0xff31 && le16(&out[2]) == 1049 && le16(&out[396]) == 0xff30 && le16(&out[398]) == 1097 &&
          le16(&out[792]) == 0xff30 && le16(&out[794]) == 1145 && counter == 1145);
    CHECK(le32(&out[4]) == int32_t(-0.5 * INT32_MAX) && le32(&out[396 + 4 + 48 * 8]) == 0);
    printf("v3TransfersFollowTheTable: OUT frames %d %d %d %d %d\n", outFrames[0], outFrames[1], outFrames[2],
           outFrames[3], outFrames[4]);
}

// The model's reference: Overbridge 2 as the bridge paced it before ruling 60 (one IN and one OUT in flight, each
// resubmitted only after the engine's work in its callback) loses blocks in the model, as the Syntakt did on the
// Maschine+. Guards the model: the same model with the split must lose nothing.
struct OneInFlight : ObUsb::Sink {
    ModelUsb* usb = nullptr;
    double* t = nullptr;
    double inWork = 0.0;
    void completed(const ObUsb::Completion& c) override {
        if (c.in) *t += inWork;
        usb->submit(c.in, c.slot);
    }
};

struct PacingRun {
    uint64_t made = 0, lost = 0, delivered = 0, outUnderruns = 0, stalls = 0;
    size_t maxInQueued = 0;
    double maxAge = 0.0;
    unsigned timeoutMs = 0;
    int queuedAtEnd = 0;
    OverbridgeBackend::UsbStats stats{};
};

static PacingRun modelReference(int blocks, double inWork, double seconds) {
    double t = 0.0;
    const ObDevice& d = *obDeviceByPid(0x0b4a);
    ModelUsb usb(&t);
    OneInFlight sink;
    sink.usb = &usb;
    sink.t = &t;
    sink.inWork = inWork;
    ObUsb::Plan p;
    p.in_length = blocks * ob::v2BlockLen(d.outputs, d.output_count);
    p.out_length = blocks * ob::v2BlockLen(d.inputs, d.input_count);
    std::string why;
    usb.open(d, p, &sink, why);
    usb.submit(true, 0);
    usb.submit(false, 0);
    for (int i = 0; i < 10000000 && t < seconds; ++i) usb.pump(0);
    PacingRun r;
    r.made = usb.made;
    r.lost = usb.lost;
    return r;
}

static double steadySeconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A back end on the model in manual mode, with two timelines as in bridged: the USB thread's (t, the model's bus;
// its callbacks take no model time) and the processing thread's (procT). The processing side takes the oldest queued
// transfer once both it has arrived and the processing side is free, never ahead of the USB side.
struct ModelRig {
    double t = 0.0, procT = 0.0;
    ModelUsb* model = nullptr;
    std::unique_ptr<OverbridgeBackend> b;
    std::vector<std::string> lines;
    // realProcessClock: the processing side's times (processing per transfer, lag) are measured in real time.
    ModelRig(const ObDevice& d, Profile profile, ObFlight flight, bool realProcessClock = false) {
        UsbDeviceInfo u;
        u.vid = kElektronVid;
        u.pid = d.pid;
        u.serial = "SER123";
        u.product = d.name;
        auto m = std::make_unique<ModelUsb>(&t);
        model = m.get();
        OverbridgeBackend::Hooks h;
        h.clock = [this] { return t; };
        if (realProcessClock) h.processClock = steadySeconds;
        else h.processClock = [this] { return procT; };
        h.log = [this](const char* l) { lines.push_back(l); };
        h.manual = true;
        h.manualProcess = true;
        b = std::make_unique<OverbridgeBackend>(d, u, profile, std::move(m), h, flight);
    }
    // Runs both timelines until USB time `until`. work(): simulated seconds of processing for the transfer just
    // processed; between(): after every USB step (a test's Maschine clock samples).
    template <class W, class B> void run(double until, W&& work, B&& between) {
        for (int i = 0; i < 50000000; ++i) {
            for (double next; (next = b->oldestQueuedTime()) >= 0.0 && std::max(procT, next) <= t;) {
                procT = std::max(procT, next);
                b->processOne();
                procT += work();
            }
            if (t >= until) break;
            b->poll();
            between();
        }
    }
};

struct ModelOptions {
    Profile profile = Profile::Low;
    ObFlight flight{};
    double work = 0.0;          // processing per IN transfer, on the processing timeline
    int stallEvery = 0;         // the USB thread is held off `stall` before every stallEvery-th IN callback
    double stall = 0.0;
    double seconds = 2.0;
};

// The Syntakt on the model, the processing side doing `work` per transfer (what DeviceEngine costs).
static PacingRun modelBackend(const ModelOptions& o) {
    ModelRig rig(*obDeviceByPid(0x0b4a), o.profile, o.flight);
    rig.model->stallEvery = o.stallEvery;
    rig.model->stallSeconds = o.stall;
    PacingRun r;
    Backend::Callbacks cb;
    cb.captured = [&](const float*, int n, double) { r.delivered += uint64_t(n); };
    cb.wantPlayback = [](float*, int, double) { return 0; };   // the OUT queue's path, with silence
    std::string why;
    CHECK(rig.b->start(cb, why));
    rig.run(o.seconds, [&] { return o.work; }, [] {});
    CHECK(rig.b->streaming());
    r.made = rig.model->made;
    r.lost = rig.model->lost;
    r.outUnderruns = rig.model->outUnderruns;
    r.stalls = rig.model->stalls;
    r.maxInQueued = rig.model->maxInQueued;
    r.maxAge = rig.model->maxAge;
    r.timeoutMs = rig.model->plan.timeout_ms;
    r.queuedAtEnd = rig.b->inQueued();
    r.stats = rig.b->usbStats(false);
    rig.b->stop();
    return r;
}

// Ruling 60 (a). Device run 2026-12-18 (Syntakt, Maschine+): 0.7 % (safe) / 4.8 % (low) of the frames never arrived.
// With the engine's work on the processing thread, one IN transfer in flight keeps the device's FIFO drained however
// long the processing takes: no block lost at 0.5 to 3 ms per transfer, in both profiles. Where the processing
// cannot keep up (low, 2 and 3 ms per 1.46 ms transfer) the IN queue overflows, counted on our side; the device
// still loses nothing.
static void v2KeepsTheDeviceDrained() {
    for (const int blocks : {10, 24}) {
        const PacingRun ref = modelReference(blocks, 500e-6, 2.0);
        CHECK(ref.lost * 100 > ref.made);   // the old structure loses more than 1 %
        printf("v2KeepsTheDeviceDrained: reference (work in the USB callback, one in flight), %d blocks, 0.5 ms: "
               "%.1f %% of %llu blocks lost\n",
               blocks, 100.0 * double(ref.lost) / double(ref.made), (unsigned long long)ref.made);
    }
    for (const Profile profile : {Profile::Low, Profile::Safe}) {
        const int blocks = profile == Profile::Low ? 10 : 24;
        const double transfer = blocks * 7 / 48000.0;
        for (const double work : {0.5e-3, 1e-3, 2e-3, 3e-3}) {
            ModelOptions o;
            o.profile = profile;
            o.work = work;
            const PacingRun r = modelBackend(o);
            const bool keepsUp = work < transfer;
            CHECK(r.lost == 0);
            CHECK(r.made > 13000);
            CHECK(r.maxInQueued == 1);
            CHECK(r.maxAge * 1000.0 < double(r.timeoutMs));
            // The diagnostics agree: no counter gap, the nominal count of IN transfers, a callback of no model time.
            CHECK(r.stats.counterIrregular == 0 && r.stats.lostFrames == 0 && r.stats.inShort == 0);
            CHECK(r.stats.inTransfers + 2 >= r.stats.inExpected && r.stats.inTransfers <= r.stats.inExpected + 1);
            CHECK(r.stats.inCallbackMaxUs < 1.0 && r.stats.inResubmitMaxUs < 1.0);
            if (keepsUp) {
                CHECK(r.stats.overflows == 0 && r.stats.ringHigh <= 2);
                // Everything made arrived, but what is still in the FIFO, a transfer being filled, or queued.
                CHECK(r.delivered + 7 * uint64_t(2 + blocks * (2 + r.queuedAtEnd)) >= 7 * r.made);
                CHECK(r.stats.outUnderruns <= 1);   // at most the stream's first OUT, before any IN was processed
                CHECK(r.stats.lagMaxUs <= work * 1e6 + 1.0);
            } else {
                CHECK(r.stats.overflows > 0 && r.stats.ringHigh == OverbridgeBackend::kInRing);
            }
            printf("v2KeepsTheDeviceDrained: %s, %.1f ms processing per %.2f ms transfer: %llu of %llu blocks lost at "
                   "the device, queue max %u, overflows %llu, lag max %.2f ms, OUT queue underruns %llu, longest "
                   "wait %.2f ms (timeout %u ms)\n",
                   profile == Profile::Low ? "low" : "safe", work * 1e3, transfer * 1e3, (unsigned long long)r.lost,
                   (unsigned long long)r.made, r.stats.ringHigh, (unsigned long long)r.stats.overflows,
                   r.stats.lagMaxUs / 1e3, (unsigned long long)r.stats.outUnderruns, r.maxAge * 1e3, r.timeoutMs);
        }
    }
}

// Ruling 60 (b): the USB thread itself held off (Maschine's FIFO 84/85 threads, an IRQ) for 1.5 / 2 / 2.5 ms before
// every 50th IN callback. With one IN in flight nothing drains the device's 2-block FIFO meanwhile, so each stall
// loses about (stall - 0.29 ms) / 0.146 ms blocks whatever the processing does: physics, not a bug. With 3 (or 4)
// IN in flight the queued requests cover it: 0. This is what the config.json knob "usb_in_flight" is for.
static void usbThreadStallsNeedMoreInFlight() {
    const double block = 7.0 / 48000.0;
    for (const Profile profile : {Profile::Low, Profile::Safe}) {
        for (const double stall : {1.5e-3, 2.0e-3, 2.5e-3}) {
            for (const ObFlight flight : {ObFlight{1, 1}, ObFlight{3, 2}, ObFlight{4, 4}}) {
                ModelOptions o;
                o.profile = profile;
                o.flight = flight;
                o.work = 0.2e-3;
                o.stallEvery = 50;
                o.stall = stall;
                const PacingRun r = modelBackend(o);
                const double perStall = r.stalls ? double(r.lost) / double(r.stalls) : 0.0;
                const double formula = (stall - 2 * block) / block;
                printf("usbThreadStallsNeedMoreInFlight: %s, %.1f ms stall every 50th IN callback, %d IN / %d OUT in "
                       "flight: %llu stalls, %.2f %% of %llu blocks lost (%.1f per stall; formula %.1f), OUT "
                       "underruns at the device %llu\n",
                       profile == Profile::Low ? "low" : "safe", stall * 1e3, flight.in, flight.out,
                       (unsigned long long)r.stalls, 100.0 * double(r.lost) / double(r.made),
                       (unsigned long long)r.made, perStall, formula, (unsigned long long)r.outUnderruns);
                CHECK(r.stalls > 10);
                if (flight.in == 1) {
                    CHECK(std::fabs(perStall - formula) <= 1.5);
                    // The diagnostics see the gaps (the model keeps its oldest blocks: the gap shows after the two
                    // the FIFO held) and count as many frames as the model lost.
                    CHECK(r.stats.lostFrames <= 7 * r.lost && r.stats.lostFrames + 7 * 20 >= 7 * r.lost);
                    CHECK(r.stats.counterIrregular > 0 && r.stats.counterIrregularAtStart == 0 &&
                          r.stats.lastGapBlock == 2);
                } else {
                    CHECK(r.lost == 0 && r.stats.lostFrames == 0);
                }
            }
        }
    }
}

// Ruling 60 (a), real time: what the IN callback (copy, resubmit, decode, queue) costs on this PC at 2, 16 and 48
// channels. What keeps the device drained is completion to resubmit (the copy only): under 50 us at 48 channels (a
// Digitone II's 42 and more) whatever the profile. The whole callback is reported (the decode: int -> float per
// sample), and must stay well under a transfer.
struct FakeDevice {
    std::vector<std::string> names;
    std::vector<ObTrack> outs, ins;
    ObDevice dev{};
    explicit FakeDevice(int stereo) {
        names.reserve(size_t(2 * stereo + 2));
        for (int i = 0; i < stereo; ++i) {
            names.push_back("Track " + std::to_string(i + 1) + " L");
            names.push_back("Track " + std::to_string(i + 1) + " R");
        }
        names.push_back("Main L Input");
        names.push_back("Main R Input");
        for (int i = 0; i < 2 * stereo; ++i) outs.push_back({names[size_t(i)].c_str(), 4});
        ins.push_back({names[size_t(2 * stereo)].c_str(), 4});
        ins.push_back({names[size_t(2 * stereo + 1)].c_str(), 4});
        dev = ObDevice{0x0b4a, "Fake", ObVersion::V2, ins.data(), 2, outs.data(), int(outs.size())};
    }
    FakeDevice(const FakeDevice&) = delete;
    FakeDevice& operator=(const FakeDevice&) = delete;
};

// Delivers one IN completion per pump(), stamped with the real time.
struct DirectUsb : ObUsb {
    Plan plan;
    Sink* sink = nullptr;
    std::vector<uint8_t> in, out;
    std::vector<uint8_t> data;
    Status open(const ObDevice&, const Plan& p, Sink* s, std::string&) override {
        plan = p;
        sink = s;
        in = data;
        in.resize(size_t(p.in_length));
        out.assign(size_t(p.out_length), 0);
        return Status::Ok;
    }
    uint8_t* buffer(bool isIn, int) override { return isIn ? in.data() : out.data(); }
    Status submit(bool, int) override { return Status::Ok; }
    Status pump(int) override {
        const Completion c{true, 0, Status::Ok, in.data(), plan.in_length, nullptr, steadySeconds()};
        sink->completed(c);
        return Status::Ok;
    }
    void wake() override {}
    void close() override {}
};

static void inCallbackStaysShort() {
    for (const int stereo : {1, 8, 24}) {
        FakeDevice fd(stereo);
        for (const Profile profile : {Profile::Low, Profile::Safe}) {
            auto u = std::make_unique<DirectUsb>();
            u->data = makeV2In(fd.dev, profile == Profile::Low ? 10 : 24, false);
            OverbridgeBackend::Hooks h;
            h.clock = steadySeconds;
            h.log = [](const char*) {};
            h.manual = true;
            h.manualProcess = true;
            OverbridgeBackend b(fd.dev, UsbDeviceInfo{}, profile, std::move(u), h);
            std::string why;
            Backend::Callbacks cb;
            cb.captured = [](const float*, int, double) {};
            CHECK(b.start(cb, why));
            b.poll();   // the attempt
            const int n = kSanitized ? 200 : 4000;
            for (int i = 0; i < n; ++i) {
                b.poll();
                while (b.processOne()) {
                }
            }
            const OverbridgeBackend::UsbStats s = b.usbStats(false);
            printf("inCallbackStaysShort: %d channels, %s (%d frames): IN callback mean %.1f max %.1f us, completion "
                   "to resubmit mean %.1f us (PC%s)\n",
                   2 * stereo, profile == Profile::Low ? "low" : "safe", profile == Profile::Low ? 70 : 168,
                   s.inCallbackMeanUs, s.inCallbackMaxUs, s.inResubmitMeanUs, kSanitized ? ", sanitized" : "");
            CHECK(s.inTransfers == uint64_t(n));
            if (!kSanitized && stereo == 24) CHECK(s.inResubmitMeanUs < 50.0 && s.inCallbackMeanUs < 500.0);
            b.stop();
        }
    }
}

// Microseconds per 128-frame output block, 48 -> 44.1 kHz, SRC_SINC_FASTEST, for `ch` channels (resampler_bench's
// method, shortened): the scale between this PC and the Atom, which measured 331.8 us for 42 channels (Task 12).
static double resamplerPerBlockUs(int ch) {
    const int inFrames = 48000;
    std::vector<float> in(size_t(inFrames) * size_t(ch));
    uint32_t rnd = 1;
    for (float& x : in) { rnd = rnd * 1664525u + 1013904223u; x = float(int32_t(rnd)) / 2147483648.0f; }
    std::vector<float> out(size_t(256) * size_t(ch));
    Resampler r(ch, 2);
    const double down = 44100.0 / 48000.0;
    double best = 1e300, carry = 0.0;
    int pos = 0;
    const int calls = kSanitized ? 50 : 1000;
    for (int rep = 0; rep < 4; ++rep) {
        long produced = 0;
        const double start = steadySeconds();
        for (int i = 0; i < calls; ++i) {
            carry += 128.0 / down;
            const int want = int(carry);
            carry -= want;
            if (pos + want > inFrames) pos = 0;
            int used = 0;
            const int n = r.process(in.data() + size_t(pos) * size_t(ch), want, out.data(), 256, down, &used);
            if (n < 0) return 0.0;
            pos += used;
            produced += n;
        }
        const double us = (steadySeconds() - start) * 1e6 / (double(produced) / 128.0);
        if (rep > 0 && us < best) best = us;
    }
    return best;
}

// Feeds Maschine clock samples (44.1 kHz blocks, exact times on the model's clock) up to model time t.
struct ModelMaschine {
    double next = 0.0;
    FrameIndex frame = 1000000;
    void upTo(DeviceEngine& e, double t) {
        for (; next <= t; next += kMasBlock / 44100.0, frame += kMasBlock) e.onMaschineClock({next, frame}, 44100.0, 1);
    }
    static constexpr int kMasBlock = 128;
};

// Ruling 60 (c): a Digitone II-sized device (24 stereo sources, 48 channels, Overbridge 2) through the whole path:
// model USB -> OverbridgeBackend -> DeviceEngine with the real resampler, every source in use, a real segment. The
// processing per transfer is measured in real time on this PC and scaled to the Atom by the resampler's 42-channel
// figure (PC now vs. 331.8 us on the Atom, Task 12 step 5).
static void digitoneSizedEngineCost() {
    FakeDevice fd(24);
    const double pc42 = resamplerPerBlockUs(42), atomScale = pc42 > 0.0 ? 331.8 / pc42 : 0.0;
    for (const Profile profile : {Profile::Low, Profile::Safe}) {
        ModelRig rig(fd.dev, profile, {}, true);
        const DeviceDescription desc = rig.b->describe();
        TempDir dir;
        SegmentLayout layout;
        layout.rate = 44100;
        layout.device_name = desc.name;
        layout.serial = "SER48";
        layout.sources = desc.sources;
        layout.ring_frames = 48000;
        std::string why;
        std::unique_ptr<Segment> seg = Segment::create(layout, why, dir.path);
        CHECK(seg != nullptr);
        if (!seg) return;
        std::vector<int> all;
        for (size_t i = 0; i < desc.sources.size(); ++i) all.push_back(int(i));
        CHECK(desc.sources.size() == 24 && channelsOf(desc.sources) == 48);
        DeviceEngine engine(*rig.b, *seg, 128 + desc.transfer_frames, all);
        CHECK(engine.start(why));
        ModelMaschine mas;
        auto between = [&] { mas.upTo(engine, rig.t); };
        rig.run(0.5, [] { return 0.0; }, between);   // anchored and writing
        rig.b->usbStats(true);
        rig.run(kSanitized ? 1.5 : 3.0, [] { return 0.0; }, between);
        const OverbridgeBackend::UsbStats s = rig.b->usbStats(false);
        const DeviceEngine::Stats es = engine.stats();
        const double transferUs = desc.transfer_frames * 1e6 / 48000.0;
        printf("digitoneSizedEngineCost: 48 channels, %s (%d frames, %.0f us): processing per transfer mean %.0f max "
               "%.0f us on this PC%s (%.1f %% of the transfer); resampler 42 ch here %.1f us per 128-frame block, "
               "Atom 331.8 -> x%.2f: Atom estimate mean %.0f us (%.1f %% of the transfer); engine transfers %llu, "
               "written to %lld\n",
               profile == Profile::Low ? "low" : "safe", desc.transfer_frames, transferUs, s.processMeanUs,
               s.processMaxUs, kSanitized ? " (sanitized: not meaningful)" : "", 100.0 * s.processMeanUs / transferUs,
               pc42, atomScale, s.processMeanUs * atomScale, 100.0 * s.processMeanUs * atomScale / transferUs,
               (unsigned long long)es.transfers, (long long)es.writtenTo);
        CHECK(es.transfers > 0 && es.writtenTo > 0 && s.processMeanUs > 0.0);
        CHECK(rig.model->lost == 0 && s.overflows == 0);
        if (!kSanitized) CHECK(s.processMeanUs < transferUs);
        engine.stop();
    }
}

// Ruling 60 (d): the processing side overloaded (5 ms per 1.46 ms transfer for 0.5 s, then 0.5 ms). The IN queue
// fills (high-water mark 32), the transfers that find it full are counted and reach DeviceEngine as lost(), which
// re-syncs; afterwards the backlog drains, the lag is back under one transfer and nothing overflows. The device
// itself loses nothing. Under the sanitizers: no undefined behaviour anywhere on the way.
static void processingOverloadRecovers() {
    ModelRig rig(*obDeviceByPid(0x0b4a), Profile::Low, {});
    const DeviceDescription desc = rig.b->describe();
    TempDir dir;
    SegmentLayout layout;
    layout.rate = 44100;
    layout.device_name = desc.name;
    layout.serial = "SER123";
    layout.sources = desc.sources;
    layout.ring_frames = 48000;
    std::string why;
    std::unique_ptr<Segment> seg = Segment::create(layout, why, dir.path);
    CHECK(seg != nullptr);
    if (!seg) return;
    DeviceEngine engine(*rig.b, *seg, 128 + 70, {0});
    CHECK(engine.start(why));
    ModelMaschine mas;
    auto between = [&] { mas.upTo(engine, rig.t); };
    rig.run(1.0, [] { return 0.2e-3; }, between);
    const OverbridgeBackend::UsbStats calm = rig.b->usbStats(true);
    const DeviceEngine::Stats before = engine.stats();
    rig.run(1.5, [] { return 5e-3; }, between);
    rig.run(1.7, [] { return 0.5e-3; }, between);   // the backlog drains
    const OverbridgeBackend::UsbStats over = rig.b->usbStats(true);
    const DeviceEngine::Stats mid = engine.stats();
    rig.run(2.7, [] { return 0.5e-3; }, between);
    const OverbridgeBackend::UsbStats after = rig.b->usbStats(true);
    const DeviceEngine::Stats end = engine.stats();
    printf("processingOverloadRecovers: calm: overflows %llu, lag max %.2f ms; overloaded 0.5 s: queue max %u, "
           "overflows %llu (%llu frames), lag max %.1f ms, %llu over 2 ms; engine lost %llu frames, resyncs %llu -> "
           "%llu; afterwards: overflows %llu, lag max %.2f ms, resyncs %llu more; device lost %llu blocks\n",
           (unsigned long long)calm.overflows, calm.lagMaxUs / 1e3, over.ringHigh, (unsigned long long)over.overflows,
           (unsigned long long)over.overflowFrames, over.lagMaxUs / 1e3, (unsigned long long)over.lagOver2ms,
           (unsigned long long)mid.lostFrames, (unsigned long long)before.resyncs, (unsigned long long)mid.resyncs,
           (unsigned long long)after.overflows, after.lagMaxUs / 1e3,
           (unsigned long long)(end.resyncs - mid.resyncs), (unsigned long long)rig.model->lost);
    CHECK(calm.overflows == 0);
    CHECK(over.overflows > 0 && over.overflowFrames == 70 * over.overflows);
    CHECK(over.ringHigh == OverbridgeBackend::kInRing);
    CHECK(over.lagOver2ms > 0);
    CHECK(mid.lostFrames == over.overflowFrames);   // every lost frame reached the engine, before the next frames
    CHECK(mid.resyncs > before.resyncs);
    CHECK(after.overflows == 0 && after.lagMaxUs < 1458.0);
    CHECK(end.resyncs == mid.resyncs);
    CHECK(rig.model->lost == 0);
    engine.stop();
}

// Ruling 60 (round-1 nit): "expected" IN transfers count streaming time only, from the stream's start (not from
// start()) to its failure; time without a stream is not counted as lost.
static void streamTimeCountsFromTheStreamsStart() {
    Harness h(0x0b4a);
    h.usb->openResults = {ObUsb::Status::Bandwidth};
    std::string why;
    CHECK(h.backend->start({}, why));
    h.backend->poll();                      // t = 0: refused
    h.t = 30.0;
    h.backend->poll();                      // t = 30: streaming
    CHECK(h.backend->streaming());
    h.t = 31.0;
    OverbridgeBackend::UsbStats s = h.backend->usbStats(true);
    CHECK(s.seconds == 31.0 && s.streamSeconds == 1.0 && s.inExpected == 686);   // 48000 / 70 per second
    h.t = 32.5;
    h.usb->completeIn(0, {}, 32.5, 0, {}, ObUsb::Status::NoDevice);   // gone at 32.5
    h.backend->poll();
    CHECK(!h.backend->streaming());
    h.t = 91.0;
    s = h.backend->usbStats(true);
    CHECK(s.seconds == 60.0 && s.streamSeconds == 1.5 && s.inExpected == 1029);
    printf("streamTimeCountsFromTheStreamsStart: period %.1f s, of it streaming %.1f s, %llu IN expected\n", s.seconds,
           s.streamSeconds, (unsigned long long)s.inExpected);
    h.backend->stop();
}

// A generic failure (not bandwidth, not a gone device) is tried again once after 2 s, then every 30 s; one log line.
static void genericFailureRetriesQuicklyOnce() {
    Harness h(0x0b4a);   // Syntakt
    int down = 0, up = 0;
    Backend::Callbacks cb;
    cb.connection = [&](bool c) { (c ? up : down)++; };
    h.usb->openResults = {ObUsb::Status::Failed, ObUsb::Status::Failed, ObUsb::Status::Failed};
    std::string why;
    CHECK(h.backend->start(cb, why));
    h.backend->poll();
    CHECK(h.backend->attempts() == 1 && !h.backend->streaming());
    CHECK(h.count("cannot start the stream") == 1 && h.count("trying again in 2 s") == 1);
    h.t = 1.99;
    h.backend->poll();
    CHECK(h.backend->attempts() == 1);
    h.t = 2.0;   // the quick retry, refused again: from now on every 30 s
    h.backend->poll();
    CHECK(h.backend->attempts() == 2);
    h.t = 31.99;
    h.backend->poll();
    CHECK(h.backend->attempts() == 2);
    h.t = 32.0;
    h.backend->poll();
    CHECK(h.backend->attempts() == 3);
    CHECK(h.count("cannot start the stream") == 1);   // the same failure: one line
    h.t = 62.0;   // granted
    h.backend->poll();
    CHECK(h.backend->attempts() == 4 && h.backend->streaming());
    CHECK(down == 1 && up == 1);

    // Bandwidth keeps R41's 30 s, quick retry or not.
    Harness b(0x0b4a);
    b.usb->openResults = {ObUsb::Status::Bandwidth};
    CHECK(b.backend->start({}, why));
    b.backend->poll();
    b.t = 29.99;
    b.backend->poll();
    CHECK(b.backend->attempts() == 1);
    h.backend->stop();
    b.backend->stop();
    printf("genericFailureRetriesQuicklyOnce: %d attempts, first line: %s\n", h.backend->attempts(),
           h.lines.empty() ? "-" : h.lines[0].c_str());
}

// The real USB thread (not manual mode) against the fake: it opens, streams, and stop() ends it for good, also while
// it waits for a retry. For the thread sanitizer.
static void threadStartsAndStops() {
    for (const bool refuse : {false, true}) {
        UsbDeviceInfo u;
        u.vid = kElektronVid;
        u.pid = 0x0b4a;
        auto fake = std::make_unique<FakeUsb>();
        FakeUsb* usb = fake.get();
        if (refuse) usb->openResults = {ObUsb::Status::Bandwidth};
        std::atomic<int> lines{0};
        OverbridgeBackend::Hooks h;
        h.log = [&](const char*) { lines++; };
        OverbridgeBackend b(*obDeviceByPid(0x0b4a), u, Profile::Low, std::move(fake), h);
        std::string why;
        CHECK(b.start({}, why));
        // Poll against a deadline (about 1 s), not a fixed sleep: under TSan on a loaded host attempt() can be slow.
        // attempts() counts at the start of attempt(), streaming() is true at its end.
        for (int i = 0; i < 200 && (b.attempts() == 0 || b.streaming() != !refuse); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(b.streaming() == !refuse);
        const auto t0 = std::chrono::steady_clock::now();
        b.stop();
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        CHECK(took < 0.5);                       // a waiting thread is woken, not waited for
        CHECK(b.attempts() == 1 && !b.streaming());
        CHECK(usb->closes == (refuse ? 0 : 1));   // a refused open claimed nothing
        printf("threadStartsAndStops (%s): stopped in %.1f ms, %d log lines\n", refuse ? "refused" : "streaming",
               took * 1e3, lines.load());
    }
}

// An ObUsb for the threaded back end: pump() makes completions in real time, one per submitted transfer every
// `period` seconds (IN and OUT alike), each IN transfer carrying its stream's number (the count of opens) in every
// sample. gone: IN completions report NoDevice (the box was unplugged). All of it runs on the USB thread but wake()
// and the counters the test reads.
struct TimedUsb : ObUsb {
    explicit TimedUsb(double period_) : period(period_) {}
    const double period;
    std::atomic<int> opens{0}, closes{0};
    std::atomic<bool> gone{false}, woken{false};
    Plan plan;
    Sink* sink = nullptr;
    bool isOpen = false;
    int blockLen = 0, blocks = 0;
    std::vector<std::vector<uint8_t>> in, out;
    std::deque<int> inQ, outQ;
    double next = 0.0;

    Status open(const ObDevice& d, const Plan& p, Sink* s, std::string&) override {
        plan = p;
        sink = s;
        const int stream = opens.fetch_add(1) + 1;
        blockLen = ob::v2BlockLen(d.outputs, d.output_count);
        blocks = p.in_length / blockLen;
        in.assign(size_t(p.in_transfers), std::vector<uint8_t>(size_t(p.in_length), 0));
        out.assign(size_t(p.out_transfers), std::vector<uint8_t>(size_t(p.out_length), 0));
        inQ.clear();
        outQ.clear();
        isOpen = true;
        next = steadySeconds() + period;
        // Remember the stream in the template every completion copies (4-byte big-endian samples: Syntakt).
        tmpl.assign(size_t(p.in_length), 0);
        for (int k = 0; k < blocks; ++k) {
            uint8_t* b = tmpl.data() + size_t(k * blockLen);
            b[0] = 0x07;
            for (int f = 0; f < 7 * d.output_count; ++f) b[32 + 4 * f] = uint8_t(stream);
        }
        return Status::Ok;
    }
    uint8_t* buffer(bool isIn, int slot) override { return (isIn ? in : out)[size_t(slot)].data(); }
    Status submit(bool isIn, int slot) override {
        (isIn ? inQ : outQ).push_back(slot);
        return Status::Ok;
    }
    Status pump(int timeout_ms) override {
        const double until = std::min(next, steadySeconds() + timeout_ms * 1e-3);
        while (steadySeconds() < until && !woken.exchange(false))
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        if (steadySeconds() < next) return Status::Ok;
        next += period;
        if (!inQ.empty()) {
            const int s = inQ.front();
            inQ.pop_front();
            memcpy(in[size_t(s)].data(), tmpl.data(), tmpl.size());
            const Status st = gone.load() ? Status::NoDevice : Status::Ok;
            sink->completed(Completion{true, s, st, in[size_t(s)].data(), plan.in_length, nullptr, steadySeconds()});
        }
        if (!outQ.empty() && isOpen) {
            const int s = outQ.front();
            outQ.pop_front();
            sink->completed(Completion{false, s, Status::Ok, out[size_t(s)].data(), plan.out_length, nullptr,
                                       steadySeconds()});
        }
        return Status::Ok;
    }
    void wake() override { woken = true; }
    void close() override {
        if (isOpen) closes.fetch_add(1);
        isOpen = false;
        inQ.clear();
        outQ.clear();
    }

private:
    std::vector<uint8_t> tmpl;
};

static int streamOf(const float* frames) { return int(std::lround(double(frames[0]) * INT32_MAX / 16777216.0)); }

// Ruling 60 (e): both threads, real time. Start and stop at random points; stop() always returns soon, every stream
// opened is closed; the futex wake-up latency (completion to processing start) is measured.
static void threadsStartAndStopAnywhere() {
    std::mt19937 rng(60);
    std::uniform_int_distribution<int> after(0, 15);
    double worstStop = 0.0;
    int captured = 0;
    for (int i = 0; i < 50; ++i) {
        UsbDeviceInfo u;
        u.vid = kElektronVid;
        u.pid = 0x0b4a;
        auto fake = std::make_unique<TimedUsb>(70 / 48000.0);
        TimedUsb* usb = fake.get();
        OverbridgeBackend::Hooks h;
        h.log = [](const char*) {};
        OverbridgeBackend b(*obDeviceByPid(0x0b4a), u, Profile::Low, std::move(fake), h);
        std::atomic<int> n{0};
        Backend::Callbacks cb;
        cb.captured = [&](const float*, int, double) { n++; };
        std::string why;
        CHECK(b.start(cb, why));
        std::this_thread::sleep_for(std::chrono::milliseconds(after(rng)));
        const double t0 = steadySeconds();
        b.stop();
        worstStop = std::max(worstStop, steadySeconds() - t0);
        CHECK(usb->closes.load() == usb->opens.load());
        captured += n.load();
    }
    CHECK(worstStop < 0.2);
    // Wake-up latency: 0.5 s of streaming with a callback that does nothing.
    UsbDeviceInfo u;
    u.vid = kElektronVid;
    u.pid = 0x0b4a;
    OverbridgeBackend::Hooks h;
    h.log = [](const char*) {};
    OverbridgeBackend b(*obDeviceByPid(0x0b4a), u, Profile::Low, std::make_unique<TimedUsb>(70 / 48000.0), h);
    Backend::Callbacks cb;
    cb.captured = [](const float*, int, double) {};
    std::string why;
    CHECK(b.start(cb, why));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const OverbridgeBackend::UsbStats s = b.usbStats(false);
    b.stop();
    printf("threadsStartAndStopAnywhere: 50 start/stop, %d transfers processed, slowest stop %.1f ms; wake-up "
           "latency (completion to processing, this PC, normal priority%s): mean %.0f max %.0f us over %llu "
           "transfers, %llu futex wakes\n",
           captured, worstStop * 1e3, kSanitized ? ", sanitized" : "", s.lagMeanUs, s.lagMaxUs,
           (unsigned long long)s.inTransfers, (unsigned long long)s.wakes);
    CHECK(s.inTransfers > 100);
}

// Ruling 60 (e): the device is gone mid-stream, then back. connection(false), then connection(true), in that order
// on the processing thread; no captured() of the old stream after connection(false), only the new stream's after
// connection(true). And stop() while the processing side is overloaded returns soon; the queue overflowed meanwhile.
static void threadsDisconnectReconnectAndOverload() {
    UsbDeviceInfo u;
    u.vid = kElektronVid;
    u.pid = 0x0b4a;
    auto fake = std::make_unique<TimedUsb>(70 / 48000.0);
    TimedUsb* usb = fake.get();
    std::atomic<double> offset{0.0};
    OverbridgeBackend::Hooks h;
    h.clock = [&offset] { return steadySeconds() + offset.load(); };
    h.log = [](const char*) {};
    OverbridgeBackend b(*obDeviceByPid(0x0b4a), u, Profile::Low, std::move(fake), h);
    std::vector<int> events;   // processing thread only until stop(): stream number per captured(), -1 / -2 per connection
    events.reserve(100000);
    std::atomic<int> fromStream1{0}, fromStream2{0}, downs{0}, ups{0};
    std::atomic<bool> slow{false};
    Backend::Callbacks cb;
    cb.captured = [&](const float* f, int, double) {
        const int s = streamOf(f);
        if (events.size() < events.capacity()) events.push_back(s);
        (s == 1 ? fromStream1 : fromStream2)++;
        if (slow.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    };
    cb.connection = [&](bool c) {
        events.push_back(c ? -2 : -1);
        (c ? ups : downs)++;
    };
    std::string why;
    CHECK(b.start(cb, why));
    auto waitFor = [](const std::function<bool()>& done, double seconds) {
        const double end = steadySeconds() + seconds;
        while (!done() && steadySeconds() < end) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return done();
    };
    CHECK(waitFor([&] { return fromStream1.load() >= 20; }, 5.0));
    usb->gone = true;   // unplugged
    CHECK(waitFor([&] { return downs.load() == 1; }, 5.0));
    usb->gone = false;
    offset = 31.0;      // the 30 s retry is due (the USB thread looks again within a second)
    CHECK(waitFor([&] { return fromStream2.load() >= 20; }, 5.0));
    // Overload: the processing side takes 5 ms per 1.46 ms transfer.
    slow = true;
    CHECK(waitFor([&] { return b.usbStats(false).overflows > 0; }, 5.0));
    const double t0 = steadySeconds();
    b.stop();
    const double took = steadySeconds() - t0;
    // After stop() no callback runs: the events are ours to read.
    int down = -1, up = -1, bad = 0;
    for (size_t i = 0; i < events.size(); ++i) {
        const int e = events[i];
        if (e == -1) down = down < 0 ? int(i) : (++bad, down);
        else if (e == -2) up = up < 0 ? int(i) : (++bad, up);
        else if (down < 0) bad += e != 1;                 // before the unplug: stream 1 only
        else if (up < 0) ++bad;                           // between: nothing
        else bad += e != 2;                               // after the replug: stream 2 only
    }
    printf("threadsDisconnectReconnectAndOverload: %zu events, connection(false) at %d, (true) at %d, %d out of "
           "order; %d opens, %d closes; stop() under overload took %.1f ms\n",
           events.size(), down, up, bad, usb->opens.load(), usb->closes.load(), took * 1e3);
    CHECK(down > 0 && up > down && bad == 0);
    CHECK(downs.load() == 1 && ups.load() == 1);
    CHECK(usb->opens.load() == 2 && usb->closes.load() == 2);
    CHECK(took < 0.2);
}

int main() {
    threadStartsAndStops();
    threadsStartAndStopAnywhere();
    threadsDisconnectReconnectAndOverload();
    deviceTableNamesMatchManual();
    unknownPidIsRefusedWithName();
    decodesV2TransferIntoTracks();
    encodesV2Destinations();
    v3TransfersFollowTheTable();
    bandwidthRefusalIsReported();
    genericFailureRetriesQuicklyOnce();
    streamTimeCountsFromTheStreamsStart();
    v2KeepsTheDeviceDrained();
    usbThreadStallsNeedMoreInFlight();
    inCallbackStaysShort();
    digitoneSizedEngineCost();
    processingOverloadRecovers();
    printf("overbridge_test: %d failed\n", checkFailures);
    return checkExit();
}
