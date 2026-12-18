# USB bridge

`bridged` (root program on the Maschine+) and VST3 plug-ins that bring USB audio devices into Maschine as Sounds.

- `core/`: code shared by the daemon and the plug-ins. No third-party code, no I/O.
- `shm/`: shared memory between `bridged` and the plug-ins (device segments, the clock share, the plug-in side
  client); library `bridge_shm`, which links `bridge_core` only.
- `daemon/`: `bridged`. Back ends: Overbridge (`OverbridgeBackend`, libusb) and class-compliant USB audio
  (`AlsaBackend`, `hw:<card>` through ALSA, the card found through sysfs: `UsbSysfs`). GPLv3 (see `daemon/LICENSE-GPLv3`; the engine port also carries the MIT notice in `daemon/LICENSE-Overwitch-engine-MIT`): the only place Overwitch-derived code may go.
  `daemon/install.sh` installs it on the Maschine+ (as root; run it again after every NI update): `/ni/bridge/bin/bridged`,
  `/ni/bridge/config.json` (kept if present), `/ni/bridge/logs/`, `bridged.service`. `daemon/uninstall.sh [--purge]`
  removes it.
  Each served device gets a worker, a log and a segment `/dev/shm/bridge-<id>`, `<id>` = `<vid>-<pid>-<serial>`
  (`1935-0b4a-000000000001`). Once two boxes of the same model and serial have been plugged in at once, each of them
  gets `<id>-at-<port path>` from then on (while bridged runs; a box already running keeps its id until unplugged), so
  an id never moves to the other box. Elektron boxes in Overbridge mode all report the serial `000000000001`: in
  `config.json` match them by product name (`"Syntakt"`), and two of one model by product name plus
  `"port": "1-1.4"` (the port path the log prints); a `"port"` entry also keeps that box's id across restarts.
- `plugin/`: the bridge plug-ins, all in one library `Bridge.vst3` (one clock share per Maschine process). Now the
  Bridge Receiver (vendor Maschine Lab): one source of one device into a Sound. Links `bridge_shm` and `bridge_core`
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

## Vendored downloads

| What | URL | Version | sha256 of the archive |
|---|---|---|---|
| libsamplerate | https://github.com/libsndfile/libsamplerate/releases/download/0.2.2/libsamplerate-0.2.2.tar.xz | 0.2.2 (BSD-2-Clause) | `3258da280511d24b49d6b08615bbe824d0cacc9842b0e4caf11c52cf2b043893` |
| Overwitch | https://github.com/dagargo/overwitch/archive/2412fe69497d0ded49c1536dc434df18d21be65d.tar.gz | master at commit `2412fe69497d0ded49c1536dc434df18d21be65d` (GPLv3) | `ed3e2946ef8c58967bba48a49ad1a2e768cdb269b7113b5bfe8137829219ea48` |

Unpacked to `vendor/libsamplerate/libsamplerate-0.2.2/` and `vendor/overwitch/overwitch-2412fe69.../`. Overwitch itself is never
built: its engine is ported into `daemon/Ob*.cpp` and `daemon/OverbridgeBackend.cpp` (Task 9), and CMakeLists.txt reads
its `res/devices.json` (sha256 `bc27529f72a2c033f82726627094867cdde46da5aecb387ed6b5b84ac7dbb1d2`, checked at configure
time) to generate the device table `ObDeviceTable.inc`.
