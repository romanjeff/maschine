# USB bridge

`bridged` (root program on the Maschine+) and, later, VST3 plug-ins that bring USB audio devices into Maschine as Sounds.

- `core/`: code shared by the daemon and the plug-ins. No third-party code, no I/O.
- `shm/`: shared memory between `bridged` and the plug-ins (device segments, the clock share, the plug-in side
  client); library `bridge_shm`, which links `bridge_core` only.
- `daemon/`: `bridged`. GPLv3 (see `daemon/LICENSE-GPLv3`): the only place Overwitch-derived code may go.
  `daemon/install.sh` installs it on the Maschine+ (as root; run it again after every NI update): `/ni/bridge/bin/bridged`,
  `/ni/bridge/config.json` (kept if present), `/ni/bridge/logs/`, `bridged.service`. `daemon/uninstall.sh [--purge]`
  removes it.
- `third_party/samplerate/config.h`: our own config for libsamplerate; none of its build system is run.
- `tests/`: one program per `*_test.cpp`; `build.sh` runs them with the SDK loader, `sanitize.sh` with gcc's sanitizers.

Build and test (WSL):

    MSYS_NO_PATHCONV=1 wsl -u root bash /mnt/c/<repository>/bridge/build.sh      # ends with ALL OK
    MSYS_NO_PATHCONV=1 wsl -u root bash /mnt/c/<repository>/bridge/sanitize.sh   # ends with SANITIZERS OK

Third-party sources live in the git-ignored `vendor/` of the main checkout (`BRIDGE_VENDOR` overrides the path).
They are data: read, never run their scripts.

## Vendored downloads

| What | URL | Version | sha256 of the archive |
|---|---|---|---|
| libsamplerate | https://github.com/libsndfile/libsamplerate/releases/download/0.2.2/libsamplerate-0.2.2.tar.xz | 0.2.2 (BSD-2-Clause) | `3258da280511d24b49d6b08615bbe824d0cacc9842b0e4caf11c52cf2b043893` |
| Overwitch | https://github.com/dagargo/overwitch/archive/2412fe69497d0ded49c1536dc434df18d21be65d.tar.gz | master at commit `2412fe69497d0ded49c1536dc434df18d21be65d` (GPLv3) | `ed3e2946ef8c58967bba48a49ad1a2e768cdb269b7113b5bfe8137829219ea48` |

Unpacked to `vendor/libsamplerate/libsamplerate-0.2.2/` and `vendor/overwitch/overwitch-2412fe69.../`. Overwitch is not compiled yet.
