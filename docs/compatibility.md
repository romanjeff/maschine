Sources: `docs/maschine-plus/*.md`, `docs/mpc/*.md`, `docs/sources/*.txt`, and code in `vendor/` (`maschine-plus-sdk-examples`, `mpc-plugin-builder-sdk`, `mpc-sdk`, `native-instruments-claude`, `AkaiMCP`, `mpc-mcp`, `mpc-addin-remote`, `mpc-bridge`), plus local compile tests (section 4). Date: 2026-12-16.

# Maschine+ Lab and MPC: how cross-compatible are user-developed tools?

Citation shorthand (relative to the project root; `:n` = line):

| Tag | Path |
|---|---|
| `EX/` | `vendor/maschine-plus-sdk-examples/` |
| `SDK/` | `vendor/mpc-plugin-builder-sdk/` |
| `HC` | `vendor/mpc-plugin-builder-sdk/docs/host-contract.md` |
| `HOST` | `vendor/mpc-sdk/features/code/plugins/docs/host-behaviour.md` |
| `VST:` / `MCPS:` | `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-vst/SKILL.md` / `.../maschine-plus-mcp/SKILL.md` |
| `LAB:` / `FAQ:` | `docs/sources/maschine-plus-lab.txt` / `docs/sources/mpc-enhancements-faq.txt` |

"Tested here" = compiled on this PC, nothing run on an MPC or a Maschine+. "General knowledge" = not backed by a local source.

## 1. Direct answer

**No finished artifact moves between the two, apart from plain content (WAV, MIDI files). Plug-in source can be shared, and it is the only code worth sharing.**

- **Binaries: never.** Maschine+ is x86-64 (VST:40); standalone MPCs are 32-bit or 64-bit ARM (`SDK/docs/building.md:71-79`). MPC desktop needs Windows or macOS binaries.
- **DSP source: yes, nearly unchanged.** NI's two example engines compile for both MPC CPUs, and all eight MPC SDK example plug-ins compile for Maschine+'s CPU, all with no source edits (section 4).
- **One VST2 source can produce a plug-in for each device**, as three separate binaries. The build side is shown here. NI states that Maschine+ runs VST2 plug-ins (LAB:527, 576), but whether it loads *these* builds is Unknown, and NI's worked examples are VST3 only.
- **UI, Lua, presets, launchers: rewrite.** Same ideas, unrelated formats.
- **MCP: same protocol, nothing else shared.** Maschine+ has an official song-level server on the device. MPC has only community servers, none with a tool that edits notes in the live song. (MPC's official Lua API can create and edit notes; nobody here has an MCP server on top of it.)
- **Common ownership has not produced a common SDK.** The copyright lines read inMusic NI GmbH (`EX/LICENSE.txt`) and inMusic Brands, Inc. (`SDK/LICENSE`). Neither SDK targets the other device. Both being MIT is the practical benefit.

## 2. By artifact type

| Artifact | Binary / file as-is | Source | Concept | Blocking reason | Work to port |
|---|---|---|---|---|---|
| **Compiled plug-in** | No | n/a | n/a | CPU architecture; also VST3 versus VST2 for NI's examples | Rebuild per target |
| **Plug-in DSP source** | n/a | **Yes** | Yes | None hard. Denormals, 32-bit ARM speed and tuning need care (section 4) | Hours |
| **Plug-in wrapper, VST2** | No | **Likely** | Yes | Compiles and links for both; loading on Maschine+ is Unknown | Hours, then device testing |
| **Plug-in wrapper, VST3** | No | Standalone MPC: No. MPC desktop: likely | Yes | Standalone hosts "opt-in VST2 only" (`vendor/mpc-sdk/docs/mpc-models.md:271, 308`); the manifest format is always `"vst2"` for now (`SDK/docs/plugin-folder-format.md`, "plugin.json"). MPC desktop does host VST3 (`mpc-models.md:245`) | Write a second, thin wrapper for standalone |
| **Parameters** | n/a | Partly | Yes | Two table formats. NI: numeric ID, 32 at most, no stepped type. MPC: string id, has int/bool/choice | Own neutral table, two adapters |
| **Saved state** | No | Partly | Yes | Different chunk layouts (section 5) | Small converter; both layouts are documented |
| **Presets** | No | No | Yes | `.xpl` or built-in programs on MPC; `.mxsnd` sounds on Maschine+, whose browser shows no presets for card plug-ins (VST:122) | Keep presets as neutral data, generate each form |
| **Plug-in UI** | No | No | Partly | JSON skins on a 1280 x 800 touchscreen versus eight knobs per page, or a Lua page | Redesign |
| **Lua scripts** | No | Pure-Lua helpers only | Weak | Both are Lua 5.4, but `NI.*` UI code versus `mpc.*` controller drivers; MPC removes `io`, `os`, `coroutine`, `utf8` | Rewrite |
| **MCP client / agent** | **Yes** (the client itself) | Yes | Yes | Tool names, arguments and song model differ | Adapter per device |
| **Agent skills** | No | Prose partly | Yes | Skills name device tools and paths. Music knowledge is neutral | Split device part from music part |
| **Standalone app / launcher** | No | Partly | Yes | CPU, displays, input devices, start mechanism, privileges | Abstract display, input, audio; new packaging |
| **Project files** | No | n/a | Partly | `.mxprj` versus `.xpj`; no converter in any source | Build a lossy converter, or re-create through MCP |
| **Patterns / notes** | Through `.mid` (import path on Maschine+ Unknown) | Yes | **Yes** | Containers differ; the tick grid is the same, 960 per quarter | Small script |
| **Samples** | **Yes**, WAV | n/a | Yes | Program and kit mapping does not transfer | Copy; rebuild the mapping |
| **Controller / screen use** | No | No | Yes | Unrelated protocols and USB devices | Separate back ends |

Sources: `docs/maschine-plus/plugins.md` sections 4-7; `docs/maschine-plus/ui-lua.md`; `docs/mpc/plugin-sdk.md` sections 7-13; `docs/mpc/integration-and-mcp.md` sections 2-6. Ticks: MCPS:78 and `vendor/mpc-sdk/features/formats/patterns/docs/file-format.md:10`. WAV: `docs/sources/manual_working-with-maschine-.txt:622`. MPC's reduced Lua: `vendor/mpc-sdk/features/code/midi-controller-scripts/docs/lua-environment.md:25-28`.

**MPC desktop is a separate case.** The SDK also builds macOS and Windows plug-ins for the MPC software (`SDK/docs/building.md:28-41`). It also hosts ordinary VST2 and VST3 plug-ins (`vendor/mpc-sdk/docs/mpc-models.md:245, 271`). Inference: NI's VST3 examples, rebuilt for Windows or macOS with the Steinberg SDK, could run there with no VST2 wrapper. Not tried. A Windows x86-64 DLL still does not load on Maschine+, which takes Linux builds only (VST:40).

## 3. VST2 on both: same API, not the same binary

VST2 is a C struct (`AEffect`) and a dispatcher function. The struct holds pointers and `intptr_t` fields (`SDK/framework/mpc_vst2_abi.h:29, 51-76`), so even its *layout* differs between 32-bit and 64-bit builds. "Both load VST2" is a statement about source code.

That Maschine+ hosts VST2 at all is official, not a guess: LAB:527 and 576, VST:10 and 34. The system also sets `NI_VST2_DIR=/ni/plugins/vst/` (`docs/sources/the-maschine-plus-system.txt:723`). Inference: NI's own factory plug-ins use that host too. What NI does not document is the host's behaviour, hence the Unknowns below.

| Check | MPC | Maschine+ | Verdict |
|---|---|---|---|
| File | ARM ELF `.so` in a folder with `plugin.json` | x86-64 ELF `.so`, plain file in `Native Instruments/VST` (VST:34) | Package separately |
| Entry point | `VSTPluginMain` (`SDK/framework/mpc_plugin.h:1117-1119`) | Not stated. Inference: the standard name is expected | Probably fine; **Unknown** |
| Plug-in's own files | `mpc::contentPath()` finds the folder that holds `plugin.json` | No manifest. For `.../Native Instruments/VST/Foo.so` the fallback steps out of `VST`, giving `Native Instruments/Content` (`SDK/framework/mpc_resources.h`, `computePluginFolder`) | **Not portable as is**: the path is wrong and shared by all such plug-ins. Embed data, or use a folder of your own. The eight SDK examples load no files |
| Host handshake | The wrapper returns null if the host answers 0 to `audioMasterVersion` (`:1104-1105`) | Unknown, but any VST 2.x host answers non-zero (general knowledge) | Low risk |
| Discovery | Reads `plugin.json`, does not open the library (HOST, "Discovery") | Runs the plug-in in `ni-plugin-info`, a separate process (VST:53-57) | Constructor must be cheap and need no host |
| Editor | None; `HasEditor` clear (`:1085`) | GUI never opened (LAB:1885) | Match |
| glibc | 2.39; SDK builds against 2.31 (`SDK/docs/faq-and-legal.md:35`) | 2.35 or older (LAB:576) | **Build everything against 2.31** |
| C++ runtime | Static (`SDK/docs/building.md:63`) | NI's examples link `libstdc++` dynamically (`EX/README.md:133`) | Static suits both |
| MIDI to instruments | Notes, CC, bend, poly and channel pressure, program change (HOST, "MIDI"); sysex too (HC:48), but the framework drops it (`mpc_plugin.h:565`) | Unknown for VST2. Poly pressure is documented only for NI's VST3 example | **Test first** |
| MIDI to effects / from plug-ins | None / discarded (HOST, "MIDI") | Unknown | Do not rely on either |
| Parameter text | Asked from the plug-in, then drawn by MPC; the unit label is not appended (HC, "Parameters") | VST2 plug-ins report only the current value's text, so agents must set them by 0-1 value (MCPS:129-138) | Works, worse for MCP |
| MPE setup | Private `'MPEs'` vendor call (`SDK/framework/mpc_mpe.h:16-24`) | Inference: never called | Harmless; user sets MPE by hand |

**Licensing**

- `mpc_vst2_abi.h` is MIT and states that it contains no Steinberg SDK code (`:3-9`). The SDK's docs say Steinberg stopped licensing the VST2 SDK in 2018 (`SDK/docs/faq-and-legal.md:31`).
- The MIT terms do not restrict use to MPC, so using the header for a Maschine+ build is allowed if the notice is kept (`SDK/LICENSE`).
- That is inMusic's position on a clean-room header, not legal advice. "VST" remains a Steinberg trademark. For private use the risk is small (Inference); get advice before selling.
- VST3 has no such question: SDK 3.8.1 is MIT (`EX/THIRD-PARTY-NOTICES.txt`).

**Conclusion.** One VST2 source for both is technically plausible and a cheap experiment. It is the weaker long-term route on Maschine+: NI's examples, validator and `vst3render` are VST3 only (`docs/maschine-plus/plugins.md` section 13), and VST2 loses display-text control over MCP.

## 4. What was compiled, and the hazards found

### Tested here

Zig 0.17.1 on Windows, the flags from `SDK/docs/building.md:71-79`, output outside `vendor/`. Third target: `-target x86_64-linux-gnu.2.31 -mcpu=goldmont`.

| Source | arm32 (Cortex-A17) | arm64 (Cortex-A55) | x86-64 (Goldmont) |
|---|---|---|---|
| NI `SpurEngine`, `ZackenEngine`, `ZackenVoice` (objects), as C++17 and C++20 | OK, no warnings | OK | OK |
| All 8 MPC SDK examples (linked `.so`, C++17) | OK, no warnings | OK | OK |
| Experiment: NI's Zacken engine in a 40-line `mpc::Plugin` subclass (linked `.so`) | OK | OK | OK |

Every `.so` exports only `VSTPluginMain`, needs at most `GLIBC_2.27`, and depends only on libc, libm, libpthread, libdl and the loader. The eight x86-64 examples contain no AVX (`ymm`) instructions. So the Zig route that `docs/mpc/plugin-sdk.md` section 13 listed as untried does build, and NI's `cxx_std_20` requirement (`EX/common/CMakeLists.txt:10`) is not needed by the engines. It is needed by the VST3 layer, which uses `std::span` (`EX/common/vst/ParamEffect.h:13`).

The x86-64 experiment was also run once in WSL under a minimal VST2 host: it instantiated, played a note, and gave identical output for 128- and 512-frame blocks. Sending `0xA0` changed the output level slightly (RMS 0.03886 to 0.03865), so the event reached the engine. Whether the filter moved as intended was not verified. This says nothing about Maschine+'s own host. The ARM builds were not run.

The C++17 rows of the table, the exported symbols, glibc versions, library lists and the AVX count were reproduced in a second, separate build on the same PC. The 40-line experiment and the WSL run were not repeated. NI's own comment claims only x86-64 and ARM64 for its vector type (`EX/common/dsp/Simd.h:8-10`); 32-bit ARM rests on this test alone.

Not tested: the VST3 layer on ARM (pointless for MPC), CPU load, and sound on either device.

### Hazards

| Hazard | Evidence | What to do |
|---|---|---|
| **Header name collision on Windows and macOS** | Both repos use a `dsp/` include folder. `dsp/Smoother.h` (NI) and `dsp/smoother.h` (MPC) are one name on a case-insensitive disk. With the MPC path first, the Zacken build **failed** with `no type named 'Smoother'` | NI's `common` before `SDK/framework` fixed it. Better: copy what you need under unique folder names |
| **Denormals** | NI's `ScopedFlushDenormals` is an empty object without SSE (`EX/common/dsp/Denormals.h:20-32`). MPC's `ScopedDenormalsOff` handles arm32, arm64 and SSE (`SDK/framework/mpc_plugin.h:74-116`) and wraps `process()` (`:581`). 64-bit MPCs do not flush for you (`SDK/docs/host-contract.md:16`) | Reuse the MPC class everywhere, in the wrapper |
| **SIMD** | No SIMD arithmetic intrinsics in either DSP folder. The one SSE include is NI's `Denormals.h` (`<xmmintrin.h>`, behind `#if defined(__SSE__)`), for the control register only. NI uses a 16-byte compiler vector type (`EX/common/dsp/Simd.h:8-11`), so it needs GCC or Clang, not MSVC | Keep that style; avoid intrinsics |
| **32-bit ARM has no vector divide** | Zacken's filter divides four lanes per step (`EX/common/dsp/Saturation.h:21-27`). The generated code uses vector `fdiv v.4s` on arm64 and `divps` on x86, but only scalar `vdiv.f32` on arm32 (`ZackenVoice.cpp`: 2 vector divides against 26 scalar ones). NI's "four lanes cost about as much as one" (`EX/common/dsp/LadderFilter.h`) is therefore not safe to assume there | Measure; replace the divide if it matters |
| **AVX** | Goldmont has none (`docs/maschine-plus/platform.md` section 2) | Never `-march=native` |
| **Fused multiply-add** | `ZackenVoice` contains FMA instructions on both ARM targets and none on x86-64 | Do not compare audio bit for bit across targets; use a tolerance (say -100 dBFS) |
| **CPU budget** | MPC advice: under 15 % of a 128-frame block on the A17 (`SDK/docs/dsp-cookbook.md`, section 1 item 8). NI gives no per-plug-in figure | The A17 sets voice count and oversampling. Make both build-time options |
| **Block size** | MPC: 32-512, may be smaller than announced. Maschine+: 128 default, adjustable | Accept any size from 1; control-rate work counts samples, as NI's engines do (`EX/plugins/zacken/ZackenEngine.cpp:47`) |
| **Sample rate** | MPC: 44.1 kHz live, up to 96 kHz on export (HOST, "Loading"). Conflict: the plug-in SDK says "44100 Hz, fixed" (HC, "Audio format"); handle rate changes. Maschine+: 44.1 kHz default, adjustable (MCPS:111-112) | Derive everything in `prepare()`. Zacken switches oversampling at 88.2 kHz (`ZackenEngine.cpp:45`), so CPU cost and tone can shift with rate |
| **In-place buffers** | MPC passes the same memory for input and output (`SDK/framework/mpc_plugin.h:315-319`). Spur allows it per channel (`EX/plugins/spur/SpurEngine.h`, comment on `process`) | Put it in the core's contract and test it |
| **Stack and alignment** | Some MPC audio threads have 1 MB of stack (`SDK/docs/host-contract.md:102`). `Float4` needs 16-byte alignment, while 32-bit ARM `malloc` guarantees 8 (general knowledge) | Allocate with C++17 `new`, not `malloc`; no big locals |
| **`char` signedness** | Unsigned on ARM Linux, signed on x86 (general knowledge). The MPC wrapper casts MIDI bytes to `uint8_t` (`SDK/framework/mpc_plugin.h:570-571`) | Use `uint8_t` for bytes in your own code |
| **Build tool gap** | `build.py` has ARM and desktop targets but no Linux x86-64 one (`SDK/tools/build.py:76-88`), and the validator expects ARM | Add your own third build step |

## 5. Parameters, pages and state

| | Maschine+ | MPC |
|---|---|---|
| Page size | 8 knobs, in plug-in order (VST:11-12) | 16 sliders or Q-Links by default; skins can regroup (HOST, "Default (generic) UI") |
| MPC Sample | - | 6 knobs, effects only (`SDK/docs/knob-fx.md:34-60`) |
| Parameter 0 | Nothing special documented | Host pushes it to 1.0 or 0.0 and straight back at every prepare (`SDK/docs/host-contract.md:35`) |
| Identity | Numeric ID = table row (`EX/common/vst/ParamTable.h:28-31`) | String `id` for state; index for automation and skins |
| Curves | Linear, Exponential, Squared | Linear, log, skew |
| Steps | None in NI's table: `stepCount` fixed at 0 | Int, Bool, Choice |
| State | magic, version, count, then `u32 id` + `f64 normalized` (`EX/common/vst/State.h:13-28`) | `MPCP`, version, count, then string id + plain + normalized `f32` + extra data (`SDK/framework/mpc_plugin.h:622-647`) |

- **One order can serve both.** Design blocks of eight. Two blocks make one MPC page. Put a harmless level control at index 0, never a trigger, which costs one prime knob on Maschine+. Order is permanent once released.
- **Curves translate exactly.** NI Exponential is MPC log (both `min * (max/min)^v`). NI Squared is MPC skew 0.5, since MPC computes `norm^(1/skew)` (`SDK/framework/mpc_plugin.h:208-211`).
- **State converts** by mapping NI's numeric IDs to MPC's string ids. Go through plain units, not normalized values, unless the ranges are identical.

## 6. Polyphonic aftertouch on both

This is the owner's current goal, so the differences matter:

| | Maschine+ | MPC |
|---|---|---|
| Pad pressure into a plug-in | Custom VST3: yes, `kPolyPressureEvent` (`EX/plugins/zacken/ZackenPlugin.cpp`, `handleEvent`; "Maschine+ sends the pressure of each pad", `ZackenVoice.cpp:45`). VST2: Unknown | Yes, `0xA0` to instruments (HOST, "MIDI"). Decode it yourself: `isAftertouch()` matches only `0xD0` (`SDK/framework/mpc_plugin.h:134`) |
| Pads to a computer, no plug-in involved | Not documented: the manual lists notes, pad hits and MIDI automation as what a Sound sends, no aftertouch (`docs/sources/manual_audio-routing-remote-control-and-macro-controls.txt:474-484`) | Yes, in USB Controller Mode: `A9 note pressure` for each held pad (`vendor/mpc-sdk/features/protocols/controller-mode-midi/docs/pads.md:11`) |
| Out over MIDI from a plug-in | Unknown | No, plug-in MIDI output is discarded |
| In Lua | Unknown (`docs/maschine-plus/ui-lua.md`, "Pad pressure") | No, scripts get no aftertouch (`docs/mpc/integration-and-mcp.md` 3.2) |
| In a pattern file | Unknown | Yes, automation id 131 in `.mpcpattern` (`vendor/mpc-sdk/features/formats/patterns/docs/file-format.md:104`) |

A shared synth core needs a `pressure(note, voiceKey, 0..1)` call. NI's engine has `pressure(pitch, noteId, pressure)`, with `noteId` -1 when the host sends none (`EX/plugins/zacken/ZackenEngine.h:59-67`). The key matters for MPE: with a track's MPE output on, MPC sends per-note pressure as *channel* pressure (`0xD0`) on the note's own channel, not as `0xA0` (HC:52), so an MPC wrapper should handle both and pass the channel as the key. The SDK's `dsp/midi_cc.h` and `dsp/mpe.h` do not handle `0xA0`. Everything that gets pressure *out* of Maschine+ is device-specific and gains nothing from MPC compatibility.

## 7. MCP and agents

| | Maschine+ | MPC |
|---|---|---|
| Server | Official, in the Maschine app, 117 tools | Community only |
| Transport | Streamable HTTP, port 3019 | stdio on the computer (AkaiMCP, mpc-mcp, mpc-bridge), or HTTP 6720 inside the MPC process (mpc-addin-remote) |
| Read notes | Live (`get_notes`) | Saved project only (mpc-bridge) |
| Write notes into the song | Yes (`add_notes`) | No MCP tool. Official routes to build one on: Lua `CreateNoteEvent`, `SetNote`, `DeleteEvent` (`vendor/mpc-sdk/features/code/midi-controller-scripts/docs/api-reference.md:979-1012`), or `.mpcpattern` files; also MIDI recorded in |
| Plug-in parameters | Yes | CC or screen taps |
| Screenshot | Yes | mpc-addin-remote, or the official port 7447 protocol |
| Taps and buttons | Only `press_dialog_button`; no general taps or button presses (LAB:1759) | mpc-addin-remote; touch also through port 7447 |
| Build plug-ins | No | AkaiMCP, for MPC targets only |

Sources: `docs/maschine-plus/mcp.md`; `docs/mpc/integration-and-mcp.md` sections 5 and 6.

**Is a shared agent layer practical? Partly.** One agent can connect to both today, because the protocol is standard. One *tool interface* for both works only for what both can do: notes, samples, transport, screenshots. Suggested shape (Inference):

```
agent -> your MCP server on the PC -> Maschine+ adapter -> NI server :3019
                                   -> MPC adapter       -> Lua script (create/edit notes), .mpcpattern / .mid files, MIDI out,
                                                           port 7447 client for screen and touch
common model: note {tick @960 PPQ, length, pitch, velocity 0..1, track}, tempo, sample path
```

- Let each adapter report its capabilities. Do not imitate a missing feature: MPC's Lua API can write notes but has no getter for existing ones, so reading back means saving and parsing the `.xpj` (`docs/mpc/integration-and-mcp.md` 3.2). How commands reach a Lua script is also unsolved here: there is no documented network entry (same file, 3.4).
- The equal tick grid removes conversion, but not meaning. Maschine drums are pitch 60 on one sound each (MCPS:80-81); on MPC a drum part is several notes in one track. The adapter must map these.
- NI's `mcp.py` is a small standard-library client with a configurable URL (`MASCHINE_MCP`). Inference: it could also talk to mpc-addin-remote, which uses the same transport. Not tried.
- NI's genre and production notes (`MCPS` folder, `references/`) are useful for either device, under Apache-2.0.
- Licences: AkaiMCP is **AGPL-3.0**, so do not copy its code into an MIT project. mpc-mcp, mpc-bridge and mpc-addin-remote are MIT.
- Security differs. NI's server has no login and listens on the network. mpc-addin-remote runs as root inside the audio application.

**Recommendation:** use NI's server directly for Maschine+. Build the shared layer only once you own both devices and have a workflow that needs it.

## 8. Standalone apps, Lua and content

**Apps.** Both run systemd Linux, and both let you stop the vendor application and take over the hardware. The rest differs:

| | Maschine+ | MPC |
|---|---|---|
| Take over | `ni-mh1071-display on`, which also handles watchdog and boot counter | `systemctl stop acvs`; unsaved work is lost |
| Start from the device UI | No tile mechanism; SSH or a systemd unit | Launcher tile, run as **root** |
| Display | Two 480 x 272 framebuffers | One touchscreen, 1280 x 800 (MPC Sample: small LCD, no touch) |
| Input | Pads and knobs over USB HID through usbfs | Screen and controls are free once MPC stops (`launching.md:98`). Pads, buttons and Q-Links are MIDI: officially mapped per model for USB Controller Mode (`vendor/mpc-sdk/features/protocols/controller-mode-midi/README.md`). On the device itself, mpc-addin-remote reports buttons as notes on an ALSA "... Private" port (`vendor/mpc-addin-remote/README.md:222`). Unknown: whether a program on the device gets the same messages as the USB maps once MPC stops |

Sources: `docs/maschine-plus/platform.md` sections 9-12; `vendor/mpc-sdk/features/code/launchers/docs/launching.md`; `docs/mpc/integration-and-mcp.md` section 2. Inference: portable engine code plus separate back ends for display, input and audio is realistic; a single UI layout is not. A static Go or Rust program cross-compiles easily to both CPUs (general knowledge).

**Lua.** Only logic with no device calls moves, such as scales, chord tables and Euclidean rhythms. Keep it in functions without `io` or `os`. On MPC it must be pasted into the single script file, because `require` cannot load your modules (`lua-environment.md:54-62`).

**Content.** WAV is the safe common sample format. For notes, generate from one neutral list: `add_notes` on Maschine+ and `.mpcpattern` or `.mid` on MPC. Maschine+ can export MIDI through `export_midi` (LAB:1753). Unknown: whether `load_file` accepts `.mid`.

## 9. Recommended architecture

For someone who owns a Maschine+ and no MPC: **build for Maschine+ in VST3, but keep the engine free of any plug-in header.** That costs almost nothing now and keeps MPC open.

```
myplug/
  core/        Engine + Settings (physical units); no VST, no mpc_plugin.h; C++17
  params/      neutral table: string id, numeric id, range, curve, steps, unit, default
  presets/     neutral data, values by string id, plain units
  wrap/vst3/   NI ParamEffect-based       -> x86-64 bundle            (Maschine+ SDK)
  wrap/vst2/   mpc::Plugin subclass       -> arm32, arm64             (Zig)     [only when needed]
                                          -> x86-64 .so, optional experiment
  tests/       engine tests on the PC
```

Core contract, the stricter of the two hosts on every point: `prepare(sampleRate)` is the only call that allocates; any block size; in-place safe; `noteOn`, `noteOff`, `pressure`, each with pitch and a voice key (VST3 note ID, or MIDI channel for MPE); tempo passed in as a plain number; no file access in `process`.

**What to reuse**

| Piece | Use in | Note |
|---|---|---|
| `EX/common/dsp/*.h` | core, both devices | MIT. Compiles for all three CPUs |
| `SDK/framework/dsp/*.h`, **except `wav.h` and `mpe.h`** | core, both devices | MIT. These 13 need only the standard library and each other. `wav.h` includes `mpc_resources.h` (file access, `dlfcn.h`, MPC folder rules); `mpe.h` includes `mpc_mpe.h` (plain C++, but MPC's settings model). Both compile for x86-64; they are not host-neutral. Helpers NI lacks: SVF, biquad, LFO, voice allocator, tempo. Rename the folder to avoid the collision |
| `ScopedDenormalsOff` from `mpc_plugin.h` | both wrappers | MIT. Copy the class into its own header. Uses GCC/Clang inline assembly, so no MSVC |
| `EX/common/vst/*` | VST3 wrapper | MIT. First fix the 32-parameter limit, which only an `assert` guards (`ParamEffect.cpp:21`), and add stepped parameters |
| `mpc_plugin.h`, `mpc_vst2_abi.h`, `mpc_mpe.h` | VST2 wrapper | MIT. Needs no SDK download |
| `host_sim` and `vst3render` | tests | Each exercises one wrapper. NI's `measure_*.py` approach suits the core |

**Licence conditions.** MIT on both sides: keep each copyright and permission notice, including in binaries you distribute. NI does this with a notices file inside the bundle (`EX/THIRD-PARTY-NOTICES.txt`). Add Steinberg's MIT notice for VST3. Do not ship exported Maschine Lua or stylesheets; they remain NI's property (LAB, "Maschine's own files in the overlays").

**Order of work**

1. Put an MPC SDK example, built for x86-64, on the Maschine+ and rescan. That settles whether VST2 loads. Then use a small VST2 that logs every MIDI event to settle poly pressure; no SDK example handles `0xA0`. Save the project first: a crash takes Maschine down.
2. Build the real plug-in as core plus VST3.
3. Add the VST2 wrapper when there is an MPC to test on. Until then, only *compile* the core for arm32 and arm64 in CI, so portability does not decay.

### Alternatives considered

Local sources say only this about frameworks: the MPC SDK does not support JUCE, DPF or iPlug2 out of the box, because of their VST2 headers and GUI dependencies, and advises keeping the DSP and dropping the glue (`SDK/docs/building.md:120-122`, `SDK/docs/faq-and-legal.md:3-7`). **Everything else in this table is general knowledge; check it before deciding.**

| Option | Maschine+ (VST3) | MPC (VST2, ARM, no GUI) | Verdict |
|---|---|---|---|
| **Two thin wrappers (recommended)** | NI's own path | inMusic's own path | Two small files to maintain; each follows vendor documentation |
| **MPC VST2 wrapper for both** | Unproven | Native | Least code. Take it only if step 1 works *and* VST2 receives poly pressure |
| **DPF** | Exports VST3 | Exports VST2 with its own clean-room header; can build without a UI; permissive ISC licence | Closest rival: one wrapper, both formats. Costs: the quirks of both hosts pass through a third party, and nobody here has tested it on either device |
| **JUCE** | Exports VST3 | VST2 needs Steinberg's withdrawn headers; heavy for a UI-less plug-in; AGPL or commercial licence | Only if you already have a JUCE code base |
| **iPlug2** | Exports VST3 | Same VST2 header problem; Linux is not its strong side | No |
| **CLAP + clap-wrapper** | Wraps CLAP as VST3. CLAP itself is not scanned (VST:40) | The wrapper has no VST2 output | No: does not reach MPC |

This was a close call only against DPF. The vendor wrappers win because each host has undocumented quirks, and code that follows the vendor's own example is easier to debug on the device.

## 10. When targeting both is not worth it

- You have no MPC to test on. Untested ARM builds are a support promise you cannot keep.
- The project is about Maschine+ itself: Lua pages, pad pressure to MIDI, MCP workflows, panel or display apps. Nothing transfers but the idea.
- The design needs more CPU than a Cortex-A17 gives. Dropping the 32-bit MPCs excludes the X, Live, Live II, X SE, One, One+, Key 37, Key 61 and Force (`SDK/docs/faq-and-legal.md:11`).
- The design needs MIDI in an effect, MIDI output, sidechain or several output pairs. Standalone MPC offers none of the first three (HOST, "Audio I/O", "MIDI"). Several output pairs: sources conflict. HOST says pairs beyond the first are "not routed anywhere"; HC ("Audio format") says they "are routable as stereo pairs". Maschine+: the manual documents extra outputs as sources for other Sounds of the same Group, and side-chain inputs for plug-ins that have them (`docs/sources/manual_working-with-plug-ins.txt:707-708, 1695-1709`). Unknown: whether that covers plug-ins from the card; MIDI in effects and MIDI output are also Unknown.
- The value is in the interface. You would design it twice.

It *is* worth it for a self-contained instrument or effect with up to about 16 parameters, modest CPU use and no screen-dependent editing.

## 11. Only hardware can settle

**Maschine+** (release image, custom VSTs on)

1. Does an x86-64 build of an MPC SDK example scan, load, play and restore its state?
2. Does a VST2 plug-in receive `0xA0` from the pads? Does it receive tempo through `audioMasterGetTime`? Do VST2 effects get MIDI?
3. Does poly pressure from *external* MIDI reach a custom plug-in, and what happens to plug-in MIDI output?
4. Do multiple outputs and side-chain, which the manual describes for plug-ins in general, work for a plug-in from the card?
5. Real cost of Zacken and Spur at 44.1 kHz / 128 frames.
6. Does any MCP tool read or write poly pressure? Does `load_file` accept `.mid`?

**MPC**

7. Does the ARM build of NI's Zacken engine run, and at what load on a Cortex-A17 compared with an A55?
8. Audio export at 96 kHz with a plug-in that changes its oversampling by rate.
9. Which community MCP servers work on MPC 3.11.

**Both**

10. Same input, same settings: does the rendered audio agree within tolerance across the three CPUs? QEMU could answer the numerical part without an MPC, but not the timing (Inference).
