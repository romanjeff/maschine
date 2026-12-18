Sources: NI `maschine-plus-sdk-examples` (commit 37877fb, 2026-12-14), NI `maschine-plus-vst` / `-dev` / `-mcp` skills, Maschine Plus Lab and system manual pages (system 2.4.0), the Maschine+ manual's MIDI page. Date: 2026-12-16. Nothing here was built or run by us; numbers are the sources' unless marked otherwise.

# Maschine+ custom plug-ins (VST3 / VST2)

Citation shorthand (paths relative to the project root):

| Tag | Path |
|---|---|
| `EX/` | `vendor/maschine-plus-sdk-examples/` |
| `VST:` | `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-vst/SKILL.md` |
| `DEV/` | `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-dev/` |
| `MCP:` | `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-mcp/SKILL.md` |
| `LAB:` | `docs/sources/maschine-plus-lab.txt` |
| `SYS:` | `docs/sources/the-maschine-plus-system.txt` |
| `MAN:` | `docs/sources/manual_audio-routing-remote-control-and-macro-controls.txt` |

Numbers after a tag are line numbers.

## 1. Constraints at a glance

| Item | Value | Source |
|---|---|---|
| Device needs | System 2.4.0+, ADVANCED unlocked (permanent), Custom VSTs on, SD card in. Unlock warns it may void warranty | VST:23-24, LAB:483, LAB:501 |
| Formats | VST3 bundle, VST2 plain `.so`. CLAP is not scanned | VST:33-40 |
| ABI | Linux x86-64 ELF, glibc symbols <= 2.35 | LAB:576, VST:40-41 |
| CPU | Atom E3940 (Goldmont), 4 cores, 1.6/1.8 GHz, SSE4.2, **no AVX** | DEV/references/hardware-and-kernel.md:7 |
| Toolchain | gcc/g++ 11.5, C++20 in the examples, VST3 SDK `v3.8.1_build_84` | LAB:1062, EX/common/CMakeLists.txt:10, EX/cmake/Vst3Sdk.cmake:25 |
| GUI | Never opened. The knobs and displays show parameters only | LAB:1885 |
| Sample format | The examples accept 32-bit float only. Unknown: whether Maschine ever asks for 64-bit | EX/plugins/spur/SpurPlugin.cpp:60 |
| Audio defaults | 44.1 kHz, period 128, buffer 256. The interface also does 48, 88.2 and 96 kHz; rate and buffer size are system settings | DEV/references/audio.md:11-18, MCP:111-112 |
| Install path | `Native Instruments/VST/` on the card, i.e. `/run/media/mmcblk0p1/Native Instruments/VST/` | VST:9-10 |
| Runs as | Inside `maschine-headless`, user `ni-maschine`, `HOME=/home/ni-maschine` | VST:78, SYS:508-511 |

In-process hosting is the fact that shapes everything else. Only the *scan* is isolated (LAB:576). A crash, hang or overrun after loading takes the audio engine down with it, along with any unsaved project (LAB:508).

**It can also damage the device.** The plug-in runs as `ni-maschine`, which is in group `disk`, and the eMMC block devices `/dev/mmcblk1*` are root:disk 0660 (SYS:828-831, 862). Plug-in code can therefore overwrite any eMMC partition, boot and recovery included. Never open block devices from a plug-in, and load only binaries you trust.

## 2. Binary and library rules

- **SDK compiler flags:** `-m64 -march=goldmont -mtune=goldmont -mfpmath=sse -msse4.2 -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2`. Linked with `-z relro -z now --as-needed`. Read from `environment-setup-*` inside the 2.4.0 x86-64 installer in `downloads/maschine-plus-2.4.0/`. The installer's file name says `silvermont-64`, but the flags and the sysroot name say goldmont.
- **The `host` preset sets no `-march`** (EX/CMakePresets.json:14-21). Inference: you get your compiler's x86-64 baseline. That runs on the device but is tuned worse. Never use `-march=native` on a desktop, because AVX code dies with SIGILL on the E3940.
- **`LD_LIBRARY_PATH` is ignored.** `maschine-headless` carries file capabilities, so the loader runs in secure mode (SYS:1688). `VST/lib/` is added to the *scanner's* path only. A plug-in that depends on it scans fine and then fails to load (VST:113-118).
- **Third-party libraries** must therefore be in the image's `/usr/lib`, found through the plug-in's own `RUNPATH`, or linked statically (the last is Inference). Shipped ones include libxcb and its utils, cairo, freetype and gio (VST:115-116).
- **The examples' `NEEDED` list** is only `libstdc++.so.6 libm.so.6 libgcc_s.so.1 libc.so.6` (EX/README.md:133). That is a good target.
- **The card is exFAT or FAT:** no symlinks, no owners (VST:42, SYS:945).
- **Loader path (executables only):** the release image has `/lib/ld-linux-x86-64.so.2` but no `/lib64` link. A `vst3render` built in plain Ubuntu fails there with "No such file or directory", while a plug-in `.so` is unaffected. SDK builds use the right path (DEV/references/languages.md:19-30).

Check before copying (LAB:2124-2129):

```bash
so=build/maschine-plus/VST3/Release/Zacken.vst3/Contents/x86_64-linux/Zacken.so
file $so                                                       # ELF 64-bit LSB shared object, x86-64
objdump -T $so | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1  # <= GLIBC_2.35
objdump -p $so | grep NEEDED
```

## 3. Build routes

| Route | Command | Output | Notes |
|---|---|---|---|
| A. Docker (Windows/macOS/Linux) | `docker build -t maschine-plus-sdk docker`, then `docker run --rm -v "${PWD}:/src" maschine-plus-sdk` | `build/docker/VST3/Release` | Installer goes in `docker/` first. Image is ~5 GB. Configures, builds, validates and runs ctest |
| B. Linux + SDK | `. ~/maschine-plus-sdk/environment-setup-*`, `cmake --preset maschine-plus`, `cmake --build --preset maschine-plus` | `build/maschine-plus` | Best fit for CI |
| C. On the device | `cmake --preset host && cmake --build --preset host` under `/data` | `build/host` | Developer image (USB boot). ~2 min. `-j 2` if the compiler is "Killed" (out of memory) |
| D. Ubuntu 22.04 without the SDK | `host` preset | `build/host` | Right glibc, but other library versions can differ from the device (LAB:1172). Needs CMake >= 3.25 (EX/README.md:163), newer than 22.04's own package as far as we know |

Sources: EX/README.md:47-120, LAB:1938-2118.

**For this PC, use route A** with the x86-64 installer already in `downloads/maschine-plus-2.4.0/`. NI states it tried the container on an Apple-silicon Mac only (LAB:2120), so expect to be the first to test the Windows path. Two Windows traps are already handled:

- `.gitattributes` forces LF on the container's scripts. Leave git's line-ending conversion alone (LAB:2115).
- The VST3 SDK is baked into the image, because git clones into a Windows-shared folder fail with "Stale file handle" (EX/docker/Dockerfile:32-35). If you change `GIT_TAG` in `cmake/Vst3Sdk.cmake`, change `VST3SDK_TAG` too and rebuild the image.

Offline: `-DFETCHCONTENT_SOURCE_DIR_VST3SDK=<checkout>` with submodules `base cmake pluginterfaces public.sdk` (EX/README.md:242-246).

### What the CMake does, and why

- **`Vst3Sdk.cmake`** turns off VSTGUI, the SDK examples and the `~/.vst3` link. It also overrides two SDK functions that misread Yocto's `CROSS_COMPILE` variable: the strip step and the bundle's architecture folder name. Re-check both overrides when the SDK version changes (34-48).
- **`TargetLauncher.cmake`** solves a cross-build problem. The validator is built for the device and names the device's loader path, so it will not start on a desktop. On an x86-64 build machine the sysroot's own loader starts it, so the tests run against the *device's* glibc and libstdc++ (7-23). On ARM64, QEMU does this in the container. A bare ARM64 Linux build skips validation.
- **`lab_add_plugin(<Target> VERSION x.y.z <sources>)`** builds the bundle, writes `moduleinfo.json` and runs the validator. **A failed validator test fails the build** (EX/cmake/AddPlugin.cmake:9-12). Maschine loads a bundle without `moduleinfo.json` (LAB:2087).
- `-fno-math-errno` is set so `sqrt` and `exp` can inline. `-ffast-math` is *not* used (AddPlugin.cmake:24-27).

Use your own bundle and `.so` base name consistently: the `.so` is named like the bundle (VST:33).

## 4. How the example code is layered

| Layer | Files | Depends on VST3? |
|---|---|---|
| DSP blocks | `common/dsp/*.h` (`lab_dsp`, header-only): ladder, saw, ADSR, delay line, all-pass, half-band, smoothers, denormal guard | **No** (EX/common/CMakeLists.txt:6-10) |
| Engines | `plugins/spur/SpurEngine.*`, `plugins/zacken/ZackenEngine.*`, `ZackenVoice.*`, `ZackenChorus.h` | **No.** They include only `dsp/` headers and take a plain `Settings` struct |
| Parameter table | `common/vst/ParamTable.*`, `<Name>Params.h` | Barely: `TChar` strings and `ParamID`. The scaling, formatting and parsing code is plain C++ |
| State | `common/vst/State.*` | Yes, but only `IBStream` |
| Base class | `common/vst/ParamEffect.*`, derives from `SingleComponentEffect` | Yes |
| Glue | `plugins/*/<Name>Plugin.cpp`: buses, events, `process()`, factory, class ID | Yes |

The engine interface is the porting boundary:

```cpp
void prepare(double sampleRate);      // the only method that allocates
void reset();
void setSettings(const Settings &);   // physical units, once per block
void process(inL, inR, outL, outR, frames);                          // Spur
void noteOn/noteOff/pressure(...);  bool render(left, right, frames);  // Zacken
```

(EX/plugins/spur/SpurEngine.h:60-77, EX/plugins/zacken/ZackenEngine.h:47-71)

One VST3 idea does leak into Zacken: `noteId`, with -1 meaning "match by pitch". It is a plain `int`, so a MIDI-style host just passes -1.

### Portability to MPC

The MPC plug-in builder SDK targets a **VST 2.4 binary interface on ARM**, 32-bit and 64-bit (`vendor/mpc-plugin-builder-sdk/docs/overview.md:13-14`, `docs/building.md:71-79`). So:

- **Binaries:** not interchangeable. Both the CPU and the plug-in interface differ.
- **DSP and engines:** portable source. `Float4` uses the GCC/Clang vector extension and is documented to build for x86-64 and ARM64 (EX/common/dsp/Simd.h:8-11). Unknown: 32-bit ARM was not tested by any source here.
- **Denormals:** `ScopedFlushDenormals` does nothing without SSE (EX/common/dsp/Denormals.h:20-32). An ARM port needs its own version.
- **Language level:** these files are C++20, while the MPC SDK's documented commands use `-std=c++17` (`docs/building.md:72, 82`). Raise the flag or make small edits.
- **Glue, parameter wrapper, state, UI and packaging:** rewrite for each host.

Inference: to ship on both, keep `Engine` + `Settings` + a host-neutral parameter table in one library, with two thin wrappers.

## 5. Parameters and knob pages

**Host rule:** Maschine shows parameters in the plug-in's own order, eight to a page (VST:11-12). Parameter order *is* the UI design, so put the eight playable ones first. Named, grouped pages need NKS, which is open only through NI's partner program (LAB:1927-1936).

**The example model** (EX/common/vst/ParamTable.h): one static table row per parameter, holding title, short title, units, scale, display, min, max and default.

- Row index = VST3 parameter ID. Append only. Never reorder or remove, because saved states and automation refer to the ID (28-30).
- Scales: `Linear`, `Exponential` (frequencies, times), `Squared` (gains shown in dB).
- Displays: `Percent`, `Frequency`, `Time`, `Milliseconds`, `Decibels`. The formatted text includes its unit.
- Text conversion works in both directions and for *any* value, not only the current one. This matters because the MCP tools can then set the parameter by display text. Plug-ins that format only their current value must be set by 0-1 value instead (MCP:129-148).

**Limits of the example framework to fix before reusing it:**

- **32 parameters maximum, guarded only by `assert`** (ParamEffect.h:43, ParamEffect.cpp:21). Inference: a Release build normally defines `NDEBUG`, so a 33rd row would write past the array silently. Raise `kMaxParams`, or replace the assert with a `static_assert`.
- **No stepped or list parameters.** `stepCount` is hard-coded to 0 and there is no enum display (ParamEffect.cpp:33-34). Switches and mode selectors need an extension. MCP expects step k of n at k/n (MCP:146).
- **Not sample-accurate.** Only the last automation point in each block is used; the engines smooth instead (ParamEffect.h:49-51).
- **No units and no program list.** Everything is under `kRootUnitId`.
- **The Python measurement scripts duplicate the ranges** (`NORMALIZE` in `EX/tools/measure_*.py`). Change both together.

Custom on-screen panel: possible through Custom Resources (a Lua page, a stylesheet and pictures on the card), without changing the plug-in. The example covers the first eight parameters and has to be re-merged for each Maschine version (LAB:2184-2401).

## 6. State and presets

**State layout** (EX/common/vst/State.h:13-28), little-endian: `magic[4]`, `uint32 version`, `uint32 count`, then `count` x (`uint32 id`, `float64 normalized`).

- Unknown IDs are skipped and missing IDs keep their defaults, so *adding* a parameter needs no version bump.
- Bump `stateVersion` and override `migrateState()` only when a stored value changes meaning, such as a new range. Values are stored normalized, so a range change silently changes old projects if you skip this.
- A state from a newer version is refused, and the plug-in keeps its current values (ParamEffect.cpp:60-73).

**Presets on the device:**

- Maschine's browser has no presets for a card plug-in. It reads neither `.vstpreset` files nor VST3 program lists (VST:122-127).
- **Conflict in the sources:** the build pages say "If you copied presets, switch Maschine+ off and on again: Maschine reads new presets when it starts" (LAB:2009, 2148), but never say which presets or where they go. Inference: this means Maschine's own saved sounds. Unknown until tried.
- **Workaround:** set up the plug-in, then save the *sound* (`.mxsnd`). Over MCP: `add_plugin`, `set_parameters`, `save_sound {"path": ".../User Content/<Product>/<name>.mxsnd"}`. It appears in the user section under Sounds (VST:161-177).
- `.vstpreset` content is what Maschine stores as a VST3's state, so converting is a file operation (VST:125-126). No source provides a converter.
- `scripts/vst3_programs.py` in the skill lists a plug-in's program lists. It runs on the device.

## 7. Host behaviour

Stated by the sources:

- Maschine+ sends **polyphonic pressure for each pad** to plug-ins; see "Polyphonic pressure" below (EX/README.md:190).
- Instruments and effects are sorted by the factory sub-category: `"Instrument|Synth"`, `"Fx|Delay"`. The menu groups by vendor (EX/plugins/*/*Plugin.cpp, factory block; LAB:1894).
- Plug-ins are told apart by class ID. Two with the same ID cannot both be installed, so generate a new one when copying (ZackenPlugin.cpp:27-29).
- Custom VSTs OFF removes the card's plug-ins from the menu at once. Inserting or removing the card while ON reloads the descriptors (VST:73-74).

What the example code defends against. This is sound VST3 practice, not proof that Maschine does it:

- `process()` with zero samples, only to deliver parameters.
- Blocks longer than announced, or no input bus (SpurPlugin.cpp:95-124).
- Mono input into a stereo effect (SpurPlugin.cpp:49-58).
- `setState()` on the UI thread while `process()` runs, hence atomic parameter values (ParamEffect.h:24-26).
- Notes with and without note IDs.

Other points:

- Zacken delays its output by about 17 samples at 48 kHz and deliberately reports no latency (ZackenPlugin.cpp:7-8).
- Zacken sets silence flags when idle, and Spur reports its tail with `getTailSamples()`.

Unknown: whether Maschine uses silence flags, tail length or latency compensation; whether it sends note IDs, tempo/transport (`ProcessContext`), sidechain or multiple outputs to a custom VST; whether bus layouts other than stereo work. The example plug-ins use none of tempo, sidechain or multi-out, so test with a logging plug-in before designing around them.

### Polyphonic pressure (pad aftertouch)

- **Documented:** pads to custom VST3. It arrives in the block's event list as `Event::kPolyPressureEvent`, with `pitch`, `noteId` and `pressure` 0-1 (ZackenPlugin.cpp:137-139). Zacken opens its filter with it (ZackenVoice.cpp:45). Match by pitch when `noteId` is -1.
- **Test offline:** `vst3render --pressure` sends the same event (EX/tools/vst3render/vst3render.cpp:22, 467-469).
- **MIDI out:** the manual says a Sound sends pattern notes, pad hits and its MIDI automation tracks. It does not list aftertouch (MAN:474-484). Inference: do not count on stock Maschine sending pad pressure; check with a MIDI monitor.
- **MIDI in:** "all MIDI data" on active inputs goes to the focused Sound (MAN:468), with no word on aftertouch. Unknown: whether it reaches a plug-in.
- **Unknown, no source mentions any of these:** pressure into Maschine's internal or factory synths; recording it in patterns; how often it is sent; whether VST2 plug-ins get it.
- Inference, untested: a custom VST3 could forward pad pressure to MIDI out through the ALSA sequencer, since `ni-maschine` is in group `audio` (SYS:828-831). Hand events to a separate non-real-time thread; do not write MIDI from `process()`. Unknown: whether the port is free while Maschine runs.
- **MPC:** its host passes polyphonic aftertouch to VST2 instruments (`vendor/mpc-sdk/features/code/plugins/docs/host-behaviour.md:100-102`), but the plug-in SDK's `isAftertouch()` matches channel pressure (0xD0) only, so decode status 0xA0 yourself (`vendor/mpc-plugin-builder-sdk/framework/mpc_plugin.h:134`).

## 8. Scan and validation

Two separate gates:

1. **Build time:** Steinberg's validator. Covers block sizes, sample rates, state and bus layouts. Good output: `Result: 47 tests passed, 0 tests failed` (LAB:1981-1984).
2. **On the device:** RESCAN runs `ni-plugin-info -s -j <dir> <plug-in>` in a separate process for each new or changed plug-in (VST:53-57).

Scan facts:

- Writes one JSON descriptor per plug-in plus `.scan-state` into `VST/.descriptors/`. Any other `*.json` there is deleted (SYS:1176).
- "Changed" means the size or mtime of the `.so` (VST:56-57). Previously failed plug-ins are retried (SYS:1176). Inference: editing only `Contents/Resources` does not trigger a rescan.
- Names starting with `.` are ignored. One level of vendor folder is allowed for VST3 bundles (VST:35, 42). Unknown: for VST2.
- A changed plug-in needs no Maschine restart after RESCAN. A newly added one does: on 2.4.0 a new plug-in was in LIST after RESCAN (`scanFailed` false) but did not appear in the browser until Maschine was restarted (seen 2026-12-17). A scan started over SSH or D-Bus is only picked up at the next RESCAN or restart (VST:59, SYS:1782).
- LIST shows every plug-in found, and the reason for each failure.

Ways to trigger it:

```bash
# device UI: Settings > SYSTEM > ADVANCED > Custom VSTs > RESCAN, then LIST
# MCP:       rescan_custom_vsts, list_custom_vsts      (the feature must be ON)
ni-system-tools-cli vst scan "/run/media/mmcblk0p1/Native Instruments/VST"     # root, over SSH
mkdir -p /tmp/s && ni-plugin-info -s -j /tmp/s "<bundle>"                      # one plug-in, full output
```

`ni-plugin-info` is also on the developer image (DEV/SKILL.md:100-101), so you can test scanning there, although Maschine itself is not on that image.

## 9. CPU budget and real-time rules

| Setup | Time per 128-frame block |
|---|---|
| 44.1 kHz (Maschine's setting) | 2.90 ms |
| 48 kHz | 2.67 ms |
| 96 kHz | 1.33 ms |

(128 / rate. NI gives 2.9 ms at DEV/references/audio.md:17.)

- That budget covers the *whole project*, not your plug-in. Maschine runs its engine on four threads: the ALSA thread at FIFO 85 and three workers at FIFO 84 (hardware-and-kernel.md, "Real-time setup").
- Inference: one instance's `process()` runs on one thread, so a single instance can never use more than one core, whatever the total load.
- NI's guideline for your own audio engine is a worst case "well below 70 %" of the period (audio.md:46-47). No source gives a per-plug-in budget, and **no source publishes the measured CPU cost of Zacken or Spur**. Measure them first as your reference point.
- RT throttling is on: FIFO threads get 95 % of each second (hardware-and-kernel.md, "Real-time setup").

Rules for `process()`:

- No allocation, locks, file, network or terminal I/O (audio.md:42-43). Allocate in `setupProcessing()`, as the examples do.
- **Flush denormals** at the top of `process()` and restore the mode on exit. Decaying filters otherwise cause CPU spikes in silence, and the mode belongs to the host's thread (Denormals.h:12-16).
- Smooth every gain and cutoff. Knobs arrive as steps, once per block or slower (Smoother.h).
- Run control-rate work on a *sample* count, not per block, so output does not depend on the host's block size (SpurEngine.cpp:175-180).

Techniques worth copying:

- Four-lane SIMD: four ladder filters cost about the same as one, so two stereo voices share one filter object (LadderFilter.h, ZackenVoice.h:59-61).
- Sum all voices at 2x rate, then decimate once, so conversion cost does not grow with voice count (ZackenEngine.h:39-44). At 88.2 kHz and above, oversampling is off (ZackenEngine.cpp:45).
- Sleep when silent: an idle Zacken costs almost nothing (ZackenEngine.cpp:228-234).

## 10. Testing tools

| Tool | Use | Where |
|---|---|---|
| `validator` | VST3 conformance; runs in every build | build machine or device |
| `ctest --preset <preset>` | Unit tests of `common/` only, not of the plug-ins | build machine or device |
| `vst3render` | Offline host: plug-in chain, notes, timed parameters, pressure, presets, WAV out. Exit status 2 on NaN/inf | either |
| `measure_zacken.py`, `measure_spur.py` | Regression checks on rendered audio: aliasing, clicks, voice stealing, stability, rate and block-size independence, note-off matching, loop decay. Needs numpy; exit 1 on failure | build machine |
| `get_performance` (MCP) | Engine CPU load and overload count, in a real project | device |

For a test engineer, the `measure_*.py` scripts are the most useful part of the repo: a pass/fail audio test bench to copy for your own DSP. Two checks to keep for any plug-in: blocks of 16 and 1024 frames match block 128 to below -100 dBFS, and band levels agree within 1 dB at 44.1, 48 and 96 kHz (measure_zacken.py:233-256).

The images have no numpy (audio.md:31). The container image installs it (EX/docker/Dockerfile:21), so run the scripts there, with two options: `--build build/docker` (the default is `build/maschine-plus`) and, for any cross build, `--launcher` with the sysroot's loader (exact text at measure_zacken.py:7-12).

**Benchmark on the device.** The README's command leaves the rate at `vst3render`'s 48 kHz default. Add `--rate 44100` to match Maschine:

```bash
tar -C build/docker -cf - bin/Release/vst3render VST3/Release/Zacken.vst3 | \
  ssh root@maschine-plus.local 'mkdir -p /tmp/zacken && tar -C /tmp/zacken -xf -'
ssh root@maschine-plus.local 'cd /tmp/zacken && bin/Release/vst3render --out out.wav --seconds 10 \
  --rate 44100 --block 128 --bench --plugin VST3/Release/Zacken.vst3 \
  --notes "48:0:9:1,55:0:9:1,60:0:9:1,64:0:9:1,67:0:9:1,72:0:9:1,76:0:9:1,79:0:9:1"; rm -r /tmp/zacken'
```

`--bench` prints average load as a share of one core and the slowest block. It counts *thread CPU time* (vst3render.cpp:302-310), so it excludes preemption: it measures your code's cost, not whether the deadline is met under Maschine. Use `get_performance` for that.

PowerShell caution: before PowerShell 7.4, piping `tar` into `ssh` corrupts binary data. Use Git Bash or WSL for these commands. (General knowledge, not from the sources.)

## 11. Install and debug loop

```bash
# 1. build and validate (on Windows, run this line in PowerShell as: docker run --rm -v "${PWD}:/src" maschine-plus-sdk)
docker run --rm -v "$PWD":/src maschine-plus-sdk

# 2. copy (SSH Access on; the release image has no rsync)
tar -C build/docker/VST3/Release -cf - MyPlug.vst3 | ssh root@maschine-plus.local \
  'mkdir -p "/run/media/mmcblk0p1/Native Instruments/VST" &&
   tar -o -C "/run/media/mmcblk0p1/Native Instruments/VST" -xf - && sync'

# 3. RESCAN, then LIST (device buttons, or MCP)
# 4. load it in a sound, then watch the log
ssh root@maschine-plus.local 'journalctl -u maschine -f' | grep -i -E 'plugin|vst|descriptor'
```

- **Before step 2, remove the plug-in from the open project.** Its code is mapped from the card. Inference: replacing a loaded `.so` can crash Maschine, or leave the old build running. The sources do not describe replacing a loaded plug-in. Restart Maschine if a new build seems to have no effect.
- The card is mounted `sync`, at about 1 MB/s. For large copies, remount it `async` during the transfer and back to `sync` afterwards (VST:44-48).
- **With MCP on**, an agent can do steps 3-4: `rescan_custom_vsts`, `add_plugin`, `get_parameters`, `set_parameters`, `get_hardware_screenshot`, `get_performance`, plus `export_audio` to get a WAV to measure (LAB:1741-1817). MCP has no password, so switch it off afterwards (LAB:506).
- **Maschine's own log** has more context than the journal: `/home/ni-maschine/.local/share/Native Instruments/Maschine 3.log` (VST:201-202). Inference: `/home` persists, so unlike the RAM journal it may survive a reset.
- **Debuggers:** the release image has none (DEV/references/debugging.md:8). Reproduce in `vst3render` on the developer image, which has gdb, valgrind and perf. Note that the build strips the plug-in (Vst3Sdk.cmake:39-42), so disable that step for a symbol build.
- **Plug-in data files:** inside the bundle (`Contents/Resources`) is simplest. Otherwise use `/home/ni-maschine/...`, owned by `ni-maschine` (957 MB in total), or `/ni/data/<Vendor>/...` with a link from home (~3.9 GB free). Fixed system paths such as `/usr/share/<Vendor>` are not supported (VST:80-107).

## 12. Failure modes

| Symptom | Likely cause and check | Source |
|---|---|---|
| Not in LIST | Wrong folder, or name starts with `.`; run `ni-plugin-info` by hand; `journalctl -u ni-tools`; `"failure"` in `.scan-state` | VST:185, LAB:2175 |
| In LIST, not in the menu | Feature off or device locked; stale descriptor. RESCAN again or restart | VST:186 |
| In the menu, does not load | Log has `Create VST3 module failed`. **Maschine drops the reason**, so test with the dlopen command below | VST:187, 203-204 |
| dlopen passes, Maschine fails | A library found only through `LD_LIBRARY_PATH` or `VST/lib` | VST:209-210 |
| `GLIBC_2.3x not found` | Built on too new a distribution (Debian 12, Ubuntu 24.04) | LAB:774 |
| SIGILL (Inference) | AVX or `-march=native` code | section 2 |
| **Maschine crashes (SIGBUS) when the card is removed or USB storage mode starts** | Plug-in code is mapped from the card. Known limit: unload card plug-ins first | VST:214-216 |
| Loads, but no presets or runs in demo mode | Data folder missing, wrong owner, or licence entry needs a GUI. Copy the registration file from a desktop install | VST:156-159, 188 |
| Build stops at the validator | Its output names the failing test | LAB:2022 |
| Container finds no presets | The project folder is not shared with Docker's VM | LAB:2111 |
| CMake finds no toolchain | SDK environment not loaded: `echo $OECORE_NATIVE_SYSROOT` | LAB:2156 |

```bash
ssh root@maschine-plus.local 'python3 -c "import ctypes;ctypes.CDLL(\"/run/media/mmcblk0p1/Native Instruments/VST/MyPlug.vst3/Contents/x86_64-linux/MyPlug.so\");print(\"ok\")"'
ssh root@maschine-plus.local 'grep -c MyPlug.so /proc/$(pidof maschine-headless)/maps'   # non-zero: loaded
```

## 13. VST2 status

- **Hosted:** yes. Maschine+ loads Linux x86-64 VST2 from the same folder, as a plain `.so` (LAB:527, 576; VST:34).
- **Weaker parameter support:** VST2 plug-ins report only the current value's text, so MCP cannot set them by display text on Maschine 3.7.3 (MCP:129-130, 221-222).
- **No build support:** NI's examples, validator and `vst3render` are VST3 only, and the fetched Steinberg SDK is used only for VST3.
- **Licensing:** the MPC SDK's docs say Steinberg stopped licensing the VST2 SDK in 2018 and use a clean-room ABI header instead (`vendor/mpc-plugin-builder-sdk/docs/faq-and-legal.md:31`).
- **MPC angle:** since MPC also uses the VST 2.4 interface, one VST2 wrapper built for x86-64 and ARM might serve both. Inference: untested, and Maschine's VST2 host behaviour is undocumented here.
- **Recommendation:** write VST3 for Maschine+. Use VST2 only to run existing plug-ins, or as a deliberate experiment in sharing a wrapper with MPC.

## 14. Starting your own plug-in

Steps (EX/README.md:219-232):

1. `plugins/<name>/CMakeLists.txt` calling `lab_add_plugin`, plus an `add_subdirectory` line in the root file.
2. A `ParamSpec` table, with the first eight rows as the main knob page.
3. A class derived from `ParamEffect` that adds buses and `process()`.
4. A **new random class ID**, and your own vendor, name and four-character state magic.

Licence: the repo and the VST3 SDK are MIT. Ship the SDK's notice inside the bundle, as NI does in `Contents/Resources/THIRD-PARTY-NOTICES.txt` (EX/THIRD-PARTY-NOTICES.txt:11-12).

## 15. Open questions to settle on the device

1. CPU cost of Zacken (8 voices) and Spur at 44.1 kHz / 128.
2. Whether tempo and transport, note IDs, sidechain, multi-out and latency compensation reach a custom VST.
3. What happens on RESCAN when a loaded plug-in's `.so` has changed.
4. Whether a custom plug-in can run from internal storage. The Reflasher page mentions "plug-ins moved to internal storage" (LAB:1223), and factory ones live in `/ni/plugins/vst` (SYS:957-959), but no source gives a procedure. It would avoid the SIGBUS problem.
5. The polyphonic-pressure unknowns in section 7. Start with a plug-in that logs events.
6. What "copied presets" means on the build pages (section 6).
