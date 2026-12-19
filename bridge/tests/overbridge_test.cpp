// The Overbridge back end without a USB device: the device table, the wire formats with hand-made transfers in
// Overwitch's layout (engine.h), and the stream logic against a fake ObUsb in manual mode (no thread, a test clock).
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
#include <string>
#include <vector>

using namespace bridge;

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

    Harness(uint16_t pid, Profile profile = Profile::Low) {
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
        backend = std::make_unique<OverbridgeBackend>(*obDeviceByPid(pid), u, profile, std::move(fake), h);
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
// Maschine+, 2026-12-18: 0.7 % / 4.8 % of the frames missing). Time is *t, the harness clock, which the test's
// callbacks advance by their processing time, as the real ones use the USB thread's time.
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
    // Interrupt transfers, three IN and two OUT in flight (ruling 59), all submitted at once, IN first.
    CHECK(h.usb->plan.in_packets == 0 && h.usb->plan.in_transfers == 3 && h.usb->plan.out_transfers == 2);
    CHECK(h.usb->plan.in_length == 10 * ob::v2BlockLen(d.outputs, d.output_count));
    CHECK(h.usb->plan.timeout_ms == 13);   // 10 ms + the two 1.46 ms transfers a queued request waits behind
    CHECK((h.usb->submitted == std::vector<std::pair<bool, int>>{{true, 0}, {true, 1}, {true, 2}, {false, 0},
                                                                  {false, 1}}));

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
    // The IN transfer is resubmitted from its completion, before captured() runs.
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
    h.usb->completeIn(1, next, 2.0);
    h.backend->poll();
    st = h.backend->usbStats(true);
    CHECK(st.inFailed == 1 && st.inTransfers == 3);
    CHECK(st.counterIrregular == 2 && st.counterIrregularAtStart == 1 && st.lostFrames == 7 && st.lastStep == 14);
    CHECK(st.lastGapBlock == 4);
    const std::string line = h.backend->diagnostics();   // a fresh period: all zero
    CHECK(line.find("IN 0 of ") == 0 && line.find("3 in flight") != std::string::npos &&
          line.find("0 frames lost, last step -1 at block -1") != std::string::npos);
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
    // Before the first completion: framed silence (Overwitch: headers set, the rest zero).
    for (int k = 0; k < 10; ++k) CHECK(be16(&h.usb->out[0][size_t(k * blockLen)]) == 0x07ff);
    for (int k = 0; k < 10; ++k) CHECK(be16(&h.usb->out[1][size_t(k * blockLen)]) == 0x07ff);
    // IN is submitted before OUT (engine.c prepare_v2).
    CHECK(h.usb->submitted.size() == 5 && h.usb->submitted[2].first && !h.usb->submitted[3].first);

    for (int round = 0; round < 2; ++round) {
        h.usb->completeOut(0, 0.5 + round);
        h.backend->poll();
        CHECK(asked == 70);
        const uint8_t* b = h.usb->out[0].data();
        int bad = 0;
        for (int k = 0; k < 10; ++k) {
            const uint8_t* blk = b + k * blockLen;
            if (be16(blk) != 0x07ff || be16(blk + 2) != uint16_t(70 * round + 7 * k)) ++bad;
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
    std::vector<int> outFrames;
    for (int k = 0; k < 5; ++k) {
        h.usb->completeOut(k % 3, 0.01 + k * 0.003);
        h.backend->poll();
        const uint8_t* q = h.usb->out[size_t(k % 3)].data();
        outFrames.push_back((le16(q) & 0xff) + (le16(q + 396) & 0xff) + (le16(q + 792) & 0xff));
        CHECK((le16(q) & 0xff00) == 0xff00);
        CHECK(le32(q + 4) == int32_t(0.25 * INT32_MAX));
    }
    CHECK((outFrames == std::vector<int>{144, 144, 144, 144, 139}));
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

// The model's reference: Overbridge 2 as Overwitch paces it (one IN and one OUT in flight, each resubmitted only
// after its callback's work) loses blocks in the model, as the Syntakt did on the Maschine+. Guards the model.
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
    uint64_t made = 0, lost = 0, delivered = 0, outUnderruns = 0;
    size_t maxInQueued = 0;
    double maxAge = 0.0;
    unsigned timeoutMs = 0;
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

// The back end on the model: `inWork` / `outWork` is what captured() / wantPlayback() cost on the USB thread.
static PacingRun modelBackend(Profile profile, double inWork, double outWork, double seconds) {
    double t = 0.0;
    UsbDeviceInfo u;
    u.vid = kElektronVid;
    u.pid = 0x0b4a;
    u.serial = "SER123";
    u.product = "Syntakt";
    auto m = std::make_unique<ModelUsb>(&t);
    ModelUsb* model = m.get();
    OverbridgeBackend::Hooks h;
    h.clock = [&t] { return t; };
    h.log = [](const char*) {};
    h.manual = true;
    OverbridgeBackend b(*obDeviceByPid(0x0b4a), u, profile, std::move(m), h);
    PacingRun r;
    Backend::Callbacks cb;
    cb.captured = [&](const float*, int n, double) {
        r.delivered += uint64_t(n);
        t += inWork;
    };
    cb.wantPlayback = [&](float*, int, double) {
        t += outWork;
        return 0;
    };
    std::string why;
    CHECK(b.start(cb, why));
    for (int i = 0; i < 10000000 && t < seconds; ++i) b.poll();
    CHECK(b.streaming());
    r.made = model->made;
    r.lost = model->lost;
    r.outUnderruns = model->outUnderruns;
    r.maxInQueued = model->maxInQueued;
    r.maxAge = model->maxAge;
    r.timeoutMs = model->plan.timeout_ms;
    r.stats = b.usbStats(false);
    b.stop();
    return r;
}

// Device run 2026-12-18 (Syntakt, Maschine+): 0.7 % (safe) / 4.8 % (low) of the frames never arrived, as many more
// lost as there were transfers. The IN request must stay pending while the callback works, so the device's FIFO
// is always drained: no block lost, OUT never starves, and no transfer waits past its timeout.
static void v2KeepsTheDeviceDrained() {
    for (const int blocks : {10, 24}) {
        const PacingRun ref = modelReference(blocks, 500e-6, 2.0);
        CHECK(ref.lost * 100 > ref.made);   // the old pacing loses more than 1 %
        printf("v2KeepsTheDeviceDrained: one in flight, %d blocks, 0.5 ms work: %.1f %% of %llu blocks lost\n",
               blocks, 100.0 * double(ref.lost) / double(ref.made), (unsigned long long)ref.made);
    }
    for (const Profile profile : {Profile::Low, Profile::Safe}) {
        const int blocks = profile == Profile::Low ? 10 : 24;
        for (const double work : {0.0, 500e-6, 1000e-6}) {
            const PacingRun r = modelBackend(profile, work, 100e-6, 2.0);
            CHECK(r.lost == 0);
            CHECK(r.outUnderruns == 0);
            CHECK(r.made > 13000);
            // Everything made arrived, but what is still in the FIFO or in a transfer being filled.
            CHECK(r.delivered + 7 * uint64_t(2 + 3 * blocks) >= 7 * r.made);
            CHECK(r.maxAge * 1000.0 < double(r.timeoutMs));
            CHECK(r.maxInQueued == 3);
            // The diagnostics agree: no counter gap, the nominal count of IN transfers, the callback's time.
            CHECK(r.stats.counterIrregular == 0 && r.stats.lostFrames == 0 && r.stats.inShort == 0);
            CHECK(r.stats.inTransfers + 3 >= r.stats.inExpected && r.stats.inTransfers <= r.stats.inExpected + 1);
            CHECK(std::fabs(r.stats.inHandlingMaxUs - work * 1e6) < 1.0);
            CHECK(r.stats.inResubmitMaxUs < 1.0);   // resubmitted before the work
            printf("v2KeepsTheDeviceDrained: %s, %.1f ms work: %llu of %llu blocks lost, %zu IN queued at most, "
                   "longest wait %.2f ms (timeout %u ms)\n",
                   profile == Profile::Low ? "low" : "safe", work * 1e3, (unsigned long long)r.lost,
                   (unsigned long long)r.made, r.maxInQueued, r.maxAge * 1e3, r.timeoutMs);
        }
    }
    // Overloaded (each IN callback takes 5 ms, beyond what three transfers in flight cover): the device loses blocks,
    // and the diagnostics see them as counter gaps, as many frames as the model lost (but for the gaps after the last
    // block received). The model keeps its oldest blocks, so a gap shows after the two the FIFO held.
    const PacingRun o = modelBackend(Profile::Low, 5e-3, 100e-6, 2.0);
    CHECK(o.lost * 10 > o.made);
    CHECK(o.stats.lostFrames <= 7 * o.lost && o.stats.lostFrames + 7 * 100 >= 7 * o.lost);
    CHECK(o.stats.counterIrregular > 0 && o.stats.counterIrregularAtStart == 0 && o.stats.lastGapBlock == 2);
    CHECK(o.stats.inTransfers * 10 < o.stats.inExpected * 9);
    printf("v2KeepsTheDeviceDrained: low, 5 ms work: model lost %llu blocks, diagnostics %llu frames lost in %llu gaps, "
           "IN %llu of %llu expected\n",
           (unsigned long long)o.lost, (unsigned long long)o.stats.lostFrames,
           (unsigned long long)o.stats.counterIrregular, (unsigned long long)o.stats.inTransfers,
           (unsigned long long)o.stats.inExpected);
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

int main() {
    threadStartsAndStops();
    deviceTableNamesMatchManual();
    unknownPidIsRefusedWithName();
    decodesV2TransferIntoTracks();
    encodesV2Destinations();
    v3TransfersFollowTheTable();
    bandwidthRefusalIsReported();
    genericFailureRetriesQuicklyOnce();
    v2KeepsTheDeviceDrained();
    printf("overbridge_test: %d failed\n", checkFailures);
    return checkExit();
}
