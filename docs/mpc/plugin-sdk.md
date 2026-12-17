Sources: `vendor/mpc-plugin-builder-sdk/` (SDK 1.2, commit 0e1866d, 2026-12-15), `vendor/mpc-sdk/` (980ef41) and `docs/sources/mpc-enhancements-faq.txt` (FAQ modified 2026-12-15); Maschine+ facts in section 13 from `docs/sources/maschine-plus-lab.txt` and `vendor/native-instruments-claude/`. Date: 2026-12-16.

# MPC Plugin SDK

Citation shorthand: `SDK/` = `vendor/mpc-plugin-builder-sdk/`, `HOST/` = `vendor/mpc-sdk/features/code/plugins/docs/`, `FAQ` = `docs/sources/mpc-enhancements-faq.txt`; `:n` is a line number, and a bare `:n` refers to the file cited just before it or named for that section (`mpc_plugin.h` in sections 6, 7 and 13). "Checked here" marks a local compile test (section 13), not a vendor claim. Nothing in this doc was run on an MPC or a Maschine+.

Two inMusic sources describe the host: the Plugin SDK (`SDK/`) and the MPC SDK (`HOST/`). They disagree in places; conflicts are marked below.

## 1. Summary

- A plugin is a **VST 2.4 shared library** in a folder with a JSON manifest. The MPC loads it in-process, with no sandbox and no plugin-drawn UI. (`SDK/docs/overview.md:13-17`, `SDK/docs/host-contract.md:23`)
- One C++17 source is cross-compiled to **ARMv7 hard-float** and **AArch64** Linux `.so` files, and optionally to macOS/Windows builds for the MPC desktop software. (`SDK/docs/building.md:13-37`)
- The framework is header-only. `framework/dsp/` is almost entirely host-neutral. `mpc_plugin.h` is a VST2 wrapper, and only part of it is MPC-specific.
- **Relevance to Maschine+:** it also loads Linux VST2, but x86-64 only, so MPC binaries cannot run there. The source can be recompiled; skins, presets, manifest and deploy tooling do not carry over (section 13).

## 2. Format and ABI

| Item | Value | Source |
|---|---|---|
| Entry point | `extern "C" AEffect* VSTPluginMain(audioMasterCallback)`, the only exported symbol (`tools/exports.map`). macOS also exports `main_macho`. | `SDK/framework/mpc_plugin.h:1101-1120`, `SDK/tools/exports.map` |
| Accepted effect | `magic` = `'VstP'` (0x56737450), non-null `object`, `resvd2` == 0 | `SDK/docs/host-contract.md:29`, `SDK/framework/mpc_vst2_abi.h:48-76` |
| Audio callback | `processReplacing`, float32. `process` (accumulating) and the double path are unused. | `SDK/docs/host-contract.md:41` |
| Flags set by framework | `CanReplacing`, `ProgramChunks`, plus `IsSynth` for instruments. `HasEditor` stays clear. | `SDK/framework/mpc_plugin.h:1085`, `SDK/docs/host-contract.md:86` |
| Host identity | Vendor and product `MPC 3`, VST version 2400 | `SDK/docs/host-contract.md:82` |
| Private extension | MPE settings through `effVendorSpecific`, index `'MPEs'` (section 8) | `SDK/framework/mpc_mpe.h:16-24` |

`mpc_vst2_abi.h` is an independent description of the ABI; no Steinberg SDK is included or needed (`SDK/docs/faq-and-legal.md:29-31`). VST3, CLAP and LV2 are not offered: `format` is "always `vst2` for now" (`SDK/docs/plugin-folder-format.md:80`).

## 3. Devices, architectures, OS versions

| Group | Models | Binary key | Loads | Minimum firmware |
|---|---|---|---|---|
| 32-bit | X, X SE, Live, Live II, One, One+, Key 61, Key 37, Force | `file32` | Instruments, effects | MPC OS 3.10.1 |
| 64-bit | Live III, XL, One G2, Key 37 G2 | `file64` | Instruments, effects | MPC OS 3.10.1 |
| MPC Sample | MPC Sample | `file64` | **Effects only**, as Knob FX | v1.4.0 |
| Desktop | MPC 3 for macOS/Windows | four desktop keys | Instruments, effects | 3.10.2 |

Sources: `SDK/docs/supported-devices.md:96-112`, `SDK/docs/install-and-test.md:69`; G2 models: `HOST/installing-plugins.md`, "Architecture".

- CPU targets: Cortex-A17 class (ARMv7-A + NEON) and Cortex-A55/A76 class (`SDK/docs/supported-devices.md:55`). A missing key for a device's architecture means the plugin is ignored there (`SDK/docs/plugin-folder-format.md:96`).
- The 32-bit group sets the CPU budget: under 15% of a 128-frame block (about 0.4 ms of 2.9 ms), worst case (`SDK/docs/dsp-cookbook.md:47-53`).
- MPC One G2 and Key 37 G2 are 64-bit but report the **same product name** as the 32-bit originals (`HOST/installing-plugins.md`, "Architecture"). Do not choose a binary by product name; ship both.
- Gotcha: the comment in `SDK/tools/docker/Dockerfile:4-5` puts Live II, One+, Key 61 and X SE under arm64. That contradicts every SDK doc. Trust the docs.

**Enabling plugins** (off by default)

- MPC: Preferences > Enhancements (Beta) > *Enable Enhancements* **and** *External Plugin Support* (`SDK/docs/install-and-test.md:35`).
- MPC Sample: MIDI Config > *Dev Enhancements (Beta)*, then *Custom Plug-In Support* (`SDK/docs/knob-fx.md:24`).
- Desktop: no switch (`SDK/docs/install-and-test.md:69`).

On MPC 3.11, a detected crash **disables all Enhancements automatically** (FAQ:243). Inference: after your plugin crashes, "it disappeared from the browser" may just mean the switches are off again.

## 4. Toolchain

```
python tools/build.py plugins/MyPlugin                  # native + arm32 + arm64, skins, presets, validate
python tools/build.py plugins/MyPlugin --target native  # fast DSP loop
python tools/build.py plugins/MyPlugin --desktop [--desktop-platforms this]
```

Other options: `--toolchain zig|gcc|docker`, `--debug` (`-O0 -g`), `--define N=V`, `--no-ui`, `--no-presets`, `--no-validate`, `--verbose`, `--target native|arm32|arm64|all`, `--zig PATH`, and signing (`--mac-sign`, `--notarize`, `--win-sign`) (`SDK/tools/build.py:963-991`). Requires Python 3.9+.

- **Zig (default).** It is Clang plus bundled sysroots, so one download cross-compiles to everything from any OS. If not on PATH or in `$ZIG`, `build.py` pip-installs `ziglang` into `.sdk-tools/zigenv`, about 50 MB, once (`SDK/docs/building.md:61-65`). Inference: the version is unpinned (`SDK/tools/build.py:292`), so pin Zig yourself if you need reproducible builds.
- **GCC / Docker.** Debian cross compilers, `-march=armv7-a -mfpu=neon-vfpv4 -mfloat-abi=hard` and `-march=armv8-a`, with static libstdc++/libgcc (`SDK/tools/build.py:75-81,577`). ARM targets only, plus this computer's desktop platform. The system-GCC route needs a distribution with glibc 2.39 or older: binaries from Debian 13 or Ubuntu 24.10+ will not load (`SDK/docs/building.md:100`).

| Target | Zig flags |
|---|---|
| arm32 | `-target arm-linux-gnueabihf.2.31 -mcpu=cortex_a17` |
| arm64 | `-target aarch64-linux-gnu.2.31 -mcpu=cortex_a55` |
| both | `-std=c++17 -O2 -fPIC -shared -fvisibility=hidden -fvisibility-inlines-hidden -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,-s -Wl,--version-script=tools/exports.map` |

(`SDK/docs/building.md:69-83`, `SDK/tools/build.py:68-81,407-422`)

Why these choices (`SDK/docs/building.md:85-89`, `SDK/docs/faq-and-legal.md:35`):

- MPC OS 3 ships glibc 2.39. glibc is backward compatible only, so building against 2.31 leaves headroom. The validator errors above 2.39 and warns above 2.36 (`SDK/tools/validate.py:38-39`).
- The C++ runtime is static and symbols are hidden, so the plugin cannot clash with the host's own C++ runtime.
- Allowed dynamic dependencies: libc, libm, libpthread, libdl, librt, libgcc_s and the loader (`SDK/docs/building.md:111`).

`-ffast-math` is not used. Only `src/*.cpp` at the top level is compiled, not subfolders (`SDK/tools/build.py:224-236`).

**Host simulator.** `.sdk-tools/host_sim <native lib> test|render|dump` replays the MPC's load sequence, 32/512-frame blocks, in-place buffers, a parameter sweep, a state round trip and MPE (`SDK/tools/host-sim/README.md:84-137`). It runs the *native* build only, so it does not exercise the ARM binary or ARM timing. The cookbook suggests multiplying desktop timing by 15-25 for the A17 (`SDK/docs/dsp-cookbook.md:52-53`). Windows support is described as "written but untested" (`SDK/tools/host-sim/README.md:168`), although CI does build the examples on `windows-latest` (`SDK/.github/workflows/build-examples.yml`).

## 5. Host contract: audio

| Property | Value |
|---|---|
| Sample rate | 44.1 kHz while playing; **44.1, 48, 88.2 or 96 kHz during audio export** (see note) |
| Buffers | Non-interleaved float32, **in place** (input and output are the same memory) |
| Announced block size | At least 128 |
| Delivered frames | 32, 64, 96, 128, 192, 256 or 512 (user setting); may be **smaller** than announced |
| Instruments | 0 inputs (or 2, silenced), 2 outputs. Design for one stereo pair (see note) |
| Effects | 2 in / 2 out. With more than 2 inputs it is not processed and audio passes through unchanged. No sidechain. A mono effect processes the left channel and its output is copied to both. 4 insert slots per channel. |

(`SDK/docs/host-contract.md:5-16,42`; `HOST/host-behaviour.md`, "Loading" and "Audio I/O")

- **In-place consequence:** read all channels of frame *i* before writing frame *i*, and never read ahead after writing. The framework pre-clears only outputs that do not alias an input (`SDK/framework/mpc_plugin.h:604-614`).
- **Sample rate note:** the Plugin SDK says "fixed" 44100 (`SDK/docs/host-contract.md:9`), but the MPC SDK says plugins are re-prepared at the export rate (44.1/48 only for MP3) (`HOST/host-behaviour.md`, "Loading"). Hard-coding 44100 gives correct playback and **wrong exports**. Derive everything from `prepare(sampleRate, ...)`. Unknown: whether the *Advanced Audio Settings* rate option (FAQ:355) changes the live rate.
- **Extra outputs conflict:** the Plugin SDK says further pairs are routed (`SDK/docs/host-contract.md:13`); the MPC SDK says they are rendered but not routed (`HOST/host-behaviour.md`, "Audio I/O").
- **Denormals:** the host enables flush-to-zero on 32-bit MPCs but **not on 64-bit ones**. The framework sets FZ (ARM) or FTZ|DAZ (x86) around every `process()` (`SDK/docs/host-contract.md:16`, `SDK/framework/mpc_plugin.h:71-116,581`). DSP run outside `process()`, or in another wrapper, needs its own guard; denormals in feedback paths can cost 10-50x.
- **Stack:** some audio threads have 1 MB. Put large buffers on the heap, allocated in `prepare` (`SDK/docs/host-contract.md:102`).

### Load sequence

`VSTPluginMain` > rate/block > `open` > pin queries > automation flags > rate/block > **`open` again** > program 0 and name queries > state restore > prepare/resume > process (`SDK/docs/host-contract.md:25-37`).

**Parameter 0 quirk:** on every prepare the host pushes parameter 0 to 1.0 or 0.0 and back. Never put a trigger or an expensive rebuild there; master volume is the usual choice (`SDK/docs/host-contract.md:35`).

## 6. Threading

| Context | Runs | Rules |
|---|---|---|
| Audio thread | `process`; screen/knob parameter changes between blocks; deferred `reset()` | No allocation, locks, I/O or logging |
| UI thread, possibly **concurrent with `process`** | State save/load, name/value text, `open`/`prepare`/`close`; parameter changes from project load, preset load and automation | Anything shared must be atomic or staged |

(`SDK/docs/host-contract.md:18-23`)

- Parameters are `std::atomic<float>` with relaxed ordering (`SDK/framework/mpc_plugin.h:512-522`). Each value is safe individually; a *group* is not updated atomically. Inference: a block processed mid-preset-load can see a mix of old and new values until the deferred `reset()`.
- `loadExtraState()` runs on the UI thread. Write to a staging copy there and swap it in from `reset()`, which the framework calls on the audio thread before the next block (`SDK/framework/mpc_plugin.h:10-17,585,679-680`).
- `parameterChanged()` can arrive on any thread. Keep it trivial (`:400-401`).
- If a host changes rate or block size without suspend/resume, the framework calls `prepare()` (which allocates) lazily from `process` (`:582-584`). The MPC re-prepares normally; another host might not.

## 7. Parameters and state

**Parameters** (`SDK/docs/host-contract.md:54-61`, `SDK/framework/mpc_plugin.h:179-291`)

- The host sees floats 0..1. The framework maps them to Float (linear, skewed or log), Int, Bool or Choice.
- Count is read once at load. Keep names to about 12 characters and value text to about 8; the wrapper truncates both at 31 (`:926,945-953`).
- The host ignores VST2 step/range properties and text-to-value. Discrete stepping comes from `replacementStrings` in the skin. UI "reset" goes to 0 unless the skin says otherwise.
- Automation: up to 4096 parameters, applied **once per block with no host smoothing**, so smooth in the plugin. Changes that the plugin itself makes are recorded only between begin-edit and end-edit (`HOST/host-behaviour.md`). The framework's `notifyHostParameterChanged` sends only `audioMasterAutomate` (`:526-529`).

**Permanent once released:** `uid`, parameter `id` strings and parameter **order**. Append new parameters at the end. State is keyed by `id`, but automation, skins, Q-Links and knob maps use the index (`SDK/AGENTS.md:49`, `SDK/docs/knob-fx.md:99`).

**State** is one opaque chunk, up to 128 MB, saved in projects and presets (`SDK/docs/host-contract.md:70`). Framework layout, little-endian (`SDK/framework/mpc_plugin.h:622-647`):

```
"MPCP" | u32 version=2 | u32 nParams | { u8 idLen, id, f32 plain, f32 normalised }* | u32 extraLen | extra
```

Unknown ids are skipped and missing ids keep their current value, so adding parameters is safe. The format is small and self-describing: another wrapper could read it to carry patches across hosts (Inference; no such tool is in the SDK).

## 8. MIDI and MPE

- **Instruments** receive notes, CC, bend, aftertouch, program change and sysex with sample offsets (`SDK/docs/host-contract.md:48`). Gotcha: the framework **drops sysex**; it forwards only `kVstMidiType` events (`SDK/framework/mpc_plugin.h:565`). It also caps input at 1024 events per block (`:567,834`). Note-off velocity is always 64 (`HOST/host-behaviour.md`, "MIDI").
- **Polyphonic aftertouch is delivered** to instruments (`HOST/host-behaviour.md`, "MIDI"), but the framework has no helper for it. `MidiEvent::isAftertouch()` matches only channel pressure, `0xD0` (`:134`), and `dsp/midi_cc.h` and `dsp/mpe.h` ignore `0xA0`. Handle it yourself: `status() == 0xA0`, `data[1]` = note, `data[2]` = pressure.
- **Effects receive no MIDI at all.** Setting `wantsMidi` does not change that on an MPC.
- **MIDI out is discarded.** A sequencer or arpeggiator must be an instrument that makes its own sound (`SDK/docs/faq-and-legal.md:17-19`).
- Transport per block: tempo, ppq, bar start, time signature, play/record/loop (`SDK/docs/host-contract.md:44`).

**MPE** (instruments only, `SDK/docs/mpe.md`)

- Call `enableMpe()` **last** in the constructor: it appends standard parameters with fixed ids. `"supportsMPE": true` in `plugin.json` drives the badge; the build derives it from the code (`:82,137-164`).
- Lower zone: master channel 1; upper zone: master channel 16. Up to 15 note channels, default bend +/-48 semitones (`:12-18,38-44`).
- Each note carries bend, channel pressure (*Press*) and CC 74 (*Slide*), sent just **before** note-on. Start the voice from those values; do not reset them at note-on.
- **No MPE Configuration Message or RPN is sent** (`:26-29`). Zone and range arrive through the private `'MPEs'` extension (64-byte struct, Get=1/Set=2) or the user's settings page (`:116-135`). Other hosts will not call it, so there the user must set those parameters by hand.
- MPC sends `'MPEs'` only when the plugin goes onto a track without saved settings, or when a program is duplicated. Later track changes are not re-sent (`:132-135`).

## 9. UI

No editor window and no drawing from code. The UI is JSON that the MPC renders (`SDK/docs/faq-and-legal.md:13-15`).

| File in `Plugin Skins/` | Purpose |
|---|---|
| `TUI.json` | Touch pages. Tab area 1280 x 628 on a 1280 x 800 screen, up to 32 tabs. |
| `Q-Links.json` | Maps 16 knobs per page to parameter indices, in groups of four |
| `GUI-Popout.json`, `GUI-ProgramEdit.json`, `GUI.json` | Desktop software only; otherwise it shows `TUI.json` at 0.57 scale |
| `browser_images/soundsmode.png` (270 x 110), `trackedit.png` (64 x 64) | Instrument tile and icon |

(`SDK/docs/ui-reference.md:105-111`, `SDK/docs/desktop-gui.md:23-30`, `SDK/docs/plugin-folder-format.md:166-172`)

- **Normal route:** write `ui.json` (pages of up to 16 named controls; `knob`, `fader`, `switch`, `text`; `visibleWhen`; colour kit). `tools/gen_ui.py` generates the skins. `tools/preview_ui.py` renders PNGs without hardware (needs Pillow). (`SDK/docs/ui-guide.md:19-81,138-140`)
- **Hand-written route:** files in `skins/` are copied verbatim and the generator is skipped, apart from the MPE page. This adds envelopes, XY pads, meters and custom layout (`SDK/docs/ui-guide.md:5,196,211-213`).
- **No skins:** pages of 16 sliders in parameter order. Good enough for DSP bring-up.
- The parser is strict. One bad version or missing key rejects the whole file and gives an edit screen with no tabs. Overlay widgets need **two consecutive `"version"` keys**, which ordinary JSON libraries destroy on round trip (`SDK/docs/ui-reference.md:170-233`).
- Skins are found by name: folder name, `plugin.json` and the binary's vendor/name strings must all agree, or you silently get the default UI (`SDK/docs/plugin-folder-format.md:29`).
- **MPC Sample:** skins are unused. `plugin.json` gives `shortName`, `knobs[3]` and `shiftKnobs[3]`, so six parameters in total. All others stay at program 0 or default values (`SDK/docs/knob-fx.md:34-88`).

## 10. Presets

Use one mechanism, never both (`SDK/docs/presets.md:13`).

| | Built-in programs | `.xpl` files |
|---|---|---|
| Defined in | `addProgram()` in C++, values by position | `presets/presets.json`, values by parameter id |
| Structure | Flat list | `Presets/NNN-Group-Folder-Name.xpl` |
| Portability | Any VST2 host that shows programs | MPC only |

- `.xpl` is XML holding base64 of a VST2 `FBCh` bank, which wraps the `MPCP` chunk (`SDK/docs/presets.md:158-195`).
- Presets bind to `VST:<name>`, manufacturer and uid, not to a path (`:121-131`). Renaming a plugin orphans user presets. Conflict: the MPC SDK says **user-saved** `.xpl` files store the library path and stop loading if the plugin moves (`HOST/host-behaviour.md`, "Moving a plugin"). Pick one install location and keep it.
- The first preset is the default sound (`:58`). Hyphens in names split the fields (`:54`).
- **Unverified by the vendor:** `.xpl` browsing on standalone units was read from the MPC source and "has not been run on every product" (`:36`). `plugin-folder-format.md:176` still calls built-in programs "the reliable way".

## 11. Packaging and deploy

```
<Manufacturer> - VST - <Name>/
  plugin.json                    manifest
  version.xml                    optional; use <uiversion>0.1.0.0</uiversion> or omit
  VST/<slug>-arm32.so, VST/<slug>-arm64.so
  Content/                       your own data files
  Presets/  Plugin Skins/        optional
```

- Core manifest keys: `name`, `manufacturer`, `uid` (four characters, equal to `MPC_FOURCC` in code), `format`, `kind`, `numInputs`, `numOutputs` (**must be > 0**), `file32`, `file64` (`SDK/docs/plugin-folder-format.md:68-98`).
- `uiversion` conflict: the Plugin SDK says never `1` (`:161`); the MPC SDK's example uses `1` (`HOST/host-behaviour.md`, "version.xml"). `0.1.0.0` satisfies both, since only a value above the host's is rejected.
- The MPC lists plugins from the manifest without loading the binary (`:121`).
- Runtime files: use `mpc::contentPath("...")`. It finds the library through `/proc/self/maps`, then walks up to `plugin.json` (`SDK/framework/mpc_resources.h:86-172`). Load in the constructor or `prepare`.
- Share with `python tools/package.py plugins/MyPlugin`, which writes `dist/<slug>-<version>-mpc.zip` (`SDK/tools/package.py:1-12`). It **leaves out desktop libraries that are not properly signed** unless you pass `--allow-unsigned-desktop` (`:162-218`).

| Deploy route | How | Notes |
|---|---|---|
| USB / SD / internal drive | Copy the folder into `VST2 Plugins` at the drive root | Direct children only, not recursive (`plugin-folder-format.md:58`). Symbolic links are never followed (`HOST/plugin-folder.md`). If loading fails from USB, try the internal drive: `SDK/docs/troubleshooting.md:65` says mount options may block execution, while `HOST/installing-plugins.md` says MPC remounts the drive to allow it. |
| Network | `python tools/mpc_remote.py [host] add plugins/MyPlugin` | SSH as root on port 22. mDNS service `_inmusic-device._tcp` (`SDK/tools/mpc_remote.py:29-45`, `mpc_discover.py:9-17`). Not for MPC Sample. |
| MPC Sample | microSD in *SD Card Access* mode | Eject on the computer before leaving the mode (`SDK/docs/knob-fx.md:18-30`) |
| SMB share (3.11) | Preferences > Enhancements > Network SMB File Share (FAQ:179-222) | Inference: should work for `VST2 Plugins`; the sources do not mention using it for this |

- **Plugin not listed after copying?** Folders are not watched. `VST2 Plugins` must exist when the drive connects; after copying to a connected drive (including over SMB), reconnect it, toggle *External Plugin Support*, or restart (`HOST/installing-plugins.md`, "When the folders are scanned"; `SDK/docs/plugin-folder-format.md:58` says "watches").
- **SSH needs Developer Mode.** The SDK gives a tap sequence under Preferences > Info: version x3, serial x2, firmware x1 (`SDK/docs/install-and-test.md:55`). The FAQ uses Preferences > Enhancements > Developer Panel, then Mode Menu > Developer or Shift+Menu (FAQ:390-396). AkaiMCP's README also uses the Developer Panel switch. Unknown: whether the tap sequence still applies on 3.11.
- **Exposure:** root SSH has no password by default (`vendor/mpc-bridge/README.md`, "Preparing the MPC"), and `mpc_remote.py` does not verify host keys (`SDK/tools/mpc_remote.py:496-506`). Use trusted networks only and switch it off afterwards.
- **Reload:** remove and re-add the plugin on the track; restart if skins changed (`SDK/docs/install-and-test.md:38`). `mpc_remote.py restart` restarts the `acvs` systemd unit and **loses unsaved work**.

## 12. Desktop, licensing, support

**Desktop** (`SDK/docs/building.md:20-59`, `SDK/docs/install-and-test.md:57-69`)

- `--desktop` adds `macOS-arm64`, `macOS-intel64`, `windows-intel64` and `windows-arm64` to the same folder. Any OS can cross-build all four with Zig.
- Install with `python tools/mpc_local.py install plugins/MyPlugin` into `Documents/MPC 3/VST2 Plugins`, then Tools > Rescan 'External' Plugins.
- The `.vst`/`.dll` also work in other VST2 hosts, with that host's generic parameter list (`SDK/docs/building.md:41`).
- Local use needs no paid signing. Sharing on macOS needs Developer ID plus notarization. The vendor has not tested notarization or Windows signing (`:59`).

**Licensing** (`SDK/LICENSE`, `SDK/docs/faq-and-legal.md:25-43`)

- SDK: MIT, copyright 2026 inMusic Brands, Inc. Copying `framework/` code elsewhere, including into a Maschine+ plugin, is allowed if the notice is kept. Bundled fonts are SIL OFL 1.1.
- "Plugins you build with it are yours." Selling them is allowed as far as inMusic is concerned; there is no review, signing or store.
- "VST" is a Steinberg trademark. Steinberg stopped licensing the VST2 SDK in 2018; the SDK's position is that its clean-room header avoids needing it. That is inMusic's stated position, not legal advice.

**Support wording**

- "Third-party plugins created for standalone MPC are not tested or supported by inMusic." (FAQ:296)
- Enhancements are "beta" features "provided for test purposes" that may make the product unstable (FAQ:32).
- A plugin crash crashes the MPC application. Recover by removing the plugin folder (`SDK/docs/troubleshooting.md:88-89`). Factory reset is Shift+Erase at power-on and deletes preferences (FAQ:247-254). Rollback to 3.10.0 is documented at FAQ:532-563.

## 13. Layering and portability

### What depends on what

| Layer | Files | Portable? |
|---|---|---|
| **DSP, host-neutral** | `dsp/adsr, biquad, delay_line, lfo, math, noise, onepole, oscillator, smoother, svf, tempo, voice` `.h` | **Yes.** Standard library only. |
| **MIDI helpers, host-neutral** | `dsp/midi_cc.h`, `dsp/mpe.h` (+ `mpc_mpe.h`) | **Yes.** `handle()` is a template over any event type with the same accessors. `mpc_mpe.h` needs only `<cstdint>`; its `'MPEs'` half is unused off-MPC. |
| **File helpers, OS-dependent** | `dsp/wav.h`, `mpc_resources.h` | **Mostly.** Linux/macOS/Windows code. `pluginFolder()` assumes a `plugin.json` above the library; elsewhere it falls back to the library's folder, or use `MPC_PLUGIN_FOLDER`. `parseWav()` works on bytes. |
| **ABI** | `mpc_vst2_abi.h` | Any VST2 host. Not VST3. |
| **Wrapper** | `mpc_plugin.h` | Any VST2 host, with MPC-shaped behaviour. Not VST3: the `Plugin` base class embeds `AEffect*`, the dispatcher glue and the MPE extension (`:545-547,684-709`). |
| **MPC only** | `ui.json`, `Plugin Skins/`, `Presets/*.xpl`, `plugin.json`, `version.xml`, `gen_ui.py`, `validate.py`, `mpc_remote.py` | No |

- Checked here: every header in `framework/` and `framework/dsp/` compiles standalone (`g++ -std=c++17 -Wall -Wextra -fsyntax-only`), and no `dsp/` header pulls in `mpc_plugin.h` or `mpc_vst2_abi.h`.
- `wav.h` declares `namespace dsp`, not `mpc::dsp` like the others (`SDK/framework/dsp/wav.h:23`).
- Allocation in `dsp/`: `DelayLine::prepare()`, `divisionNames()`, `LFO::shapeNames()` and the WAV loader. Keep those off the audio thread (`SDK/docs/dsp-cookbook.md:84`).

### The examples are not layered

`StereoDelay` and `SimpleSynth` put their signal path directly in the `mpc::Plugin` subclass: `process()` mixes `get(kX)`, `ctx.transport`, `ctx.midi` and DSP (`SDK/examples/StereoDelay/src/StereoDelay.cpp:98-150`, `SDK/examples/SimpleSynth/src/SimpleSynth.cpp:143-166,196-237`). The building blocks port; the plugin class does not port to VST3 unchanged.

Suggested structure for code meant for both devices (Inference, not from the SDK):

```cpp
struct DelayParams { float timeMs, feedback, mix; /* plain units */ };
class DelayCore {                         // no mpc_plugin.h, no VST header
public:
    void prepare(double sr, int maxFrames);   // the only place that allocates
    void reset();
    void process(const float* const* in, float* const* out, int n,
                 const DelayParams&, double bpm);   // in-place safe
};
// MPC:        mpc::Plugin subclass copies get(kX) into DelayParams, calls core
// Maschine+:  VST3 processor does the same from its own parameter table
```

Keep the in-place rule, variable block size, rate independence and a denormal guard in the core's contract; each wrapper then only translates parameters, events and transport.

### Recompiling for Maschine+

Maschine+ loads VST3 **and VST2** built for **Linux x86-64, glibc 2.35 or older**, from `Native Instruments/VST` on the SD card (`docs/sources/maschine-plus-lab.txt:576`). A VST2 plugin there is a plain `.so` with no manifest (`vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-vst/SKILL.md:27-41`).

**Checked here:** `StereoDelay.cpp` and `SimpleSynth.cpp` compile unmodified to x86-64 Linux `.so` files with WSL Ubuntu GCC 13 and the flags from section 4. Each exports only `VSTPluginMain` and needs only libc, libm and the loader. Built against that system's glibc 2.39 they required `GLIBC_2.38`, which is **too new for Maschine+**. Build in Ubuntu 22.04, with the Maschine+ SDK, or with Zig `-target x86_64-linux-gnu.2.31` (Zig route not tried).

**Unknown:** whether Maschine+ loads or runs the result correctly. Nothing was executed on either device. `build.py` has no x86-64 Linux target, and NI's worked example uses VST3 only (`maschine-plus-lab.txt:1828-1839`).

| Carries over | Does not |
|---|---|
| DSP headers and DSP core | ARM binaries |
| Parameter table and built-in program code | Skins, Q-Links, knob maps, `.xpl` presets |
| VST2 wrapper, after recompiling | Manifest, validator, deploy tools |
| Native `host_sim` as a DSP test bench | MPE auto-configuration |

Known Maschine+ difference: it shows parameters in order, eight per page (`SKILL.md:11-12`), so parameter order *is* the UI there, while the MPC can regroup with skins. Order is permanent on both, so design it in meaningful blocks of eight from the start.

**Crash scope differs by phase:** Maschine+ scans plug-ins in a separate process, but a loaded plug-in runs inside Maschine as user `ni-maschine` (`SKILL.md:53-57,78`). Inference: passing the scan does not prove it is safe; a later crash takes Maschine down.

**Recommendation (Inference):** use the VST2 recompile as a cheap first experiment. For anything lasting on Maschine+, use a shared DSP core with a VST3 wrapper, since that is the path NI documents.

## 14. Open questions

1. Source conflicts: extra output pairs (section 5), path binding of user presets (section 10), `uiversion` and execution from USB (section 11).
2. Whether the live sample rate can differ from 44.1 kHz (section 5).
3. Developer Mode: whether the tap sequence still applies on 3.11 (section 11).
4. `.xpl` preset browsing on standalone hardware (section 10).
5. Whether an SDK plugin recompiled for x86-64 scans, loads and behaves on Maschine+ (section 13).
