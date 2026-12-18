# Licences and third-party notices

## This repository

Everything in this repository is under the MIT licence in [LICENSE](LICENSE), Copyright (c) 2026 Jeff Roman,
**except** `bridge/daemon/` (on the `usb-audio` branch): that directory contains code derived from
[Overwitch](https://github.com/dagargo/overwitch) and is under the GNU GPL version 3 (see `bridge/daemon/LICENSE-GPLv3`).
Nothing outside `bridge/daemon/` includes or links code from it.

## Not in this repository

The build fetches or expects these; they are not committed, and their own licences apply:

- **Steinberg VST3 SDK 3.8.1** (tag `v3.8.1_build_84`, https://github.com/steinbergmedia/vst3sdk), MIT licence.
  Built plug-ins contain parts of it.
- **Native Instruments maschine-plus-sdk-examples**, MIT licence, Copyright (c) 2026 inMusic NI GmbH. Its CMake
  modules and tools are used by the build, and a few lines of VST3 boilerplate in `touchingpads/plugin/TouchingPads.cpp`
  and some spikes are adapted from its Zacken example (marked in those files).
- **libsamplerate** (bridge), BSD-2-Clause.
- **Native Instruments' Maschine scripts and resources** (Lua overlays, `tools/list` dumps, manuals) are NI's property
  and are never committed. Tools here read them from your own device export at build time.

## Shipping a built plug-in

A released `.vst3` bundle must carry, in `Contents/Resources/THIRD-PARTY-NOTICES.txt`, the MIT notices of this
repository, the VST3 SDK and the NI examples (and the GPL text for anything built from `bridge/daemon/`).
ROMs, firmware and NI files must never be bundled.
