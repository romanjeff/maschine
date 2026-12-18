// alsa-lib's AlsaPcm (AlsaBackend.h), and the class-compliant DeviceMatcher. bridged and alsa_test link this; the
// plug-ins never do (R53, checked by build.sh).
//
// Opened non-blocking (SND_PCM_NONBLOCK): wait() is snd_pcm_wait with a timeout, so the I/O thread never blocks
// for longer than it asks. sw params: timestamps on (SND_PCM_TSTAMP_ENABLE, type MONOTONIC), avail_min one period,
// start threshold beyond the buffer (start() starts the streams explicitly), stop threshold the buffer (xrun).
// alsa-lib's own error messages during AlsaLibPcm's calls go to Log::global() (stderr if there is none), not straight
// to stderr: snd_lib_error_set_local around each call (thread-local; alsa-lib's debug messages stay off).
#pragma once

#include "daemon/AlsaBackend.h"
#include "daemon/Matcher.h"

#include <functional>
#include <string>
#include <vector>

typedef struct _snd_pcm snd_pcm_t;
typedef struct _snd_config snd_config_t;

namespace bridge {

class AlsaLibPcm : public AlsaPcm {
public:
    struct Names {
        std::string capture, playback;   // PCM names; playback empty: none. bridged: "hw:<card>" both.
    };
    // Called by every open(): the names to open now (the card index can change on a replug). False with `why`:
    // no such device now (open() then returns Gone).
    using Resolve = std::function<bool(Names&, std::string& why)>;

    // config_file: an ALSA configuration file the names are looked up in INSTEAD of the system's (tests: null and
    // file PCMs in a temporary folder). Empty: the system's configuration (alsa.conf, where hw:<card> is defined).
    explicit AlsaLibPcm(Resolve, std::string config_file = "");
    ~AlsaLibPcm() override;

    Status open(const Request&, Setup&, std::string& why) override;
    Status start(int prefill_frames) override;
    Status wait(int timeout_ms) override;
    Status read(uint8_t* data, int frames, int& got, double& now, bool& hw) override;
    Status write(const uint8_t* data, int frames, int& written) override;
    Status recover(Status, int prefill_frames) override;
    void close() override;

    static Status classify(int alsa_error);   // a negative errno from alsa-lib as a Status
    // `now` of a read of n frames (R50). ts: snd_pcm_htimestamp's time (seconds; 0: none), with `avail` frames
    // there then; the last frame read is (n - avail) frames after it, at most `wall` (clock_gettime after the
    // read). A ts more than 1 s from wall (not CLOCK_MONOTONIC, or stale) is not used: then `wall`, hw = false.
    static double readTime(double ts, long avail, long n, double rate, double wall, bool& hw);

private:
    int openPcm(snd_pcm_t** pcm, const std::string& name, bool capture);
    Status prefillAndStart(int prefill_frames);

    Resolve resolve_;
    std::string configFile_;
    snd_config_t* config_ = nullptr;
    snd_pcm_t* cap_ = nullptr;
    snd_pcm_t* play_ = nullptr;
    Setup setup_;
    std::vector<uint8_t> silence_;   // made by open()
};

// kind "class-compliant": devices classCompliantServes() takes (AlsaBackend.h). make() waits up to 5 s for
// snd-usb-audio to create the device's card (a hot-plug is reported before the driver has bound), then opens
// hw:<card>. sysfs_root: "/sys" in bridged.
DeviceMatcher classCompliantMatcher(const std::string& sysfs_root = "/sys");

} // namespace bridge
