// The ALSA back end without a USB device: the sample formats, the card <-> USB mapping on a fake sysfs tree, the
// matcher, alsa-lib's own null and file PCMs (from an ALSA configuration written to a temporary folder; the
// system's configuration is never read or touched), and the error handling against a fake AlsaPcm in manual mode.
#include "daemon/AlsaBackend.h"
#include "daemon/AlsaPcmLib.h"
#include "daemon/DeviceEngine.h"
#include "daemon/Log.h"
#include "daemon/ObDevices.h"
#include "daemon/UsbSysfs.h"
#include "tests/Check.h"
#include "tests/ShmTest.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace bridge;

// ---------------------------------------------------------------------------------------------------------------
// Helpers

static double mono() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return double(ts.tv_sec) + double(ts.tv_nsec) * 1e-9;
}

static void writeFile(const std::string& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary);
    f << text;
}

static std::string readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

static void makeLink(const char* target, const char* path) {
    const int rc = symlink(target, path);
    CHECK(rc == 0);
}

static void mkdirs(const std::string& path) {
    for (size_t i = 1; i <= path.size(); ++i)
        if (i == path.size() || path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
}

// A UsbDeviceInfo of the measured target device (R48): 1010music bento.
static UsbDeviceInfo bento() {
    UsbDeviceInfo u;
    u.vid = 0x368e;
    u.pid = 0x000e;
    u.serial = "BENTO0001";
    u.product = "bento";
    u.bus = 1;
    u.address = 5;
    u.has_audio_class = true;
    u.has_audio_streaming = true;
    return u;
}

// The bento as snd-usb-audio shows it: 6 capture channels, 2 playback, S24_3LE, 48 kHz; 1 ms periods.
static AlsaPcm::Setup bentoSetup() {
    AlsaPcm::Setup s;
    s.capture = {6, SampleFormat::S24_3LE};
    s.playback = {2, SampleFormat::S24_3LE};
    s.rate = 48000;
    s.period_frames = 48;
    s.buffer_frames = 192;
    s.linked = true;
    return s;
}

class FakePcm : public AlsaPcm {
public:
    std::deque<Status> openResults, waitResults, readResults, writeResults, recoverResults;   // empty: Ok
    Setup grant = bentoSetup();
    bool unplugged = false;      // every call is Gone, as on a PCM whose device left (or that was closed)
    int ready = 0;               // capture reads that have data
    int opens = 0, closes = 0, starts = 0, recovers = 0, reads = 0, writes = 0, lastPrefill = -1;
    double* clock = nullptr;     // `now` of a read
    bool isOpen = false;
    Request lastRequest;

    Status open(const Request& req, Setup& s, std::string& why) override {
        ++opens;
        lastRequest = req;
        if (unplugged) { why = "no ALSA card for the device"; return Status::Gone; }
        const Status st = next(openResults);
        if (st != Status::Ok) { why = "fake open refused"; return st; }
        s = grant;
        if (!req.playback) s.playback = Direction{};   // capture only, as AlsaLibPcm opens it
        isOpen = true;
        return Status::Ok;
    }
    Status start(int prefill) override {
        ++starts;
        lastPrefill = prefill;
        return unplugged ? Status::Gone : Status::Ok;
    }
    Status wait(int) override {
        if (unplugged) return Status::Gone;
        const Status st = next(waitResults);
        if (st != Status::Ok) return st;
        return ready > 0 || !readResults.empty() ? Status::Ok : Status::Again;
    }
    Status read(uint8_t* data, int frames, int& got, double& now, bool& hw) override {
        got = 0;
        if (unplugged) return Status::Gone;
        const Status st = next(readResults);
        if (st != Status::Ok) return st;
        if (ready <= 0) return Status::Again;
        --ready;
        ++reads;
        got = std::min(frames, grant.period_frames);
        memset(data, 0, size_t(got) * size_t(grant.capture.channels) * size_t(sampleBytes(grant.capture.format)));
        now = clock ? *clock : 0.0;
        hw = true;
        return Status::Ok;
    }
    Status write(const uint8_t*, int frames, int& written) override {
        written = 0;
        if (unplugged) return Status::Gone;
        const Status st = next(writeResults);
        if (st != Status::Ok) return st;
        ++writes;
        written = frames;
        return Status::Ok;
    }
    Status recover(Status, int prefill) override {
        ++recovers;
        lastPrefill = prefill;
        if (unplugged) return Status::Gone;
        return next(recoverResults);
    }
    void close() override {
        if (isOpen) ++closes;
        isOpen = false;
    }

private:
    static Status next(std::deque<Status>& q) {
        if (q.empty()) return Status::Ok;
        const Status s = q.front();
        q.pop_front();
        return s;
    }
};

// A back end on a FakePcm in manual mode, with a test clock and the log lines kept.
struct Harness {
    double t = 0.0;
    std::vector<std::string> lines;
    FakePcm* pcm = nullptr;
    std::unique_ptr<AlsaBackend> backend;

    Harness() {
        auto fake = std::make_unique<FakePcm>();
        pcm = fake.get();
        pcm->clock = &t;
        AlsaBackend::Hooks h;
        h.clock = [this] { return t; };
        h.log = [this](const char* s) { lines.push_back(s); };
        h.manual = true;
        backend = std::make_unique<AlsaBackend>(alsaDescribe(bento(), bentoSetup()), alsaRequest(Profile::Low),
                                                bentoSetup(), std::move(fake), h);
    }
    int count(const char* what) const {
        int n = 0;
        for (const std::string& l : lines) n += l.find(what) != std::string::npos;
        return n;
    }
};

// ---------------------------------------------------------------------------------------------------------------
// Tests

static void sampleFormatConversions() {
    float f[4];
    uint8_t b[16];

    // S16_LE
    const uint8_t s16[] = {0x00, 0x80, 0xff, 0x7f, 0x01, 0x00, 0xff, 0xff};
    decodeSamples(SampleFormat::S16_LE, s16, f, 4);
    CHECK(f[0] == -1.0f && f[1] == 32767.0f / 32768.0f && f[2] == 1.0f / 32768.0f && f[3] == -1.0f / 32768.0f);
    const float in16[] = {1.0f, -1.0f, 2.0f, std::numeric_limits<float>::quiet_NaN()};
    encodeSamples(SampleFormat::S16_LE, in16, b, 4);
    CHECK(b[0] == 0xff && b[1] == 0x7f && b[2] == 0x00 && b[3] == 0x80 && b[4] == 0xff && b[5] == 0x7f &&
          b[6] == 0 && b[7] == 0);
    const float round16[] = {0.25f / 32768.0f, 0.75f / 32768.0f, -0.75f / 32768.0f, 0.5f};
    encodeSamples(SampleFormat::S16_LE, round16, b, 4);
    CHECK(b[0] == 0 && b[1] == 0 && b[2] == 1 && b[3] == 0 && b[4] == 0xff && b[5] == 0xff && b[6] == 0x00 &&
          b[7] == 0x40);
    bool all16 = true;
    for (int v = -32768; v < 32768; ++v) {
        const uint8_t x[2] = {uint8_t(v), uint8_t(v >> 8)};
        float y;
        uint8_t z[2];
        decodeSamples(SampleFormat::S16_LE, x, &y, 1);
        encodeSamples(SampleFormat::S16_LE, &y, z, 1);
        all16 = all16 && z[0] == x[0] && z[1] == x[1];
    }
    CHECK(all16);

    // S24_3LE (the bento's)
    const uint8_t s24[] = {0x00, 0x00, 0x80, 0xff, 0xff, 0x7f, 0x56, 0x34, 0x12, 0xff, 0xff, 0xff};
    decodeSamples(SampleFormat::S24_3LE, s24, f, 4);
    CHECK(f[0] == -1.0f && f[1] == 8388607.0f / 8388608.0f && f[2] == float(0x123456) / 8388608.0f &&
          f[3] == -1.0f / 8388608.0f);
    const float in24[] = {1.0f, -1.0f, -5.0f, 0.5f};
    encodeSamples(SampleFormat::S24_3LE, in24, b, 4);
    CHECK(b[0] == 0xff && b[1] == 0xff && b[2] == 0x7f && b[3] == 0 && b[4] == 0 && b[5] == 0x80 && b[6] == 0 &&
          b[7] == 0 && b[8] == 0x80 && b[9] == 0 && b[10] == 0 && b[11] == 0x40);
    bool all24 = true;
    for (int v = -8388608; v < 8388608; v += 997) {
        const uint8_t x[3] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16)};
        float y;
        uint8_t z[3];
        decodeSamples(SampleFormat::S24_3LE, x, &y, 1);
        encodeSamples(SampleFormat::S24_3LE, &y, z, 1);
        all24 = all24 && memcmp(x, z, 3) == 0;
    }
    CHECK(all24);

    // S24_LE: 24 bits in the low three bytes of four; the top byte is ignored on input, the sign on output.
    const uint8_t s24in4[] = {0x56, 0x34, 0x12, 0xab, 0x00, 0x00, 0x80, 0x00, 0xff, 0xff, 0x7f, 0xff};
    decodeSamples(SampleFormat::S24_LE, s24in4, f, 3);
    CHECK(f[0] == float(0x123456) / 8388608.0f && f[1] == -1.0f && f[2] == 8388607.0f / 8388608.0f);
    const float in24in4[] = {-1.0f, 1.0f};
    encodeSamples(SampleFormat::S24_LE, in24in4, b, 2);
    CHECK(b[0] == 0 && b[1] == 0 && b[2] == 0x80 && b[3] == 0xff && b[4] == 0xff && b[5] == 0xff && b[6] == 0x7f &&
          b[7] == 0x00);

    // S32_LE
    const uint8_t s32[] = {0, 0, 0, 0x80, 0xff, 0xff, 0xff, 0x7f, 0, 0, 0, 0x40};
    decodeSamples(SampleFormat::S32_LE, s32, f, 3);
    CHECK(f[0] == -1.0f && f[1] == 1.0f && f[2] == 0.5f);   // 0x7fffffff / 2^31 rounds to 1.0f in a float
    const float in32[] = {1.0f, -1.0f, 0.123456f, -3.0f};
    encodeSamples(SampleFormat::S32_LE, in32, b, 4);
    CHECK(b[0] == 0xff && b[1] == 0xff && b[2] == 0xff && b[3] == 0x7f);   // no overflow at +1.0
    CHECK(b[4] == 0 && b[5] == 0 && b[6] == 0 && b[7] == 0x80);
    CHECK(b[12] == 0 && b[13] == 0 && b[14] == 0 && b[15] == 0x80);
    float back;
    decodeSamples(SampleFormat::S32_LE, b + 8, &back, 1);
    CHECK(back == 0.123456f);

    CHECK(sampleBytes(SampleFormat::S16_LE) == 2 && sampleBytes(SampleFormat::S24_3LE) == 3 &&
          sampleBytes(SampleFormat::S24_LE) == 4 && sampleBytes(SampleFormat::S32_LE) == 4);
    CHECK(strcmp(sampleFormatName(SampleFormat::S24_3LE), "S24_3LE") == 0);
    printf("sampleFormatConversions: S16_LE, S24_3LE, S24_LE, S32_LE\n");
}

// A fake /sys: card0 on PCI (HDA), card1 the bento at 1-2 (bus 1, device 5), card2 an Elektron box in Overbridge
// mode at 1-3 (MIDI only to snd-usb-audio), and the USB device links of bus/usb/devices.
static void buildFakeSysfs(const std::string& root, uint16_t elektronPid) {
    const std::string pci = root + "/devices/pci0000:00";
    const std::string hub = pci + "/0000:00:14.0/usb1";
    struct Dev {
        const char* name;
        const char* vid;
        const char* pid;
        const char* serial;
        const char* product;
        int devnum;
        std::vector<std::pair<const char*, const char*>> interfaces;   // class, subclass
    };
    char ePid[8];
    snprintf(ePid, sizeof ePid, "%04x", unsigned(elektronPid));
    const Dev devs[] = {
        {"1-2", "368e", "000e", "BENTO0001", "bento", 5, {{"01", "01"}, {"01", "02"}, {"01", "02"}, {"01", "03"}}},
        {"1-3", "1935", ePid, "ELK0001", "Syntakt", 7, {{"ff", "00"}, {"ff", "00"}, {"ff", "00"}, {"01", "03"}}},
    };
    mkdirs(hub);
    writeFile(hub + "/busnum", "1\n");
    writeFile(hub + "/devnum", "1\n");
    writeFile(hub + "/idVendor", "1d6b\n");
    writeFile(hub + "/idProduct", "0002\n");
    mkdirs(root + "/bus/usb/devices");
    mkdirs(root + "/class/sound");
    makeLink("../../../devices/pci0000:00/0000:00:14.0/usb1", (root + "/bus/usb/devices/usb1").c_str());
    int card = 1;
    for (const Dev& d : devs) {
        const std::string dir = hub + "/" + d.name;
        mkdirs(dir);
        writeFile(dir + "/idVendor", std::string(d.vid) + "\n");
        writeFile(dir + "/idProduct", std::string(d.pid) + "\n");
        writeFile(dir + "/serial", std::string(d.serial) + "\n");
        writeFile(dir + "/product", std::string(d.product) + "\n");
        writeFile(dir + "/busnum", "1\n");
        writeFile(dir + "/devnum", std::to_string(d.devnum) + "\n");
        writeFile(dir + "/devpath", std::string(d.name + 2) + "\n");
        for (size_t i = 0; i < d.interfaces.size(); ++i) {
            const std::string itf = dir + "/" + d.name + ":1." + std::to_string(i);
            mkdirs(itf);
            writeFile(itf + "/bInterfaceClass", std::string(d.interfaces[i].first) + "\n");
            writeFile(itf + "/bInterfaceSubClass", std::string(d.interfaces[i].second) + "\n");
            makeLink(("../../../devices/pci0000:00/0000:00:14.0/usb1/" + std::string(d.name) + "/" + d.name + ":1." +
                     std::to_string(i)).c_str(),
                    (root + "/bus/usb/devices/" + d.name + ":1." + std::to_string(i)).c_str());
        }
        makeLink(("../../../devices/pci0000:00/0000:00:14.0/usb1/" + std::string(d.name)).c_str(),
                (root + "/bus/usb/devices/" + d.name).c_str());
        // The card hangs below the interface snd-usb-audio bound (the first audio one), as in the real sysfs.
        const std::string itf0 = dir + "/" + d.name + ":1." + (d.vid[0] == '1' ? "3" : "0");
        const std::string c = itf0 + "/sound/card" + std::to_string(card);
        mkdirs(c);
        makeLink(("../../../" + std::string(d.name) + ":1." + (d.vid[0] == '1' ? "3" : "0")).c_str(),
                (c + "/device").c_str());
        writeFile(c + "/id", d.vid[0] == '1' ? "Syntakt\n" : "bento\n");
        const std::string rel = c.substr(root.size() + 1);
        makeLink(("../../" + rel).c_str(), (root + "/class/sound/card" + std::to_string(card)).c_str());
        ++card;
    }
    // card0: on PCI, not USB.
    const std::string hda = pci + "/0000:00:1f.3";
    mkdirs(hda + "/sound/card0");
    writeFile(hda + "/vendor", "0x8086\n");
    makeLink("../../../0000:00:1f.3", (hda + "/sound/card0/device").c_str());
    writeFile(hda + "/sound/card0/id", "PCH\n");
    makeLink("../../devices/pci0000:00/0000:00:1f.3/sound/card0", (root + "/class/sound/card0").c_str());
}

static uint16_t servedElektronPid() {
    for (int i = 0; i < obDeviceCount(); ++i) {
        UsbDeviceInfo u;
        u.vid = kElektronVid;
        u.pid = obDeviceAt(i).pid;
        if (obServes(u)) return u.pid;
    }
    return 0;
}

static void sysfsMapsCardToUsbDevice() {
    TempDir dir;
    const uint16_t ePid = servedElektronPid();
    CHECK(ePid != 0);
    buildFakeSysfs(dir.path, ePid);

    const std::vector<UsbSoundCard> cards = usbSoundCards(dir.path);
    CHECK(cards.size() == 2);   // card0 is on PCI
    if (cards.size() != 2) return;
    CHECK(cards[0].card == 1 && cards[0].id == "bento");
    CHECK(cards[0].usb.vid == 0x368e && cards[0].usb.pid == 0x000e);
    CHECK(cards[0].usb.serial == "BENTO0001" && cards[0].usb.product == "bento");
    CHECK(cards[0].usb.bus == 1 && cards[0].usb.address == 5 && cards[0].usb.devpath == "2");
    CHECK(cards[0].usb.has_audio_class && cards[0].usb.has_audio_streaming);
    CHECK(cards[1].card == 2 && cards[1].id == "Syntakt");
    CHECK(cards[1].usb.vid == kElektronVid && cards[1].usb.pid == ePid);
    CHECK(cards[1].usb.has_audio_class && !cards[1].usb.has_audio_streaming);   // MIDI only

    UsbDeviceInfo u = bento();
    CHECK(findUsbSoundCard(cards, u) == 0);
    u.address = 9;                       // replugged: a new address, the same serial
    CHECK(findUsbSoundCard(cards, u) == 0);
    u.serial = "";                       // no serial and a stale address: not found
    CHECK(findUsbSoundCard(cards, u) == -1);
    u = bento();
    u.pid = 0x000f;                      // another product at the bento's address: not it
    CHECK(findUsbSoundCard(cards, u) == -1);

    UsbSysfsDevice d;
    CHECK(usbDeviceFromSysfs(dir.path, 1, 5, d));
    CHECK(d.serial == "BENTO0001" && d.product == "bento" && d.vid == 0x368e && d.has_audio_streaming);
    CHECK(usbDeviceFromSysfs(dir.path, 1, 7, d) && d.product == "Syntakt" && !d.has_audio_streaming);
    CHECK(!usbDeviceFromSysfs(dir.path, 1, 42, d));
    CHECK(!usbDeviceFromSysfs(dir.path + "/nonexistent", 1, 5, d));
    CHECK(usbSoundCards(dir.path + "/nonexistent").empty());
    printf("sysfsMapsCardToUsbDevice: card %d '%s' = %04x:%04x serial %s\n", cards[0].card, cards[0].id.c_str(),
           unsigned(cards[0].usb.vid), unsigned(cards[0].usb.pid), cards[0].usb.serial.c_str());
}

static void matcherRefusesOverbridgeElektron() {
    const uint16_t ePid = servedElektronPid();
    CHECK(classCompliantServes(bento()));
    UsbDeviceInfo u = bento();
    u.has_audio_streaming = false;   // audio control (or MIDI) only
    CHECK(!classCompliantServes(u));
    UsbDeviceInfo e;
    e.vid = kElektronVid;
    e.pid = ePid;
    e.has_audio_class = true;
    e.has_audio_streaming = true;    // even if it showed a streaming interface: Overbridge serves it
    CHECK(!classCompliantServes(e));
    e.pid = 0x0bff;                  // an Elektron PID the Overbridge table does not have (a class-compliant mode)
    CHECK(classCompliantServes(e));

    // Task 13: the Maschine+'s own audio interface is class compliant, and never taken.
    UsbDeviceInfo mp = bento();
    mp.vid = 0x17cc;
    mp.pid = 0x1820;
    mp.product = "Maschine Plus";
    CHECK(!classCompliantServes(mp));

    const DeviceMatcher m = classCompliantMatcher("/nonexistent");
    CHECK(m.kind == "class-compliant");
    CHECK(m.matches && m.matches(bento()));
    e.pid = ePid;
    CHECK(m.matches && !m.matches(e));
    CHECK(m.make != nullptr);
    std::vector<DeviceMatcher> all{m};
    CHECK(findMatcher(all, bento(), "class-compliant") != nullptr);
    CHECK(findMatcher(all, bento(), "overbridge") == nullptr);
    CHECK(!m.matches(mp) && findMatcher(all, mp, "class-compliant") == nullptr);
    printf("matcherRefusesOverbridgeElektron: Elektron %04x refused, bento taken\n", unsigned(ePid));
}

// An ALSA configuration of our own: null PCMs, and file PCMs (over null) that read capture from in.raw and write
// playback to out.raw.
static std::string writeAsoundrc(const TempDir& dir) {
    const std::string path = dir.file("asoundrc");
    writeFile(path,
              "pcm.bridge_null_capture { type null }\n"
              "pcm.bridge_null_playback { type null }\n"
              "pcm.bridge_file_capture {\n"
              "    type file\n"
              "    slave { pcm { type null } }\n"
              "    file \"" + dir.file("capture-copy.raw") + "\"\n"
              "    infile \"" + dir.file("in.raw") + "\"\n"
              "    format \"raw\"\n"
              "}\n"
              "pcm.bridge_file_playback {\n"
              "    type file\n"
              "    slave { pcm { type null } }\n"
              "    file \"" + dir.file("out.raw") + "\"\n"
              "    format \"raw\"\n"
              "}\n");
    return path;
}

static std::unique_ptr<AlsaLibPcm> libPcm(const std::string& config, const char* capture, const char* playback) {
    const std::string c = capture, p = playback;
    return std::make_unique<AlsaLibPcm>(
        [c, p](AlsaLibPcm::Names& n, std::string&) {
            n.capture = c;
            n.playback = p;
            return true;
        },
        config);
}

static void opensNullPcmAndDeliversTimestamps() {
    CHECK(AlsaLibPcm::classify(-ENODEV) == AlsaPcm::Status::Gone);
    CHECK(AlsaLibPcm::classify(-EBADFD) == AlsaPcm::Status::Gone);
    CHECK(AlsaLibPcm::classify(-EPIPE) == AlsaPcm::Status::Xrun);
    CHECK(AlsaLibPcm::classify(-ESTRPIPE) == AlsaPcm::Status::Suspended);
    CHECK(AlsaLibPcm::classify(-EAGAIN) == AlsaPcm::Status::Again);
    CHECK(AlsaLibPcm::classify(-EIO) == AlsaPcm::Status::Failed);
    CHECK(AlsaLibPcm::classify(0) == AlsaPcm::Status::Ok);

    // The time of a read (R50): the device's timestamp moved by the frames read beyond or short of it.
    bool hw = false;
    CHECK(AlsaLibPcm::readTime(100.0, 48, 48, 48000, 100.0005, hw) == 100.0 && hw);
    CHECK(std::fabs(AlsaLibPcm::readTime(100.0, 96, 48, 48000, 100.01, hw) - 99.999) < 1e-9 && hw);   // 48 left
    CHECK(AlsaLibPcm::readTime(100.0, 0, 48, 48000, 100.0002, hw) == 100.0002 && hw);   // never after the read
    CHECK(AlsaLibPcm::readTime(0.0, 48, 48, 48000, 100.0, hw) == 100.0 && !hw);          // no timestamp
    CHECK(AlsaLibPcm::readTime(1.7e9, 48, 48, 48000, 100.0, hw) == 100.0 && !hw);        // CLOCK_REALTIME
    CHECK(AlsaLibPcm::readTime(98.5, 48, 48, 48000, 100.0, hw) == 100.0 && !hw);         // stale

    TempDir dir;
    const std::string rc = writeAsoundrc(dir);
    AlsaPcm::Request req = alsaRequest(Profile::Low);
    req.capture_channels = 6;
    req.playback_channels = 2;
    req.formats = {SampleFormat::S24_3LE};
    std::vector<std::string> lines;
    AlsaBackend::Hooks h;
    h.log = [&](const char* s) { lines.push_back(s); };
    h.manual = true;
    std::unique_ptr<AlsaBackend> b =
        makeAlsaBackend(bento(), req, libPcm(rc, "bridge_null_capture", "bridge_null_playback"), h);
    CHECK(b != nullptr);
    if (!b) { for (auto& l : lines) printf("  %s\n", l.c_str()); return; }
    const DeviceDescription d = b->describe();
    const AlsaPcm::Setup s = b->setup();
    CHECK(d.rate == 48000.0);                           // 48 kHz preferred when offered (R48)
    CHECK(d.transfer_frames == 48);                     // 1 ms
    CHECK(s.capture.channels == 6 && s.playback.channels == 2);
    CHECK(s.capture.format == SampleFormat::S24_3LE && s.playback.format == SampleFormat::S24_3LE);
    CHECK(s.buffer_frames == 4 * 48);
    CHECK(d.name == "bento" && d.serial == "BENTO0001");
    CHECK(d.sources.size() == 3 && d.destinations.size() == 1);
    if (d.sources.size() == 3 && d.destinations.size() == 1) {
        CHECK(strcmp(d.sources[0].name, "Input 1-2") == 0 && d.sources[0].channels == 2);
        CHECK(strcmp(d.sources[2].name, "Input 5-6") == 0);
        CHECK(strcmp(d.destinations[0].name, "Output 1-2") == 0 && d.destinations[0].channels == 2);
    }

    // Manual mode: every read gives at most one period, with a time on CLOCK_MONOTONIC that never goes back.
    int calls = 0, frames = 0, tooBig = 0, backwards = 0, offClock = 0, playbacks = 0;
    double last = 0;
    Backend::Callbacks cb;
    cb.captured = [&](const float*, int count, double now) {
        ++calls;
        frames += count;
        tooBig += count > 48 || count <= 0;
        backwards += now < last;
        offClock += std::fabs(now - mono()) > 1.0;
        last = now;
    };
    cb.wantPlayback = [&](float* out, int count, double) {
        ++playbacks;
        for (int i = 0; i < count * 2; ++i) out[i] = 0.0f;
        return count;
    };
    std::string why;
    CHECK(b->start(cb, why));
    for (int i = 0; i < 20; ++i) b->poll();
    CHECK(b->attempts() == 1 && b->streaming());
    CHECK(calls > 0 && tooBig == 0 && backwards == 0 && offClock == 0);
    CHECK(playbacks == calls);
    CHECK(b->hwTimestamps() + b->fallbackTimestamps() == uint64_t(calls));
    b->stop();
    printf("opensNullPcmAndDeliversTimestamps: %d reads, %d frames; timestamps: %llu from snd_pcm_htimestamp, %llu "
           "from clock_gettime; linked %s\n",
           calls, frames, (unsigned long long)b->hwTimestamps(), (unsigned long long)b->fallbackTimestamps(),
           s.linked ? "yes" : "no");

    // The real thread on null PCMs: it runs, and stop() returns at once.
    AlsaBackend::Hooks th;
    th.log = [](const char*) {};
    std::unique_ptr<AlsaBackend> t =
        makeAlsaBackend(bento(), req, libPcm(rc, "bridge_null_capture", "bridge_null_playback"), th);
    CHECK(t != nullptr);
    if (!t) return;
    std::atomic<int> tcalls{0};
    Backend::Callbacks tcb;
    tcb.captured = [&](const float*, int, double) { tcalls++; };
    CHECK(t->start(tcb, why));
    for (int i = 0; i < 200 && tcalls.load() < 10; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const auto t0 = std::chrono::steady_clock::now();
    t->stop();
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    CHECK(tcalls.load() >= 10);
    CHECK(took < 0.5);
    const int after = tcalls.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(tcalls.load() == after);   // nothing after stop()
    printf("opensNullPcmAndDeliversTimestamps (thread): %d reads, stopped in %.1f ms\n", after, took * 1e3);

    // No such PCM: refused with a reason, no back end. alsa-lib's own message ("Unknown PCM") goes to bridged's log,
    // not to stderr.
    lines.clear();
    TempDir logDir;
    std::string logged;
    {
        Log::Options lo;
        lo.dir = logDir.path;
        lo.tag = "alsa_test";
        Log log(lo);
        Log::setGlobal(&log);
        std::unique_ptr<AlsaBackend> none = makeAlsaBackend(bento(), req, libPcm(rc, "bridge_no_such_pcm", ""), h);
        log.flush();
        Log::setGlobal(nullptr);
        CHECK(none == nullptr);
        logged = readFile(log.currentPath());
    }
    CHECK(!lines.empty());
    CHECK(logged.find("Unknown PCM bridge_no_such_pcm") != std::string::npos);
    if (!lines.empty()) printf("opensNullPcmAndDeliversTimestamps (no PCM): %s\n", lines[0].c_str());
    printf("opensNullPcmAndDeliversTimestamps (no PCM): alsa-lib said in the log: %s",
           logged.empty() ? "(nothing)\n" : logged.substr(logged.find(']') + 2).c_str());
}

// Known samples through alsa-lib's file plug-in, both ways, in the bento's format and in S16_LE.
static void filePcmCarriesSamples() {
    for (const SampleFormat fmt : {SampleFormat::S24_3LE, SampleFormat::S16_LE}) {
        TempDir dir;
        const std::string rc = writeAsoundrc(dir);
        const int bytes = sampleBytes(fmt), bits = 8 * bytes;
        const int inCh = 6, outCh = 2, total = 480;
        // in.raw: sample k = (k * 7919) mod 2^bits, as signed.
        std::string in(size_t(total * inCh * bytes), '\0');
        std::vector<float> expect(size_t(total * inCh));
        for (int k = 0; k < total * inCh; ++k) {
            const uint32_t raw = uint32_t(k * 7919) & ((1u << bits) - 1);
            for (int j = 0; j < bytes; ++j) in[size_t(k * bytes + j)] = char(raw >> (8 * j));
            const int32_t v = int32_t(raw << (32 - bits)) >> (32 - bits);
            expect[size_t(k)] = float(v) / float(1u << (bits - 1));
        }
        writeFile(dir.file("in.raw"), in);

        AlsaPcm::Request req = alsaRequest(Profile::Low);
        req.capture_channels = inCh;
        req.playback_channels = outCh;
        req.formats = {fmt};
        std::vector<std::string> lines;
        AlsaBackend::Hooks h;
        h.log = [&](const char* s) { lines.push_back(s); };
        h.manual = true;
        // alsa-lib's messages go to the log; its debug messages (the file plug-in has some on every read, e.g.
        // "invalid frames 0") must not: they are off by default, and stay off.
        TempDir logDir;
        Log::Options lo;
        lo.dir = logDir.path;
        lo.tag = "alsa_test";
        Log log(lo);
        Log::setGlobal(&log);
        std::unique_ptr<AlsaBackend> b =
            makeAlsaBackend(bento(), req, libPcm(rc, "bridge_file_capture", "bridge_file_playback"), h);
        CHECK(b != nullptr);
        if (!b) { Log::setGlobal(nullptr); for (auto& l : lines) printf("  %s\n", l.c_str()); continue; }
        CHECK(b->setup().capture.format == fmt && b->setup().playback.format == fmt);
        const int period = b->setup().period_frames;

        std::vector<float> got;
        int sent = 0;
        Backend::Callbacks cb;
        cb.captured = [&](const float* f, int count, double) { got.insert(got.end(), f, f + count * inCh); };
        // Playback: frame i carries (i * 2 + ch + 1) steps of the format, a value every format holds exactly.
        cb.wantPlayback = [&](float* out, int count, double) {
            for (int i = 0; i < count; ++i)
                for (int ch = 0; ch < outCh; ++ch)
                    out[i * outCh + ch] = float((sent + i) * 2 + ch + 1) / float(1u << (bits - 1));
            sent += count;
            return count;
        };
        std::string why;
        CHECK(b->start(cb, why));
        for (int i = 0; i < 40 && got.size() < expect.size(); ++i) b->poll();
        b->stop();   // closes: the file plug-in writes out.raw
        log.flush();
        Log::setGlobal(nullptr);
        const std::string logged = log.currentPath().empty() ? std::string() : readFile(log.currentPath());
        CHECK(logged.find("ALSA lib") == std::string::npos);
        if (logged.find("ALSA lib") != std::string::npos) printf("  log: %.200s\n", logged.c_str());

        // alsa-lib's file plug-in keeps delivering (the null slave's) frames after in.raw ends, so a read or two may
        // go beyond it: the first `total` frames are in.raw's, exactly.
        CHECK(got.size() >= expect.size());
        CHECK(got.size() >= expect.size() && std::equal(expect.begin(), expect.end(), got.begin()));
        CHECK(sent * inCh == int(got.size()));   // playback follows capture frame for frame
        // out.raw: the prefill (silence: the buffer less one period), then every frame wantPlayback gave.
        const std::string out = readFile(dir.file("out.raw"));
        CHECK(b->setup().buffer_frames == 4 * period);
        const size_t prefill = size_t((b->setup().buffer_frames - period) * outCh * bytes);
        CHECK(out.size() == prefill + size_t(sent * outCh * bytes));
        bool silent = out.size() >= prefill, match = out.size() == prefill + size_t(sent * outCh * bytes);
        for (size_t i = 0; silent && i < prefill; ++i) silent = out[i] == 0;
        for (int k = 0; match && k < sent * outCh; ++k) {
            uint32_t raw = 0;
            for (int j = 0; j < bytes; ++j) raw |= uint32_t(uint8_t(out[prefill + size_t(k * bytes + j)])) << (8 * j);
            match = raw == uint32_t(k + 1);
        }
        CHECK(silent);
        CHECK(match);
        printf("filePcmCarriesSamples (%s): %zu samples in (in.raw has %zu), %d frames out (%zu bytes), period %d, "
               "timestamps %llu from snd_pcm_htimestamp, %llu from clock_gettime\n",
               sampleFormatName(fmt), got.size(), expect.size(), sent, out.size(), period,
               (unsigned long long)b->hwTimestamps(), (unsigned long long)b->fallbackTimestamps());
    }
}

static void enodevReportsDisconnect() {
    Harness h;
    const DeviceDescription desc = h.backend->describe();
    TempDir dir;
    SegmentLayout layout;
    layout.rate = 48000;
    layout.device_name = desc.name;
    layout.serial = "BENTO0001";
    layout.sources = desc.sources;
    layout.destinations = desc.destinations;
    layout.ring_frames = 48000;
    std::string why;
    std::unique_ptr<Segment> seg = Segment::create(layout, why, dir.path);
    CHECK(seg != nullptr);
    if (!seg) { printf("segment: %s\n", why.c_str()); return; }
    std::vector<int> all;
    for (size_t i = 0; i < desc.sources.size(); ++i) all.push_back(int(i));
    DeviceEngine engine(*h.backend, *seg, 128 + 48, all);

    CHECK(engine.start(why));
    h.backend->poll();
    CHECK(h.backend->attempts() == 1 && h.backend->streaming());
    CHECK(h.pcm->starts == 1);
    CHECK(h.count("streaming") == 1);
    h.pcm->ready = 3;
    h.t = 0.5;
    h.backend->poll();
    // DeviceEngine (Part 1) gives no wantPlayback: playback is not opened, so nothing is written.
    CHECK(h.pcm->reads == 3 && h.pcm->writes == 0 && !h.pcm->lastRequest.playback);
    CHECK(seg->header().state.load() != 3);

    // The device leaves (its PCM answers -ENODEV / -EBADFD, as a closed one does): not connected, once.
    h.pcm->unplugged = true;
    h.t = 1.0;
    h.backend->poll();
    CHECK(!h.backend->streaming());
    CHECK(seg->header().state.load() == 3);
    CHECK(h.count("device gone") == 1);
    CHECK(h.pcm->closes == 1);

    // Retries after 1, 2, 4, 8, 16, then every 30 s, never sooner; the same failure logs nothing more.
    const double due[] = {2.0, 4.0, 8.0, 16.0, 32.0, 62.0, 92.0};
    int attempts = 1;
    for (double at : due) {
        h.t = at - 0.01;
        h.backend->poll();
        CHECK(h.backend->attempts() == attempts);
        h.t = at;
        h.backend->poll();
        CHECK(h.backend->attempts() == ++attempts);
    }
    CHECK(h.count("device gone") == 1);
    CHECK(h.lines.size() == 2);
    CHECK(seg->header().state.load() == 3);

    // Back: the next attempt streams, logs once, and the first read takes "not connected" away.
    h.pcm->unplugged = false;
    h.t = 122.0;
    h.backend->poll();
    CHECK(h.backend->streaming());
    CHECK(h.count("streaming") == 2);
    h.pcm->ready = 1;
    h.t = 122.25;
    h.backend->poll();
    CHECK(seg->header().state.load() != 3);

    // A stream that ran 10 s or more: the next failure is retried after 1 s again.
    h.t = 132.5;
    h.pcm->unplugged = true;
    h.backend->poll();
    CHECK(!h.backend->streaming());
    CHECK(h.count("device gone") == 2);
    CHECK(h.backend->nextAttemptAt() == 133.5);
    engine.stop();
    CHECK(h.pcm->closes == 2);

    // connection() itself: down once per episode, up once per recovery.
    Harness g;
    int down = 0, up = 0;
    Backend::Callbacks cb;
    cb.connection = [&](bool c) { (c ? up : down)++; };
    CHECK(g.backend->start(cb, why));
    g.backend->poll();
    g.pcm->readResults = {AlsaPcm::Status::Gone};
    g.backend->poll();
    CHECK(down == 1 && up == 0);
    g.t = 0.99;
    g.backend->poll();
    CHECK(g.backend->attempts() == 1);
    g.t = 1.0;
    g.backend->poll();             // the fake's open works again: the stream is back
    CHECK(down == 1 && up == 1);
    g.backend->stop();
    g.backend->stop();
    printf("enodevReportsDisconnect: %zu log lines, first: %s\n", h.lines.size(),
           h.lines.size() > 1 ? h.lines[1].c_str() : "-");
}

static void xrunRecoversWithoutDisconnect() {
    Harness h;
    int down = 0, up = 0, captured = 0;
    Backend::Callbacks cb;
    cb.connection = [&](bool c) { (c ? up : down)++; };
    cb.captured = [&](const float*, int, double) { ++captured; };
    cb.wantPlayback = [](float*, int, double) { return 0; };   // playback open: its underrun is tested below
    std::string why;
    CHECK(h.backend->start(cb, why));
    h.backend->poll();
    CHECK(h.backend->streaming() && h.pcm->lastRequest.playback);
    h.pcm->ready = 2;
    h.backend->poll();
    CHECK(captured == 2);

    // Capture overrun: recovered in place, one line, no disconnect, the stream goes on.
    h.t = 1.0;
    h.pcm->readResults = {AlsaPcm::Status::Xrun};
    h.backend->poll();
    CHECK(h.pcm->recovers == 1 && h.pcm->lastPrefill == 3 * 48);   // the buffer (4 periods) less one
    CHECK(h.backend->xruns() == 1);
    CHECK(h.backend->streaming());
    CHECK(down == 0);
    CHECK(h.count("xrun") == 1);
    h.pcm->ready = 2;
    h.backend->poll();
    CHECK(captured == 4);

    // Another one 2 s later: the same episode, no new line. A playback underrun (from write) counts the same.
    h.t = 3.0;
    h.pcm->ready = 1;
    h.pcm->writeResults = {AlsaPcm::Status::Xrun};
    h.backend->poll();
    CHECK(h.pcm->recovers == 2 && h.backend->xruns() == 2);
    CHECK(h.count("xrun") == 1);

    // A suspend 20 s later: a new episode, one more line; wait() reporting it counts too.
    h.t = 23.0;
    h.pcm->waitResults = {AlsaPcm::Status::Suspended};
    h.backend->poll();
    CHECK(h.pcm->recovers == 3 && h.backend->xruns() == 3);
    CHECK(h.count("xrun") == 2);
    CHECK(down == 0 && h.backend->streaming() && h.pcm->closes == 0);

    // Recovery that finds the device gone: then it is a disconnect.
    h.t = 40.0;
    h.pcm->readResults = {AlsaPcm::Status::Xrun};
    h.pcm->recoverResults = {AlsaPcm::Status::Gone};
    h.backend->poll();
    CHECK(!h.backend->streaming());
    CHECK(down == 1);
    CHECK(h.count("device gone") == 1);
    h.backend->stop();
    printf("xrunRecoversWithoutDisconnect: %llu xruns, %d log lines\n", (unsigned long long)h.backend->xruns(),
           int(h.lines.size()));
}

static void stalledCaptureRestartsStream() {
    Harness h;
    int down = 0;
    Backend::Callbacks cb;
    cb.connection = [&](bool c) { down += !c; };
    std::string why;
    CHECK(h.backend->start(cb, why));
    h.backend->poll();
    h.pcm->ready = 1;
    h.backend->poll();
    // No data from here on: nothing happens before 2 s, then the stream is closed and tried again.
    for (int i = 1; i <= 199; ++i) {
        h.t = 0.01 * i;
        h.backend->poll();
    }
    CHECK(h.backend->streaming() && down == 0);
    h.t = 2.01;
    h.backend->poll();
    CHECK(!h.backend->streaming() && down == 1);
    CHECK(h.count("no capture data") == 1);
    CHECK(h.pcm->closes == 1);
    h.backend->stop();

    // wait() says capture is ready, but read() keeps giving nothing: the same rule (and no busy loop).
    Harness r;
    down = 0;
    CHECK(r.backend->start(cb, why));
    r.backend->poll();
    r.pcm->ready = 1;
    r.backend->poll();
    r.pcm->readResults.assign(1000, AlsaPcm::Status::Again);   // the fake's wait() is Ok while these last
    for (int i = 1; i <= 199; ++i) {
        r.t = 0.01 * i;
        r.backend->poll();
    }
    CHECK(r.backend->streaming() && down == 0);
    r.t = 2.01;
    r.backend->poll();
    CHECK(!r.backend->streaming() && down == 1);
    CHECK(r.count("no capture data") == 1);
    r.backend->stop();

    // A later open granting something else than the first (the probe) is refused.
    Harness c;
    c.pcm->grant.rate = 44100;
    CHECK(c.backend->start({}, why));
    c.backend->poll();
    CHECK(!c.backend->streaming());
    CHECK(c.count("changed") == 1);
    c.backend->stop();
    printf("stalledCaptureRestartsStream: %s\n", h.lines.empty() ? "-" : h.lines.back().c_str());
}

// Review F1: an unused playback must not be able to stop capture, and a used one has the buffer less one period of
// margin (a playback underrun stops linked capture too).
static void unusedPlaybackIsNotOpened() {
    // Fake PCM: no wantPlayback (DeviceEngine in Part 1) opens capture only; a playback underrun cannot happen.
    Harness h;
    std::string why;
    int captured = 0, down = 0;
    Backend::Callbacks cb;
    cb.captured = [&](const float*, int, double) { ++captured; };
    cb.connection = [&](bool c) { down += !c; };
    CHECK(h.backend->start(cb, why));
    h.backend->poll();
    CHECK(h.backend->streaming() && !h.pcm->lastRequest.playback);
    CHECK(h.count("playback not opened") == 1);
    h.pcm->writeResults = {AlsaPcm::Status::Xrun};   // would stop capture, if playback were written
    h.pcm->ready = 4;
    h.backend->poll();
    CHECK(captured == 4 && h.pcm->writes == 0 && h.pcm->recovers == 0 && h.backend->xruns() == 0 && down == 0);
    CHECK(h.backend->describe().destinations.size() == 1);   // still described (the probe saw it)
    h.backend->stop();

    // With wantPlayback: playback is opened and prefilled to the buffer less one period (3 of 4).
    Harness p;
    cb.wantPlayback = [](float*, int, double) { return 0; };
    CHECK(p.backend->start(cb, why));
    p.backend->poll();
    CHECK(p.backend->streaming() && p.pcm->lastRequest.playback);
    CHECK(p.pcm->lastPrefill == 192 - 48);
    CHECK(AlsaBackend::prefillFrames(bentoSetup()) == 144);
    p.pcm->ready = 2;
    p.backend->poll();
    CHECK(p.pcm->writes == 2);
    p.backend->stop();

    // alsa-lib, file PCMs: without wantPlayback the playback PCM is never opened (out.raw is never written).
    TempDir dir;
    const std::string rc = writeAsoundrc(dir);
    writeFile(dir.file("in.raw"), std::string(size_t(480 * 6 * 3), '\x11'));
    AlsaPcm::Request req = alsaRequest(Profile::Low);
    req.capture_channels = 6;
    req.playback_channels = 2;
    req.formats = {SampleFormat::S24_3LE};
    AlsaBackend::Hooks hk;
    std::vector<std::string> lines;
    hk.log = [&](const char* s) { lines.push_back(s); };
    hk.manual = true;
    std::unique_ptr<AlsaBackend> b =
        makeAlsaBackend(bento(), req, libPcm(rc, "bridge_file_capture", "bridge_file_playback"), hk);
    CHECK(b != nullptr);
    if (!b) return;
    // The probe opened (and closed) playback once; out.raw from that is empty. Start afresh without it.
    remove(dir.file("out.raw").c_str());
    int frames = 0;
    Backend::Callbacks fc;
    fc.captured = [&](const float*, int count, double) { frames += count; };
    CHECK(b->start(fc, why));
    for (int i = 0; i < 20; ++i) b->poll();
    b->stop();
    struct stat st{};
    const bool outWritten = stat(dir.file("out.raw").c_str(), &st) == 0 && st.st_size > 0;
    CHECK(frames > 0 && !outWritten);
    printf("unusedPlaybackIsNotOpened: capture only %d frames, out.raw %s; with wantPlayback prefill %d frames\n",
           frames, outWritten ? "WRITTEN" : "not written", p.pcm->lastPrefill);
}

// Review F5: alsa-lib's recover() on real (null) PCMs: drop, prepare, prefill and start again; and resume.
static void libPcmRecovers() {
    TempDir dir;
    const std::string rc = writeAsoundrc(dir);
    std::unique_ptr<AlsaLibPcm> pcm = libPcm(rc, "bridge_null_capture", "bridge_null_playback");
    AlsaPcm::Request req = alsaRequest(Profile::Low);
    req.capture_channels = 2;
    req.playback_channels = 2;
    req.formats = {SampleFormat::S16_LE};
    AlsaPcm::Setup s;
    std::string why;
    CHECK(pcm->open(req, s, why) == AlsaPcm::Status::Ok);
    const int prefill = AlsaBackend::prefillFrames(s);
    CHECK(pcm->start(prefill) == AlsaPcm::Status::Ok);
    std::vector<uint8_t> buf(size_t(s.period_frames) * 2 * 2);
    std::vector<uint8_t> out(buf.size(), 0);
    auto readsAndWrites = [&]() {
        int got = 0, written = 0;
        double now = 0;
        bool hw = false;
        AlsaPcm::Status st = pcm->wait(100);
        if (st != AlsaPcm::Status::Ok) return false;
        st = pcm->read(buf.data(), s.period_frames, got, now, hw);
        if (st != AlsaPcm::Status::Ok || got <= 0) return false;
        return pcm->write(out.data(), got, written) == AlsaPcm::Status::Ok;
    };
    CHECK(readsAndWrites());
    CHECK(pcm->recover(AlsaPcm::Status::Xrun, prefill) == AlsaPcm::Status::Ok);
    CHECK(readsAndWrites());
    CHECK(pcm->recover(AlsaPcm::Status::Suspended, prefill) == AlsaPcm::Status::Ok);
    CHECK(readsAndWrites());
    // A closed object: not usable, and recover() does not reopen it.
    pcm->close();
    CHECK(pcm->recover(AlsaPcm::Status::Xrun, prefill) == AlsaPcm::Status::Failed);
    printf("libPcmRecovers: xrun and suspend recovered on null PCMs (period %d, prefill %d, linked %s)\n",
           s.period_frames, prefill, s.linked ? "yes" : "no");
}

static void describesPairsAndRates() {
    AlsaPcm::Setup s = bentoSetup();
    s.capture.channels = 7;
    s.playback.channels = 0;
    UsbDeviceInfo u = bento();
    u.product = "";
    const DeviceDescription d = alsaDescribe(u, s);
    CHECK(d.name == "USB audio 368e:000e");
    CHECK(d.sources.size() == 4 && d.destinations.empty());
    if (d.sources.size() == 4) {
        CHECK(strcmp(d.sources[3].name, "Input 7") == 0 && d.sources[3].channels == 1);
        CHECK(d.sources[0].needs_trig == 0);
    }
    const AlsaPcm::Request low = alsaRequest(Profile::Low), safe = alsaRequest(Profile::Safe);
    CHECK(low.period_us == 1000 && safe.period_us == 2000 && low.periods == safe.periods);
    CHECK(low.formats.size() == 4 && low.playback);

    // The rate (R48): 48 kHz when offered, else the highest offered up to 96 kHz; reported with the period.
    auto offers = [](std::vector<unsigned> rates) {
        return [rates](unsigned r) { return std::find(rates.begin(), rates.end(), r) != rates.end(); };
    };
    CHECK(chooseAlsaRate(offers({44100, 48000, 96000, 192000})) == 48000);
    CHECK(chooseAlsaRate(offers({44100, 96000, 192000})) == 96000);
    CHECK(chooseAlsaRate(offers({44100, 88200})) == 88200);
    CHECK(chooseAlsaRate(offers({32000, 44100})) == 44100);
    CHECK(chooseAlsaRate(offers({8000})) == 8000);
    CHECK(chooseAlsaRate(offers({176400, 192000})) == 0);
    CHECK(chooseAlsaRate(offers({})) == 0);
    s.rate = 44100;
    s.period_frames = 44;
    const DeviceDescription r = alsaDescribe(u, s);
    CHECK(r.rate == 44100.0 && r.transfer_frames == 44);
    printf("describesPairsAndRates: ok\n");
}

int main() {
    sampleFormatConversions();
    describesPairsAndRates();
    sysfsMapsCardToUsbDevice();
    matcherRefusesOverbridgeElektron();
    opensNullPcmAndDeliversTimestamps();
    filePcmCarriesSamples();
    enodevReportsDisconnect();
    xrunRecoversWithoutDisconnect();
    stalledCaptureRestartsStream();
    unusedPlaybackIsNotOpened();
    libPcmRecovers();
    printf("alsa_test: %d failed\n", checkFailures);
    return checkExit();
}
