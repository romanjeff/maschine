# USB bridge

`bridged` (root program on the Maschine+) and VST3 plug-ins that bring USB audio devices into Maschine as Sounds.

- `core/`: code shared by the daemon and the plug-ins. No third-party code, no I/O.
- `shm/`: shared memory between `bridged` and the plug-ins (device segments, the clock share, the plug-in side
  client); library `bridge_shm`, which links `bridge_core` only.
- `daemon/`: `bridged`. Back ends: Overbridge (`OverbridgeBackend`, libusb) and class-compliant USB audio
  (`AlsaBackend`, `hw:<card>` through ALSA, the card found through sysfs: `UsbSysfs`). GPLv3 (see `daemon/LICENSE-GPLv3`; the engine port also carries the MIT notice in `daemon/LICENSE-Overwitch-engine-MIT`): the only place Overwitch-derived code may go.
  `daemon/install.sh` installs it on the Maschine+ (as root; run it again after every NI update): `/ni/bridge/bin/bridged`,
  `/ni/bridge/config.json` (kept if present), `/ni/bridge/logs/`, `bridged.service`. The release image mounts `/`
  (`/etc` included) read-only; only `/ni` (kept across NI updates) and `/run` (RAM) are writable. So by default it is
  a test install: the unit goes to `/run/systemd/system` and is started, and is gone after a reboot (nothing on `/`
  changes). `install.sh --persistent` remounts `/` read-write, writes the unit to `/etc/systemd/system`, enables it
  (bridged starts at every boot) and always remounts `/` read-only again, also when a step fails; it refuses if the
  remount fails. An NI update may replace `/` and drop the unit: run it again then. `daemon/uninstall.sh [--purge]`
  removes either kind (remounting `/` the same way for the `/etc` unit).
  bridged reads `config.json` only when it starts: after editing it, `systemctl restart bridged`.
  The Maschine+'s own audio interface (USB `17cc:1820` "Maschine Plus", internal port 1-2, class compliant) is never
  served, whatever `config.json` says: Maschine itself plays through it. bridged logs this at every arrival.
  Each served device gets a worker, a log and a segment `/dev/shm/bridge-<id>`, `<id>` = `<vid>-<pid>-<serial>`
  (`1935-0b4a-000000000001`). Once two boxes of the same model and serial have been plugged in at once, each of them
  gets `<id>-at-<port path>` from then on (while bridged runs; a box already running keeps its id until unplugged), so
  an id never moves to the other box. Elektron boxes in Overbridge mode all report the serial `000000000001`: in
  `config.json` match them by product name (`"Syntakt"`), and two of one model by product name plus
  `"port": "1-1.4"` (the port path the log prints); a `"port"` entry also keeps that box's id across restarts.
- `plugin/`: the bridge plug-ins, all in one library `Bridge.vst3` (one clock share per Maschine process). Now the
  Bridge Receiver (vendor Maschine Lab): one source of one device into a Sound. Its knobs, on one page of Maschine's:
  Device, Source, Mono, Gain, Offset, Report latency, Status. All are automatable, since Maschine shows no other
  parameter; automation of Device records a place in the instance's device list, which may name another device in
  another session. Status only shows a text: Maschine may let you turn it, and nothing happens. Links `bridge_shm` and `bridge_core`
  only (no libsamplerate, libusb, ALSA or `daemon/` code; `build.sh` checks). Tests may point it elsewhere with
  `BRIDGE_SHM_DIR` (default `/dev/shm`) and `BRIDGE_DIR` (default `/ni/bridge`).
- `tools/hostclock.cpp`: a PC host that plays Maschine's part:
  `hostclock <Bridge.vst3> <seconds> <out.wav> [--rate 44100] [--device N] [--source N]` runs two Receivers on two
  real-time threads (SCHED_FIFO if permitted), publishes the block clock through them for a running `bridged`,
  writes both outputs to a 4-channel WAV and prints the largest difference between them.
- `third_party/samplerate/config.h`: our own config for libsamplerate; none of its build system is run.
- `tests/`: one program per `*_test.cpp`; `build.sh` runs them with the SDK loader, `sanitize.sh` with gcc's sanitizers.
  `alsa_test` opens ALSA's null and file PCMs from an ALSA configuration it writes to a temporary folder (never the
  system's); on the PC, `sanitize.sh` needs `libasound2-dev` in WSL for it.

Build and test (WSL):

    MSYS_NO_PATHCONV=1 wsl.exe -d Ubuntu -u root -e bash /mnt/c/<repository>/bridge/build.sh      # ends with ALL OK
    MSYS_NO_PATHCONV=1 wsl.exe -d Ubuntu -u root -e bash /mnt/c/<repository>/bridge/sanitize.sh   # ends with SANITIZERS OK

Third-party sources live in the git-ignored `vendor/` of the main checkout (`BRIDGE_VENDOR` overrides the path),
NI's examples (`vendor/maschine-plus-sdk-examples`) included. The VST3 SDK is the checkout NI's examples fetched
(`~/maschine-build/examples/build/maschine-plus/_deps/vst3sdk-src`; `VST3SDK` overrides it).
They are data: read, never run their scripts.

## Threads of a worker and the Overbridge "usb:" line (ruling 60)

Each served device is one worker process. Its threads, all SCHED_FIFO below Maschine's own (ALSA thread 85, workers
84; `daemon/Realtime.h`):

| Thread | Priority | Does |
|---|---|---|
| Overbridge USB thread | 80 | libusb events. IN completion: copy the transfer out, resubmit it, read the device frame counter, decode int -> float into the IN queue, wake the processing thread. OUT completion: take frames from the OUT queue (silence if none), encode, resubmit. Nothing of DeviceEngine. |
| Overbridge processing thread | 75 | Takes the IN queue (32 transfers deep) and runs DeviceEngine: drift loop (on the USB side's completion times, so its own scheduling jitter never reaches the clock estimate), resampler, rings, heartbeat; `connection()`; keeps the OUT queue two transfers ahead when playback is used (Part 2). Woken by a futex only when it sleeps. |
| ALSA thread (class-compliant devices) | 80 | Reads/writes the PCM and runs DeviceEngine itself: no split. The kernel's DMA keeps running whatever this thread's latency (an xrun needs more than buffer - period of lateness: 3 ms low, 7 ms safe), and bento measured clean (0 resyncs in 33 min). |
| Clock thread | 70 | Maschine's clock samples into the engine, ~1 us per block. |

Below 80 so that every bridge I/O thread (this device's USB callbacks, other workers' USB/ALSA threads) preempts
resampling; above 70 so audio work comes before bookkeeping. A class-compliant device's ALSA thread (80, 6 channels
for bento) can delay an Overbridge device's processing a little: bounded and small.

**Experimental: transfers in flight** (Overbridge 2 / 2.1 only). The default is Overwitch's one IN and one OUT
interrupt transfer. For an A/B on the device, a `config.json` entry may set

    "usb_in_flight": 3, "usb_out_flight": 2

(whole numbers 1 to 4; restart bridged). The `streaming:` line then says `3 IN / 2 OUT in flight (usb_*_flight from
config.json, experimental)`. A value out of range or not a whole number is a warning naming its line, and the default
is used (the device stays enabled); other modes ignore the keys with a warning; a Tonverk (Overbridge 3) keeps its 3
and 3 with one warning. More IN transfers cover the USB thread being held off (Maschine's threads, IRQs) for up to
about one transfer each (1.46 ms low, 3.5 ms safe); with one, a hold-off longer than the device's FIFO (about 0.29 ms)
loses blocks (overbridge_test usbThreadStallsNeedMoreInFlight: about (stall - 0.29 ms) / 0.146 ms blocks per stall).
Each extra OUT transfer is one transfer of playback latency (Part 1 sends silence).

**The "usb:" line**, once a minute in the worker's log next to "counters:", covers the minute since the last one:

- `IN a of b expected (p %) in s s streaming`: IN transfers completed against the nominal count for the time a stream
  ran (disconnected time is not counted); `short`, `failed`; `n in flight`.
- `OUT a, f failed, n in flight, u underruns (k frames)`: underruns of the OUT queue (only with playback in use).
- `device counter: i irregular (j at a transfer start), k frames lost, last step s at block b`: the v2 device frame
  counter (+7 per block); frames lost = blocks the device dropped. `at block 2` with the default: the device kept its
  2 oldest blocks.
- `IN callback mean/max`: completion to the end of the USB callback (copy, resubmit, decode, queue);
  `completion to resubmit mean/max`: how long the endpoint had no IN request because of us (the copy);
  `completion interval max` against the nominal transfer time; `OUT callback max`.
- `queue max q of 32, overflows o (k frames)`: the IN queue's high-water mark; overflows = transfers the processing
  thread was too slow for. Their frames reach DeviceEngine as lost (a re-sync and a fade; "counters:" shows
  `frames lost before the engine`).
- `processing mean/max`: DeviceEngine's work per IN transfer; `lag mean/max`, `n over 2 ms`: completion to the start
  of processing (wake-up latency plus any backlog). A lag beyond the delay's slack (2-4 ms) is a dropout the drift
  loop cannot see (it works on USB-side times), so watch `over 2 ms`.
- `wakes`: futex wake calls (the processing thread was asleep when a transfer came; about one per transfer is
  normal).

Healthy: IN ~100 % of expected, device counter 0 irregular / 0 frames lost, overflows 0, lag max well under 2 ms,
and in "counters:" resyncs ~0 per minute after the first.

## Vendored downloads

| What | URL | Version | sha256 of the archive |
|---|---|---|---|
| libsamplerate | https://github.com/libsndfile/libsamplerate/releases/download/0.2.2/libsamplerate-0.2.2.tar.xz | 0.2.2 (BSD-2-Clause) | `3258da280511d24b49d6b08615bbe824d0cacc9842b0e4caf11c52cf2b043893` |
| Overwitch | https://github.com/dagargo/overwitch/archive/2412fe69497d0ded49c1536dc434df18d21be65d.tar.gz | master at commit `2412fe69497d0ded49c1536dc434df18d21be65d` (GPLv3) | `ed3e2946ef8c58967bba48a49ad1a2e768cdb269b7113b5bfe8137829219ea48` |

Unpacked to `vendor/libsamplerate/libsamplerate-0.2.2/` and `vendor/overwitch/overwitch-2412fe69.../`. Overwitch itself is never
built: its engine is ported into `daemon/Ob*.cpp` and `daemon/OverbridgeBackend.cpp` (Task 9), and CMakeLists.txt reads
its `res/devices.json` (sha256 `bc27529f72a2c033f82726627094867cdde46da5aecb387ed6b5b84ac7dbb1d2`, checked at configure
time) to generate the device table `ObDeviceTable.inc`.

## PC tests (Task 11, 2026-12-18)

Setup: usbipd-win 5.3.0 attaching the boxes to WSL (kernel 6.18, `vhci-hcd`); Syntakt and Analog Four MKII in
Overbridge mode; `bridged` run as root under the SDK loader (the workers re-exec through the loader too); `hostclock`
as Maschine. Raw evidence stayed in the session scratchpad; the numbers below are from an independent re-check of it.

**Step 1, descriptors** (`tests/data/syntakt-descriptors.txt`, `tests/data/analog-four-mk2-descriptors.txt`): both
boxes have vendor interfaces 0-3 (1 = audio IN, 2 = audio OUT, alt settings 0-3 each; 3 = bulk OUT + interrupt IN) and class-compliant
MIDI on 4-5 (left to `snd-usb-audio`). Alt 3 packet sizes match Overwitch's `devices.json` blocks: Syntakt IN 592 /
OUT 256 bytes, A4 IN 256 / OUT 200. Both report iSerial `000000000001` (line 17). Line 230 of the A4 file has an
`lsusb` warning ("cannot read device status") spliced into it.

**Step 2, streaming** (A4 only, Main, 44.1 kHz, 20 s on the low profile and 30 s on safe; not the planned 10 minutes
with both boxes, see bugs below):

| | A4 low (20 s) | A4 safe (30 s) |
|---|---|---|
| fixed delay (log and segment header, constant) | 300 frames, 6.80 ms | 478 frames, 10.84 ms |
| first audio | 7.10 s (boot + tune, as designed) | 7.89 s |
| dropouts (exact-zero runs) | 148-149, longest 15616 frames; 85 % of the audio span silent | 526-527, longest 11771; 25 % silent |
| IN transfers/s (needed) | 544 (686): 79 % | 264 (286): 92 % |
| resyncs | 2639 in 113 s | 2250 in 122 s, plus 35 skips, 1 restart |
| max difference between the two Receivers | 0.095 (6 blocks, only at dropouts; 0 elsewhere) | 0.143 (20 blocks, only at dropouts) |
| late blocks / longest process() | 0 + 0 / 0.173 ms | 14 + 4 / 0.080 ms |

CPU: A4 worker 6.0 % of one core while streaming; supervisor 0.2-0.37 %; idle workers 1.1-2.1 %.

Conclusion: **USB/IP cannot carry Overbridge audio.** Overbridge v2 kept one transfer in flight per direction, with
the engine's work in the USB callback (ruling 60 moved that work to its own thread after the same kind of shortfall
showed on the Maschine+, so part of the 79 %/92 % may have been that, not USB/IP), and
each vhci round trip (1/544 s = 1.84 ms) is longer than the audio in a low-profile transfer (70 frames at 48 kHz =
1.46 ms); larger transfers (safe) narrow the gap but do not close it. Audio quality, delay constancy and drift are
therefore judged on the Maschine+ (Tasks 12 and 13), whose USB host is native. When both boxes were opened at once
(workers started by hand to get around bug 1), the Syntakt's SET_INTERFACE never returned and wedged the vhci bus
(a replug or usbipd re-attach should clear it; failing that, restart WSL); the A4 alone opened twice without trouble. Check the Syntakt alone, then
both, on the device.

Bugs found and fixed (`build.sh` ALL OK, `sanitize.sh` SANITIZERS OK; not yet run against hardware):

- **Shared serial** (rulings 54 and 55; 5e2863d, b9d72a9): every Overbridge Elektron reports `000000000001` and the
  worker id was the serial, so the second box was refused and a serial config entry matched every Elektron. Ids are
  now `<vid>-<pid>-<serial>`; twins (same model and serial) get `<id>-at-<port path>`, and a twin id never moves to
  the other box; config entries may name a `"port"`.
- **Hard cuts at skips and restarts** (9e25645): 176 of the safe run's 526 dropouts began with a hard cut. The engine
  now writes a 64-frame fade-out tail at every discontinuity (the same data for every reader), and the plug-in client
  fades per frame from the first missing frame instead of per block.

Steps 3 (unplug and replug) and 4 (bento, class-compliant) were moved to Task 13 on the Maschine+, with the user's
agreement (2026-12-18): results over USB/IP would not transfer to the device.

Open notes carried forward:

- `hostclock` waits 300 ms for the first status line, the Receiver rescans every 1 s, so its first line can say
  "bridge not running" while the bridge runs.
- The engine keeps counting resyncs after the Maschine clock stops (it runs on an extrapolated clock); decide in
  Task 12 whether it should hold still without fresh clock samples.
- Twin ids are stable only while `bridged` runs; after a restart the plain id names whichever single box is plugged
  in. Pin twins with `"port"` entries.
- Two Receivers on one source can still start their fades at different frames when the reader, not the writer, finds frames missing.
