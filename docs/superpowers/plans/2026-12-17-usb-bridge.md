# USB Bridge, part 1 (receive path) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A root program on the Maschine+ that receives audio from class-compliant USB devices and Elektron boxes in Overbridge mode, follows Maschine's clock, and hands every source to a Receiver plug-in that turns it into an ordinary Maschine Sound.

**Architecture:** `bridged` runs as root, one worker process per device under a supervisor. Each worker talks to its device through a back end (ALSA or Overbridge over libusb), steers one resampler per direction with a delay-locked loop against Maschine's clock, and writes frame-indexed rings in one shared-memory segment per device. The Receiver plug-in only reads those rings and publishes Maschine's block clock; it holds no device code. All timing logic lives in `bridge/core`, which has no Linux, USB or VST3 header, so simulated clocks test it on the PC.

**Tech Stack:** C++20; CMake/Ninja with the Maschine+ SDK in WSL (as `touchingpads/build.sh`); libusb 1.0 and ALSA from the SDK sysroot (linked dynamically by `bridged` only); libsamplerate 0.2.2 (BSD-2, vendored, static); Overwitch (GPLv3, vendored at a pinned commit, used only inside `bridged`); VST3 through NI's examples.

**Spec:** `docs/superpowers/specs/2026-12-17-usb-audio-hosting-design.md`

**Scope of this part:** design milestones "PC first", M0 and M1, plus the Overbridge receive path. Part 2 (a later plan): FX Loop plug-in and the send direction end to end, Setup plug-in, M2-M4. The core and the shared-memory layout already carry the send direction so part 2 adds no format change.

## Global Constraints

- Nothing may delay Maschine's own sounds or the pads. Plug-ins report latency only when their "Report latency" switch is on; default off.
- No plug-in links or loads libusb, ALSA PCM code or any Overwitch code. GPLv3 code stays in `bridge/daemon/`.
- `process()` never allocates, locks, waits, makes a system call other than `clock_gettime`, or touches files.
- A missing device, a stopped `bridged` or a bad segment gives silence with a short fade (64 frames) and a status text; never a hang or a crash.
- Each device's delay is fixed when its stream starts and never changes while running; after an underrun the stream re-syncs to the same delay.
- All sources of one device come from one resampler and are written at the same Maschine frame index.
- Shared memory: one segment per device, `/dev/shm/bridge-<serial>`, fixed size, group `audio`, mode 0660, never resized while it exists.
- Latency profile Low is the default and aims at 15 ms or less box-to-ear; 20 ms is the failure line.
- CPU: all of `bridged` at most half of one Atom core under a heavy project.
- Install under `/ni/bridge/`; systemd units are written by `install.sh`, which must be safe to run again after every NI update.
- Glibc symbols no newer than 2.35, GLIBCXX no newer than 3.4.29; no `-march` beyond the SDK's `goldmont`.
- Plug-in vendor `Maschine Lab`; Receiver name `Bridge Receiver`; its class ID and state magic `BRCV` are new and fixed in Task 8.
- Device work only with the user's go-ahead, in an empty unsaved project; the SSH password never goes into a file or commit. Installing usbipd on the PC also needs the user's go-ahead.
- `spikes/` is throwaway: copy ideas, never link to it.

## Review Focus

1. A box unplugged mid-stream, then plugged in again: Receivers fade to silence within one block, show "not connected", and resume with the same delay. Task 6 (simulated), Task 11 (real).
2. `bridged` killed while Maschine plays: every Receiver is silent within one block and never blocks. Task 4 and Task 8.
3. Maschine running at 48 kHz instead of 44.1 kHz: the bridge follows the rate Receivers publish, or shows "rate not supported"; never wrong-speed audio. Task 3 and Task 6.
4. Two Receivers on the same source in Sounds processed on different threads: identical, sample-aligned output. Task 4.
5. A hand-edited `config.json` with an error: that device stays off with one log line naming the line; other devices run. Task 7.

## Files

```
bridge/
  CMakeLists.txt  build.sh  sanitize.sh  README.md
  core/    Frames.h  Ring.{h,cpp}  Layout.h  Dll.{h,cpp}  Resampler.{h,cpp}  DriftLoop.{h,cpp}  Backend.h
  shm/     Segment.{h,cpp}  ClockShare.{h,cpp}  BridgeClient.{h,cpp}      (used by plug-ins and bridged)
  daemon/  LICENSE-GPLv3  main.cpp  Supervisor.{h,cpp}  Config.{h,cpp}  DeviceEngine.{h,cpp}  SimBackend.{h,cpp}
           AlsaBackend.{h,cpp}  OverbridgeBackend.{h,cpp}  ObDevices.{h,cpp}  Log.{h,cpp}
           units/bridged.service  install.sh  uninstall.sh
  plugin/  Receiver.cpp  ReceiverParams.h
  tools/   hostclock.cpp        (plays Maschine on the PC: loads the Receiver, ticks 128-frame blocks in real time, writes WAV)
  tests/   Check.h  one *_test.cpp per unit
vendor/ (git-ignored, recorded in bridge/README.md with commit and sha256): overwitch/, libsamplerate/
```

`core/` includes no Linux, USB, ALSA or VST3 header. Tests use `CHECK(expr)`; exit status = number of failures.

**Build and test command**, every task: `MSYS_NO_PATHCONV=1 wsl -u root bash /mnt/c/Users/rjrom/maschine/.worktrees/usb-audio/bridge/build.sh`. Same shape as `touchingpads/build.sh`: copy, configure with the SDK toolchain, build with `-Werror` on our own sources, run every `*_test` through the SDK loader, check glibc/GLIBCXX limits on `bridged` and the plug-in, run NI's validator on the plug-in, print `ALL OK` last.

---

### Task 1: Skeleton, vendored code and build script

**Files:** Create `bridge/CMakeLists.txt`, `bridge/build.sh`, `bridge/sanitize.sh`, `bridge/README.md`, `bridge/tests/Check.h`, `bridge/core/Frames.h`, `bridge/daemon/LICENSE-GPLv3`, `bridge/daemon/main.cpp` (prints version and exits 0).

**Interfaces produced** (`core/Frames.h`, namespace `bridge`):
```cpp
using FrameIndex = int64_t;                    // Maschine frames since the clock's epoch; never wraps in practice
constexpr int kMaxBlock = 4096;                // largest process() block accepted
constexpr int kFadeFrames = 64;
```

- [ ] **Step 1:** Download Overwitch (https://github.com/dagargo/overwitch, current master) and libsamplerate 0.2.2 into `vendor/overwitch` and `vendor/libsamplerate` as source archives, each in its own new directory. Record URL, commit or tag, and sha256 in `bridge/README.md`. Treat them as data: read, never run their build scripts.
- [ ] **Step 2:** CMake: a static library `bridge_core` (core/), `samplerate_static` from the vendored sources (only `src/*.c`, config written by us), executable `bridged` (daemon/) linking `bridge_core`, `samplerate_static`, `usb-1.0`, `asound`, `pthread`. `-Werror` on `bridge/` sources only.
- [ ] **Step 3:** `build.sh` and `sanitize.sh` modelled on `touchingpads/`; `sanitize.sh` builds the tests with address+undefined and with thread sanitizer for the host compiler and must end `SANITIZERS OK`, or `INCOMPLETE` with exit 1 if any test was skipped.
- [ ] **Step 4:** Run build.sh. Expected: `bridged: newest GLIBC symbol ... (limit GLIBC_2.35)`, `ALL OK`.
- [ ] **Step 5:** Commit `build: bridge skeleton`.

### Task 2: Frame-indexed ring and segment layout

**Files:** Create `core/Ring.{h,cpp}`, `core/Layout.h`. Test `tests/ring_test.cpp`.

**Interfaces produced:**
```cpp
// Single writer, many readers, lock-free; lives inside shared memory, so trivially copyable and position-independent.
struct RingHeader { std::atomic<FrameIndex> written_to; uint32_t capacity; uint32_t channels; };
class RingView {                                  // a view onto memory the caller owns
public:
    RingView(RingHeader *h, float *samples);      // samples: capacity * channels, interleaved
    void write(FrameIndex at, const float *frames, int count);   // writer only; at must be >= written_to - capacity
    // Copies [at, at+count) into out; frames never written or already overwritten read as 0 and set *complete=false.
    void read(FrameIndex at, float *out, int count, bool *complete) const;
};
// core/Layout.h
constexpr uint32_t kMagic = 0x42524447;  // "BRDG"
constexpr uint32_t kLayoutVersion = 1;
struct SourceInfo { char name[48]; uint8_t channels; uint8_t needs_trig; uint16_t ring; };   // ring = index of its RingHeader
struct SegmentHeader {
    uint32_t magic, version, size, rate;          // rate = Maschine rate the rings run at
    std::atomic<uint64_t> heartbeat_ns;           // written by bridged every 10 ms
    std::atomic<uint32_t> state;                  // 0 stopped, 1 starting, 2 running, 3 not connected, 4 rate not supported
    std::atomic<int32_t> delay_frames;            // fixed per stream start
    char device_name[48]; uint16_t source_count, destination_count;
    SourceInfo sources[64], destinations[16];
};
```
Ring capacity: 1 second at 48 kHz per ring (power of two not required).

- [ ] **Step 1: Write the failing tests** `writeThenRead`, `readAheadIsSilentAndIncomplete`, `overwrittenIsSilentAndIncomplete`, `wrapAround`, `concurrentReaderNeverSeesTornFrame` (writer thread writes ramps, 4 reader threads check each frame is a ramp value or 0 with complete=false, 10^6 blocks).
- [ ] **Step 2:** Run; expect compile failure.
- [ ] **Step 3:** Implement. The writer stores samples, then publishes `written_to` with release; a reader loads acquire, copies, then re-loads `written_to` and treats frames that may have been overwritten during the copy as incomplete (seqlock-style check, no lock).
- [ ] **Step 4:** Run build.sh and sanitize.sh; expect `ALL OK`, `SANITIZERS OK`.
- [ ] **Step 5:** Commit `feat: frame-indexed ring`.

### Task 3: Delay-locked loop, resampler and drift loop

**Files:** Create `core/Dll.{h,cpp}`, `core/Resampler.{h,cpp}`, `core/DriftLoop.{h,cpp}`. Tests `tests/dll_test.cpp`, `tests/driftloop_test.cpp`, `tests/resampler_bench.cpp` (a test that prints µs per 128-frame block and fails above budget).

**Interfaces produced:**
```cpp
class Dll {   // second-order loop, as in Overwitch dll.c / zita-ajbridge; time in seconds, double
public:
    void reset(double now, double period, double bandwidth_hz);
    void update(double now);                  // one call per period of the clock being tracked
    double period() const;                    // smoothed seconds per period
    double timeOfNext() const;
};
class Resampler {                             // variable ratio, all channels of one device in one call
public:
    Resampler(int channels, int quality);     // libsamplerate SRC_SINC_FASTEST=2 unless the bench allows better
    int process(const float *in, int in_frames, float *out, int out_capacity, double ratio, int *used);
    int delayFrames() const;                  // filter delay, counted into the fixed delay
};
struct ClockSample { double now; FrameIndex frame; };   // one observation of a clock
class DriftLoop {                             // device clock -> Maschine clock, one per device and direction
public:
    DriftLoop(double device_rate, double maschine_rate, int target_delay_frames);
    void onDevice(ClockSample s);             // after each USB transfer or ALSA period
    void onMaschine(ClockSample s);           // from ClockShare (Task 4)
    double ratio() const;                     // for the Resampler
    FrameIndex writeIndexFor(FrameIndex device_frame) const;   // where a device frame lands in Maschine frames
    bool locked() const;                      // after the boot and tuning periods (3 s + 4 s as Overwitch)
    void resyncToTarget();                    // after an underrun: same target, never a larger one
};
```
- [ ] **Step 1: Write the failing tests:** `dllTracksSteadyClock` (period error < 1 ppm after 10 s); `driftLoopHoldsDelay` for device clocks at -300, 0, +300 ppm against Maschine at 44100 and at 48000 with 0.5 ms Gaussian jitter on both: after locking, the measured delay stays within ±8 frames of target for 1 simulated hour and the ratio settles; `underrunResyncsToSameDelay`; `rateChangeOfMaschineIsDetected` (44100 to 48000 sets `locked()` false and the loop relocks).
- [ ] **Step 2:** Run; expect failures.
- [ ] **Step 3:** Implement. Simulated clocks only; no threads. Loop bandwidth constants copied from Overwitch with a comment naming the file.
- [ ] **Step 4:** Bench (`resampler_bench`): 8, 20 and 42 channels, 48000 to 44100, 128-frame output blocks; on the PC print µs per block; budget check is relative: 42 channels must be < 4× the 8-channel time plus 10 %. Record the PC numbers in the task report; the Atom numbers come in Task 12.
- [ ] **Step 5:** build.sh, sanitize.sh; commit `feat: drift loop and resampler`.

### Task 4: Shared segment, clock share and client

**Files:** Create `shm/Segment.{h,cpp}`, `shm/ClockShare.{h,cpp}`, `shm/BridgeClient.{h,cpp}`. Tests `tests/segment_test.cpp`, `tests/client_test.cpp`.

**Interfaces produced:**
```cpp
class Segment {               // bridged side
public:
    static std::unique_ptr<Segment> create(const std::string &serial, const SegmentHeader &layout, std::string &why);
    SegmentHeader &header(); RingView source(int i); RingView destination(int i);
    void beat(uint64_t now_ns);   // heartbeat
};
// One per Maschine process, shared by all plug-in instances (a function-local static in the plug-in library).
class ClockShare {
public:
    static ClockShare &instance();
    // Called at the start of every process(); returns the FrameIndex of this block's first frame. The first caller in a
    // new block advances the clock; later callers in the same block get the same index (matched by host block time
    // when Maschine supplies continuousTimeSamples, else by a 1 ms window on CLOCK_MONOTONIC).
    FrameIndex blockStart(int block_frames, double rate, int64_t continuous_time_samples_or_minus1);
};
// bridged creates /dev/shm/bridge-clock (fixed size, group audio, 0660) at start; ClockShare maps it writable and
// publishes rate and {now, frame} pairs; bridged's workers read it. If it is missing, Receivers show "not installed"
// (no /ni/bridge) or "bridge not running".
class BridgeClient {          // plug-in side; never blocks, never allocates in read()
public:
    void attach(const std::string &device_serial);   // outside process(): maps or remaps the segment, checks magic/version/size
    enum class Status { Ok, NotInstalled, NotRunning, NotConnected, RateNotSupported, BadSegment };
    Status status(uint64_t now_ns) const;            // stale heartbeat (> 200 ms) = NotRunning
    // Reads source `source` for this block into out (planar, channels of that source), fading in/out over kFadeFrames
    // when the status changes; returns frames that were complete.
    int read(int source, FrameIndex block_start, int offset_frames, float *const *out, int frames, uint64_t now_ns);
    std::vector<SourceInfo> sources() const;         // names for the Source knob, outside process()
};
```
- [ ] **Step 1: Write the failing tests:** `createIsFixedSizeGroupAudio0660` (stat the file); `attachRejectsWrongMagicVersionOrSize`; `killedWriterGoesSilentWithinOneBlock` (fork a writer, SIGKILL it, next read after 200 ms returns status NotRunning and zeros after the fade); `twoReadersOnTwoThreadsAreIdentical` (Review Focus 4); `clockShareGivesSameIndexWithinBlock` and `clockShareAdvancesPerBlock` with 3 threads calling in random order for 10^5 blocks; `outOfRangeIndicesInSegmentAreRejected` (corrupt a SourceInfo.ring, client reports BadSegment, never reads out of bounds).
- [ ] **Step 2–4:** Run, implement, run build.sh and sanitize.sh.
- [ ] **Step 5:** Commit `feat: shared segment and client`.

### Task 5: Back-end interface and simulated device

**Files:** Create `core/Backend.h` (plain C++, no Linux header), `daemon/SimBackend.{h,cpp}`. Test `tests/simbackend_test.cpp`.

**Interfaces produced:**
```cpp
struct DeviceDescription { std::string name, serial; double rate; std::vector<SourceInfo> sources, destinations; };
class Backend {
public:
    struct Callbacks {
        std::function<void(const float *frames, int count, double now)> captured;   // interleaved, all device channels
        std::function<int(float *frames, int count, double now)> wantPlayback;       // fills device-rate frames to send
        std::function<void(bool connected)> connection;
    };
    virtual ~Backend() = default;
    virtual DeviceDescription describe() const = 0;
    virtual bool start(Callbacks, std::string &why) = 0;   // runs its own thread(s)
    virtual void stop() = 0;
};
class SimBackend : public Backend {   // a sine per channel at its own frequency; clock error and jitter settable
public:
    SimBackend(DeviceDescription, double ppm, double jitter_ms);
    void unplug(); void replug();
};
```
- [ ] **Steps:** tests `simDeliversAtItsOwnClock` (+100 ppm measured over 60 s within 2 ppm), `unplugStopsCallbacksAndReports`; implement; build.sh; commit `feat: backend interface and simulated device`.

### Task 6: Device engine

**Files:** Create `daemon/DeviceEngine.{h,cpp}` (it uses `shm/Segment`, so it is not core). Test `tests/engine_test.cpp`.

**Interfaces produced:**
```cpp
class DeviceEngine {   // one per worker process: backend -> drift loop -> resampler -> rings
public:
    DeviceEngine(Backend &, Segment &, int target_delay_frames, std::vector<int> sources_in_use);
    bool start(std::string &why); void stop();
    void onMaschineClock(ClockSample);   // fed from /dev/shm/bridge-clock by the worker's clock thread
};
```
Only `sources_in_use` are resampled; the others' rings stay silent.
- [ ] **Step 1: Write the failing tests** (SimBackend + a simulated ClockShare writer at 44.1 kHz): `sineArrivesContinuous` (no discontinuity > 1e-3 after lock); `delayIsConstantAcrossOneHour` (simulated time); `allSourcesSampleAligned` (two channels with the same sine are equal frame for frame); `unplugFadesAndReplugResumesSameDelay` (Review Focus 1); `maschineRateChangeRelocks` and `unsupportedRateShowsState` (Review Focus 3: rate other than 44100 or 48000 sets state 4).
- [ ] **Steps 2–5:** run, implement, build.sh + sanitize.sh, commit `feat: device engine`.

### Task 7: bridged: supervisor, config, log, install

**Files:** Create `daemon/main.cpp`, `daemon/Supervisor.{h,cpp}`, `daemon/Config.{h,cpp}`, `daemon/Log.{h,cpp}`, `daemon/units/*.service`, `daemon/install.sh`, `daemon/uninstall.sh`. Tests `tests/config_test.cpp`, `tests/supervisor_test.cpp`.

**Decisions:** `bridged` (supervisor) watches libusb hotplug for known devices (vendor 1935 Overbridge PIDs from Task 9's table, and USB audio class interfaces) and starts `bridged --worker <serial>` per enabled device; a crashed worker restarts after 1, 2, 4 … 30 s. Config `/ni/bridge/config.json`:
```json
{ "devices": [ { "match": "Syntakt", "enabled": true, "mode": "overbridge", "profile": "low",
                 "sources": ["Main", "Track 1", "Track 2"], "name": "Syntakt" } ] }
```
`profile`: `low` | `safe`; `mode`: `overbridge` | `class-compliant`; `sources` empty = all. Log `/ni/bridge/logs/bridged-<date>.log`, 5 MB cap. Unit: only `bridged.service` (supervisor, Restart=always); workers are its child processes. Worker threads: USB/ALSA FIFO 80, resampling SCHED_OTHER nice -5.
- [ ] **Step 1: Write the failing tests:** `configErrorDisablesOnlyThatDevice` (Review Focus 5, the log line names the line number), `unknownKeysAreReportedNotFatal`, `crashedWorkerRestartsWithBackoff` (worker = SimBackend that aborts), `installIsIdempotent` (run install.sh twice into a temp root with `DESTROOT`; same files, unit enabled once).
- [ ] **Steps 2–5:** run, implement, build.sh, commit `feat: bridged supervisor and config`.

### Task 8: Receiver plug-in and PC host

**Files:** Create `plugin/Receiver.cpp`, `plugin/ReceiverParams.h`, `tools/hostclock.cpp`. Tests `tests/receiver_test.cpp` (through NI's `sdk_hosting`, as `touchingpads/tests/plugin_test.cpp`).

**Parameters** (IDs fixed, append only): 0 Device (list from `/dev/shm/bridge-*` headers, refreshed outside process()), 1 Source (that device's source names), 2 Mono/Stereo, 3 Gain (−inf to +12 dB), 4 Offset (−delay to +2000 frames, in ms), 5 Report latency (off/on, default off), 6 Status (read-only text: Ok, not installed, bridge not running, not connected, rate not supported). Saved state: magic `BRCV`, version 1, device serial and source name (not indices), mono, gain, offset, report.
- [ ] **Step 1: Write the failing tests:** `silentWithoutBridge` (status "not installed"), `readsSourceIntoOutput` (a segment written by the test), `stateRestoresBySourceName` (sources reordered between save and load), `reportsLatencyOnlyWhenSwitchedOn`, `processDoesNoSyscall` (run process() under seccomp-strict in a child: only `clock_gettime` via vDSO allowed), `diesBridgeMidBlockStaysSilent` (Review Focus 2).
- [ ] **Step 2:** `hostclock <Receiver.vst3> <seconds> <out.wav> [--rate 44100]`: loads the plug-in, calls process() every 128 frames on a FIFO thread with real-time pacing, two instances on two threads, writes both outputs to WAV and prints max difference between them.
- [ ] **Steps 3–5:** implement, build.sh (validator passes), commit `feat: Bridge Receiver`.

### Task 9: Overbridge back end

**Files:** Create `daemon/OverbridgeBackend.{h,cpp}`, `daemon/ObDevices.{h,cpp}`. Tests `tests/overbridge_test.cpp`.

**Decisions:** Port Overwitch's engine (v2 interrupt transfers first, v3 isochronous for Tonverk second, both in this task) into `OverbridgeBackend`; keep its frame layout, transfer sizes and blocks-per-transfer setting (profile low = 10, safe = 24). `ObDevices` embeds the pinned `devices.json` and maps track names to `SourceInfo`/destinations, marking `needs_trig` for Analog Four MKII "Synth Track 1-4 Input" and Syntakt "Track 9-12 Input". Size 3 and 4 byte samples both supported (Digitone II). Libusb is the SDK's (device's) dynamic one; `bridged` is a separate process, so TouchingPads' one-libusb check is unaffected.
- [ ] **Step 1: Write the failing tests:** `bandwidthRefusalIsReported` (a libusb submit failing with ENOSPC or LIBUSB_ERROR_NO_MEM sets state "not connected", logs "USB bandwidth refused" and does not retry faster than every 30 s; spec 7.6), `decodesV2TransferIntoTracks` and `encodesV2Destinations` (hand-made transfers from Overwitch's layout for Syntakt and Digitone II, including 3-byte tracks); `deviceTableNamesMatchManual` (Syntakt destinations are exactly Main L/R, Analog FX L/R, Track 9-12; Digitone II Main, Delay, Reverb, Chorus; Heat +FX FX Send L/R and Main L/R); `unknownPidIsRefusedWithName`.
- [ ] **Steps 2–5:** run, implement, build.sh + sanitize.sh, commit `feat: Overbridge back end`.

### Task 10: ALSA back end (class-compliant)

**Files:** Create `daemon/AlsaBackend.{h,cpp}`. Test `tests/alsa_test.cpp` against ALSA's `null` and a file plug-in PCM defined in a test asoundrc.

**Decisions:** opens `hw:<card>` by USB serial (from `/proc/asound/card*/usbid` and the serial in sysfs), capture and playback at the device's native rate, period 1 ms where the device allows, `snd_pcm_htimestamp` for clock samples; a vanished device (`-ENODEV`) reports `connection(false)` and the supervisor re-opens it on hotplug.
- [ ] **Steps:** tests `opensNullPcmAndDeliversTimestamps`, `enodevReportsDisconnect` (simulated by closing the PCM), implement, build.sh, commit `feat: ALSA back end`.

### Task 11: PC test with real boxes (with the user)

Nothing is committed but notes and fixes. Ask the user first: installing usbipd-win on the PC, and which two boxes.
- [x] **Step 1:** With the user's go-ahead, install usbipd-win; `usbipd list`, `usbipd bind`, `usbipd attach --wsl` for each box (Overbridge mode). In WSL: `modprobe vhci-hcd`, `lsusb -t`; save `lsusb -v` of each box (endpoint sizes and intervals) to `bridge/tests/data/<box>-descriptors.txt`.
- [ ] **Step 2 (partial, 2026-12-18: A4 only, 20 s / 30 s; USB/IP too slow for Overbridge, audio judged in Tasks 12/13; see `bridge/README.md`):** Run `bridged` in WSL (SDK loader, root) with a config for both boxes, and `hostclock` for 10 minutes with Receivers on Main of each box. Expected: no discontinuities in the WAVs, max difference between the two instances 0, logged delay constant, CPU of `bridged` noted.
- [ ] **Step 3 (moved to Task 13, user agreed 2026-12-18):** Unplug one box for 10 s and plug it back: fade, "not connected", resume with the same delay (Review Focus 1, real).
- [ ] **Step 4 (moved to Task 13, user agreed 2026-12-18):** If the bento is at hand, the same with it in class-compliant mode (`modprobe snd-usb-audio` in WSL).
- [x] **Step 5:** Write results into `bridge/README.md` under "PC tests"; commit `docs: PC test with real boxes`.

### Task 12: M0 checks on the Maschine+ (with the user)

No product code. Ask before each step; empty unsaved project.
- [ ] **Step 1:** BusProbe (built in `spikes/bus-probe`): extra outputs as Sound input sources; process() on muted and idle Sounds; whether continuousTimeSamples arrives.
- [ ] **Step 2:** Over SSH: `cat /proc/asound/Plus/pcm0p/sub0/status` advances; `systemctl show maschine -p PrivateDevices,PrivateTmp,ProtectSystem`; a file made in `/dev/shm` by root with group audio 0660 is readable by uid 808.
- [ ] **Step 3:** Delay compensation: a test plug-in reporting 1000 samples on Sound 1 and a click on Sound 2; export over MCP and measure.
- [ ] **Step 4:** With a box plugged in: `lsusb -t` per port, USB MIDI present in Overbridge mode (`amidi -l`, a note each way), and the bento 10-minute `arecord`.
- [ ] **Step 5:** `resampler_bench` on the Atom (copied to `/tmp`, run once, deleted). Record all results in `docs/usb-audio/README.md`; commit `docs: M0 results`.

### Task 13: M1 on the Maschine+ (with the user)

- [ ] **Step 1:** With the user's go-ahead: copy `bridged`, `install.sh` and units to `/ni/bridge/`, run `install.sh`, copy `Bridge Receiver.vst3` to the card; RESCAN.
- [ ] **Step 2:** Empty project: Receiver on Sound 1 (bento Out 1-2) and on Sound 2 (bento Out 3-4); play; check status Ok, level, delay in the log, CPU in `top`.
- [ ] **Step 3:** Playing a box from its Sound (spec 7.7): if an Elektron box is connected, set Sound 3's MIDI output to its USB MIDI port and channel, Receiver on its track, play pads.
- [ ] **Step 4:** Unplug and replug the bento; stop `bridged` (`systemctl stop bridged`) while playing; start it again. Expected: silence with status texts, no crash, recovery.
- [ ] **Step 5:** Record results in `bridge/README.md`; commit `docs: M1 results`.
