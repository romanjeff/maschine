Sources: `vendor/mpc-sdk` (980ef41, SDK 1.0 / MPC 3.11), `vendor/mpc-remote-screen-sdk` (7de62cd, 2.0.0), `vendor/mpc-virtual-monitor` (c514e9c), `vendor/mpc-remote-screen` (40824c0), `vendor/mpc-plugin-builder-sdk` (0e1866d), `docs/sources/mpc-enhancements-faq.txt`, `docs/sources/maschine-plus-lab.txt`; community: `vendor/AkaiMCP` (0cd917e), `vendor/mpc-mcp` (f8fbd59), `vendor/mpc-addin-remote` (77480c6), `vendor/mpc-bridge` (2d076b6). Date: 2026-12-16.

# MPC: integration points, automation and MCP servers

Nothing here was run or tested on a device. Paths are relative to the project root; `SDK/` means `vendor/mpc-sdk/features/`.

## 1. Summary

- **No official MPC MCP server was found, and no documented network or RPC automation API** (evidence in section 4). Maschine+ has one built in: over 100 tools at `http://maschine-plus.local:3019/mcp` (`docs/sources/maschine-plus-lab.txt`, "MCP Server").
- The nearest official equivalents are two separate pieces: an **on-device Lua API** that covers much of the application but has no documented network entry point, and a **documented TCP protocol for screen, touch and audio** that knows pixels, not tracks or notes.
- The four community MCP servers do four different jobs. None matches the Maschine+ server: one builds plugins, one sends MIDI and writes files, one drives the live screen, one reads saved songs.

| Server | Controls | Runs on | Needs on the MPC |
| --- | --- | --- | --- |
| AkaiMCP | Plugin SDK builds and installs | Computer | Nothing to build; SSH to install over the network |
| mpc-mcp | MIDI ports, MIDI files, MPC 2-era programs | Computer | A MIDI connection, or just files |
| mpc-addin-remote | Live screen, touch, MIDI, some buttons | **Inside the MPC process**, as root | Root SSH, modified `LD_PRELOAD` |
| mpc-bridge | Reads the saved project (`.xpj`) | Computer | Root SSH |

## 2. Official extension points

### 2.1 Switches that gate them (standalone)

Everything marked "Enh." needs **Preferences > Enhancements > Enable Enhancements** plus its own switch. These are beta and unsupported (`docs/sources/mpc-enhancements-faq.txt`, "General"). Desktop has no such switches (`vendor/mpc-sdk/docs/faq.md:216-223`).

After an application crash, MPC 3.11 **disables all enhancements automatically** (same FAQ, "Enhancement Recovery"). Inference: a crash caused by one component also takes down Remote Screen, plugins and scripts, so an unattended test rig must detect and handle that.

### 2.2 Code that runs on or in MPC

| Point | Enables | Standalone | Desktop | Constraints | Source |
| --- | --- | --- | --- | --- | --- |
| VST2 plugin | Instruments and effects in the MPC engine | Enh., 3.10.1+ | 3.10.2+ | ARM Linux `.so` (32-bit Gen 1 and Force, 64-bit Gen 2). In-process, no sandbox, no signing. Effects get no MIDI; plugin MIDI output is discarded; only the first stereo output pair is routed (the Plugin SDK disagrees, see `plugin-sdk.md` section 5) | `SDK/code/plugins/docs/host-behaviour.md` (Validation, Audio I/O, MIDI); `installing-plugins.md` (Architecture) |
| Plugin skins | Touchscreen pages and Q-Link maps, as JSON | Yes | Yes | Presentation only | `SDK/code/plugin-ui/README.md` |
| Lua controller scripts | Two-way controller integration, application automation | Enh., 3.11+ | 3.10.0+ | Section 3 | `SDK/code/midi-controller-scripts/` |
| Launchers | Mode-menu tile that runs a script or binary | Enh., 3.11+ | No | Runs as **root** through `systemd-run`, no prompt, no signing, no API to MPC and no screen while MPC runs | `SDK/code/launchers/docs/launching.md` |
| Developer Panel | Root shell, journal, SSH server; offers to run an unsigned `autorun.sh` from a drive | Enh., 3.10.1+ | No | Can brick the unit | `docs/sources/mpc-enhancements-faq.txt`, "Developer Mode" |

Launcher details that matter (same `launching.md`; `enabling.md`):

- **The Launchers switch defaults to on.** Turning on *Enable Enhancements* alone therefore shows launchers from any attached drive, and tapping one runs it as root. Switch Launchers off if you only want plugins.
- An entry point that is not `.sh` needs execute permission, and MPC does not remount drives for it (unlike plugins).
- Entry point ending `.sh` runs under BusyBox `ash`; the `#!` line is ignored. No Python, `bash` or `curl` on the system.
- `AZ0X_SCRIPT_SRCDIR` is the launcher's folder. `HOME` and `USER` are unset. Output goes to the system log, which is cleared at power-off.
- The MPC application is the systemd service `acvs`. `systemctl stop acvs` frees the screen and controls for another program, and discards unsaved work; `systemctl start acvs` brings it back. `kill` does not work because the service restarts.
- Inference: a launcher is the supported way to start your own network daemon on an MPC. That daemon still has no official API into the running application except through MIDI, files, or a Lua script.

### 2.3 Protocols that software elsewhere can speak

| Point | Link | Direction | Gate | What it gives |
| --- | --- | --- | --- | --- |
| Screen sharing (preference name "Remote Screen") | TCP **7447** | MPC sends its screen; client may send input | Enh., 3.10.1+ | Frames, touch, mouse, keys, main-output audio |
| Controller Mode | USB | MPC becomes a peripheral; its own software stops | User action on the unit | Screen, touch, controls, audio, MIDI |
| Remote Screen SDK | USB, Controller Mode only | Computer draws the MPC's screen | Firmware 3.11+ | C ABI, C++17 wrapper, Python `ctypes` example |
| Control-surface MIDI | USB MIDI | Both | Controller Mode (Studio mk II: always) | Pads, buttons, Q-Links, LEDs, OLEDs, as per-model JSON |
| Ableton Live Control | MIDI over the Remote MIDI network service, or USB on newer models | Host pushes state, MPC returns gestures | User selects the mode | 8 x 8 clip grid, mixer, device page for **any** host |

Sources: `vendor/mpc-sdk/docs/choosing-a-control-feature.md`; `SDK/protocols/*/README.md`.

**Screen sharing** is the best official base for remote UI automation; its README names "test automation" as a use (`SDK/protocols/screen-sharing/README.md`).

- Framing: `u8 type`, `u32 length`, payload, little-endian. Challenge-response login (PBKDF2-HMAC-SHA256, 10000 rounds), then **unencrypted** traffic. `Auth` must arrive within 5 s (`docs/wire-protocol.md`).
- One client at a time: your tool and the Viewer app cannot both connect (`docs/enabling-and-settings.md`).
- "High" refresh is about 15 fps, "Low" about 2 fps. Default screen 1280 x 800.
- It listens on all interfaces and stays enabled across restarts. **Allow Remote Control defaults to on** (`docs/enabling-and-settings.md`).
- The client must send `FrameAck` for every update (at most 2 outstanding) and answer `Ping`; 15 s of silence drops it. Failed logins back off from 2 s, doubling to 30 s. After login, a client payload is limited to 4 KiB (`docs/wire-protocol.md`).
- If **Allow Remote Control** is off, input is still advertised and silently dropped. The client cannot tell.
- Keys are lower case only, with no Shift. Use the on-screen keyboard for other text (`docs/input-and-audio.md`, "Keys").
- A client that declares codec mask `0x09` (Raw, Solid) needs no decompression library, at high bandwidth.
- Clearing the password on the MPC turns authentication off. Conflict: the FAQ (lines 467, 519) says toggling Remote Screen regenerates the password; `docs/enabling-and-settings.md` says it persists until changed. Do not hard-code it.
- Finding units: this feature has no discovery of its own, but every standalone MPC announces `_inmusic-device._tcp` over mDNS (`vendor/mpc-plugin-builder-sdk/.claude/skills/mpc-plugin-find/SKILL.md`).

**Controller Mode** cannot be entered by the host: there is no MIDI, USB or network command for it. The host can send the unit back with `smex.restart.standalone`. Each switch restarts the MPC software (`SDK/protocols/controller-mode/docs/entering-and-leaving.md`).

**Ableton Live Control** does not expose the MPC's own project. MPC is a thin terminal for the host's song. The host must ping at least every 5 s, and must learn the model ID from a pong before sending text. The network transport under "Remote MIDI" is not specified (`SDK/protocols/ableton-live-control/docs/protocol-overview.md` sections 1, 3, 5).

### 2.4 Files MPC loads

| File | Enables | Gotcha |
| --- | --- | --- |
| `.mpcpattern` | Notes and automation into a clip | Replaces the current clip; carries no tempo. README gives 3.11 or later, as for progressions, arp patterns and expansions |
| `.progression`, `Arp Patterns/*.mid` | Chords, arpeggios | Restart to rescan; arpeggiator ignores file velocities |
| Expansion folder, `.xpn` | Content packs | `.xpn` installs on desktop only |
| WAV metadata chunks | Root note, loops, slices, tempo | |
| `.xmm` MIDI Learn map | Controller to MPC functions, no code | Standalone UI cannot select a map |
| `.mcn` MIDI control scene | MPC's controls drive other gear | |
| `.xpj`, `.xpm` | Whole projects and programs | Gzip, five header lines, JSON. Documentation still in progress; generating programs from nothing is "not recommended yet" |

Sources: the README in each `SDK/formats/` folder; `vendor/mpc-sdk/docs/faq.md`.

MPC usually rejects bad files **silently**. Run the SDK's validators with `--strict` first (`vendor/mpc-sdk/docs/faq.md:230-250`). Files can be moved over the network with the **Network SMB File Share** enhancement (3.11), which avoids root SSH. It generates a random password; enabling guest access lets anyone on the network read, change and delete files (`docs/sources/mpc-enhancements-faq.txt:206-217`).

### 2.5 Companion repositories

| Repo | What it is | Licence and status |
| --- | --- | --- |
| `vendor/mpc-remote-screen-sdk` | Binary libraries and USB protocol specification, 2.0.0 | MIT; bundled libusb is LGPL 2.1 |
| `vendor/mpc-remote-screen` | Viewer app for screen sharing; repo holds only README, changelog, EULA | Proprietary (`License.rtf`). 1.6.0 adds a button that opens an SSH session |
| `vendor/mpc-virtual-monitor` | Demo: MPC screen as an extra monitor | **GPL-3.0**, so copying its code into your project carries that licence. README says "Untested on hardware" as of 2026-11-21; the Windows driver is not Microsoft-signed, so it needs test-signing mode |

Conflicts between the sources:

- The MPC SDK says the Remote Screen SDK supports Linux x86_64 and aarch64 and ships a udev rule (`SDK/protocols/controller-mode-screen/README.md:59-87`). The cloned SDK ships only `lib/macos` and `lib/windows-x64`, and no udev rule. On Linux you would implement `docs/protocol/protocol.md` yourself.
- The same page says some Denon DJ and Numark products are supported; the SDK's `CHANGES.md` says they no longer are.
- Not a conflict: **Force does have Controller Mode** and the Remote Screen SDK supports it (`SDK/protocols/controller-mode/docs/models.md`). The "no" at `vendor/mpc-sdk/docs/mpc-models.md:288` means that the MPC desktop software cannot use Force as its controller.

## 3. Lua controller scripts

### 3.1 Mechanism

A script is `<name>.ini` plus `<name>.lua` in the user `Devices` folder. On standalone that is `MPC Documents/Devices` on internal storage (`Force Documents/Devices` on Force); on Windows `C:\ProgramData\Akai\MPC 3\Devices` (`SDK/code/midi-controller-scripts/docs/script-locations.md`). MPC creates a global table named after the Lua file and calls `OnLoad`, `OnUnload`, `HandleMIDI...` and `HandleTimer` on it (`docs/script-lifecycle.md`).

- Lua 5.4.7, **one interpreter shared by all scripts**, on MPC's UI thread. A slow callback stalls the UI (`docs/lua-environment.md`).
- `io`, `os`, `coroutine` and `utf8` are absent. One file per script; `require` cannot load your own modules.
- Reload without a restart: desktop **Tools > Reload Controller Scripts**; standalone, toggle the enhancement (`docs/controller-scripting-guide.md`, "Reloading scripts").
- At most 32 device definitions. On 3.10.1.12 a script with no `input=` line still gets `OnLoad` and timers (`vendor/mpc-bridge/docs/lua-api/README.md`).
- Errors go to standard output only. On standalone use `journalctl -f` in the Developer Panel shell or over SSH. On Windows the output is not normally visible.

### 3.2 What it can automate

The reference calls `mpc.samples`, `mpc.exporter`, `mpc.filesystem`, `mpc.engine` and `mpc.tui` "general application-automation objects rather than controller features" (`docs/api-reference.md:37`). Relevant members, same file:

| Area | Examples |
| --- | --- |
| Project | `mpc.project.New`, `Load`, `Save(path)`, `LoadTrack`, `BPM` |
| Tracks, mixer, transport | `mpc.tracks.CreateTrack(type)`, `mpc.sequencer.TogglePlay()` |
| Notes | `...events.CreateNoteEvent`, `SetNote`, `DeleteEvent` on the selected clip or current sequence |
| UI | `mpc.engineMode.RequestModeChange`, `mpc.tui.MouseDown/Up/Drag`, simulated pads and buttons |
| Files, export | `mpc.filesystem.Read/Write/Delete`, `mpc.exporter.ExportSequence` |

Limits:

- **Existing notes cannot be enumerated.** The event list offers `GetSize` and create/edit/delete by encoded event string, but no getter for note events (`docs/api-reference.md:979-1012`; confirmed on 3.10.1.12 by `vendor/mpc-bridge/docs/lua-api/README.md`, "Traps"). To read notes, parse the `.xpj`.
- **Only note on/off, CC and SysEx reach scripts. Pitch bend and all aftertouch do not**, so a script cannot process polyphonic pressure (`docs/script-lifecycle.md`, "Behaviour worth knowing").
- Destructive without a prompt: `mpc.project.Save(path)` overwrites, and `mpc.filesystem.Delete` removes folders recursively.
- Calls made while a dialog is open can crash MPC; check `mpc.engineMode.CurrentPopup.value` first. A call costs about 3 ms (`vendor/mpc-bridge/docs/lua-api/README.md`).
- `mpc.filesystem.Read` drops whitespace bytes; exports ignore `exportSettings` and are always 16-bit, 44.1 kHz (`docs/api-reference.md:1063-1088`).
- Incoming SysEx containing `0x27`, `0x5C`, `0x0A` or `0x0D` may be lost, because it is passed as Lua source text (`docs/script-lifecycle.md:42-46`).
- `pcall` does not stop a crash in MPC's native code. `mpc.exporter` calls crashed the application on 3.10.1.12, and a script that crashes at load does so again at each restart (`vendor/mpc-bridge/docs/lua-api/README.md`, "Traps"). Unknown: whether 3.11 fixes this.
- `mpc.filesystem` is documented for 3.11, but exposed only `Help` on 3.10.1.12 (`vendor/mpc-bridge/docs/lua-api/reference.md:1120`). Check it on the target firmware before designing around it.

### 3.3 Signing

| Platform | `checksum` in the `.ini` |
| --- | --- |
| Desktop | Never checked |
| Standalone, Unverified Controller Scripts off | Script without a valid checksum is skipped |
| Standalone, Unverified Controller Scripts on (3.11+) | Not checked; omit it |

Officially the checksum "cannot be generated for third-party scripts" (`docs/ini-file-reference.md`, "checksum"). mpc-bridge found it is `sha256(lua bytes + secret salt)` and signs scripts with the salt taken from the owner's unit (`vendor/mpc-bridge/docs/adr/0005-signing-salt-stays-local.md`). **On 3.11 that is unnecessary: use the enhancement.** It mattered only for standalone firmware before 3.11. This is an integrity gate, not a sandbox: an accepted script can delete files and quit the application.

### 3.4 Building a remote API on it

Inference: the official pieces are enough for an MPC MCP server with real song-level tools. Three ways to get commands into a script:

1. **SysEx RPC.** Use `SetHandleSysex(true)` and reply with `midiOut.SendMIDISysex`. All documented, but needs a MIDI port listed in the `.ini`, and an encoding that avoids the four bytes above. Easiest on desktop with a virtual port.
2. **Mailbox through `mpc.filesystem`**, polled from `HandleTimer`, with files delivered over SMB or SSH. Documented for 3.11, untested.
3. **Mailbox through `loadfile`.** mpc-bridge measured about 1.5 s round trip with one poll a second on 3.10.1.12 (`vendor/mpc-bridge/specs/007-message-channel-to-script/requirements.md`). The SDK says not to depend on `loadfile` (`docs/lua-environment.md`, "Modules").

## 4. Is there an official MCP server or automation API?

**Finding: none found, as of 2026-12-16.** Evidence:

| Check | Result |
| --- | --- |
| Case-insensitive whole-word search for `mcp`, and for `model context protocol`, `json-rpc`, `rest api`, `websocket`, in text files of all five official repos (`mpc-sdk`, `mpc-plugin-builder-sdk`, `mpc-remote-screen-sdk`, `mpc-remote-screen`, `mpc-virtual-monitor`) | 0 hits. A substring search for `mcp` does match, but only `-mcpu` and `memcpy`. `osc` hits are only oscillators |
| Same for `mcp` in the 3.11 Enhancements FAQ, which lists every enhancement | 0 hits |
| SDK feature index and extension-point table (`vendor/mpc-sdk/README.md`, `docs/mpc-ecosystem.md:137-153`) | No such entry |
| Public repos of the `inmusic-software` GitHub organisation | Seven: the five above, `az0x-open-source`, `edisksd`. No MCP server |
| One web search for an official server | Only community projects |

Limits of this evidence: the text search skipped binaries, and unannounced or private work would not show. The SDK also mentions functions registered only for "internal test tooling", which scripts cannot reach (`docs/api-reference.md:41-42`).

What exists for AI is **documentation for coding agents**: `AGENTS.md`, `SKILL.md` files and validators (`vendor/mpc-sdk/README.md`, "Who this is for"). These help an agent write files and code. They do not let it operate an MPC.

## 5. Community MCP servers

### 5.1 AkaiMCP: plugin builds

- **Controls:** scaffolding, editing, building, testing and installing MPC plugins. It wraps fixed scripts in `mpc-plugin-builder-sdk/tools/`; there is no arbitrary-command tool. It cannot play, see or edit anything in MPC.
- **Transport and location:** stdio, on the computer (`server.py:874-876`, FastMCP).
- **Tools (16):** `sdk_info`, `list_plugins`, `new_plugin`, `list_plugin_files`, `read_plugin_file`, `write_plugin_file`, `validate`, `generate_ui`, `build`, `test_host_sim`, `package`, `job_status`, `job_cancel`, `mpc_list`, `mpc_install`, `mpc_remove`. Also serves the SDK's docs and skills as resources, and five prompts.
- **Requirements:** Python 3.10+, the Plugin SDK in the parent folder (or `SDK_ROOT`), network for the first build (Zig, about 50 MB). `MPC_HOST` and developer mode only for `mpc_*`.
- **Risk: low to build, moderate to install.** File access is confined to the plugin folder, with limited types and 512 KB per file. `mpc_install` requires `confirm=true`, plus a validate and a full build of the same files (`deploy_gate`, `server.py:216-247`). The model itself supplies `confirm`, so keep your client's approval prompt on.
- After a first install, rescan or restart the MPC; this README says new plugins are found only at start (scan rules: `plugin-sdk.md` section 11).
- **Gotcha:** installs go through the SDK's `mpc_remote.py`, which uses root SSH with `StrictHostKeyChecking=no` and no known-hosts file (`vendor/mpc-plugin-builder-sdk/tools/mpc_remote.py:496-506`). A spoofed host would not be detected.
- **Maturity:** version 0.1.0, 5 commits (2026-11-14 to 15), no tags, offline tests. The flags it passes to the SDK scripts still exist in the 2026-12-15 SDK. It does not expose that SDK's newer `--desktop`, `find`, `doctor` or `restart`.
- **Licence:** AGPL-3.0-only. The SDK it calls is MIT.

Claude Code can use the SDK directly through its `AGENTS.md` and skills. AkaiMCP exists for clients without a shell, such as Claude Desktop (its README, "How it works").

### 5.2 mpc-mcp: MIDI and files

- **Controls:** any MIDI port on the computer, and MPC files on a mounted drive. MIDI reaches tracks, not menus or project structure.
- **Transport and location:** stdio, on the computer (`src/mpc_mcp/server.py:304-306`).
- **Tools (21):**
  - MIDI: `midi_ports`, `play_notes`, `stop_playback`, `send_note`, `send_control`, `send_program_change`, `transport`, `midi_panic`, `start_recording`, `stop_recording`
  - Reading: `read_midi_file`, `read_mpc_sequence`, `scan_mpc_folder`, `inspect_project`, `check_project_for_standalone`, `summarize_program`, `read_drum_pads`, `read_keygroup_zones`
  - Writing: `write_midi_file`, `build_drum_program`, `build_keygroup_program`
- **Requirements:** Python 3.11+, `mido`, `python-rtmidi`. A Live II on OS 2.15.1 does not appear on USB in standalone mode, so it needs a DIN MIDI interface there (README, "Connecting the MPC"). Gen 2 units and the Key 37 do offer USB MIDI while standalone (`vendor/mpc-sdk/docs/mpc-models.md:305`).
- **Risk: low.** No device access beyond MIDI. The program builders never overwrite, but **`write_midi_file` overwrites an existing file without warning** (`midifile.py:40-42`). The tools take arbitrary local paths, with no folder restriction in `server.py`.
- **Gotchas:** its format work targets **MPC OS 2.x XML**. MPC 3 imports that but writes JSON. Its README calls `.xpj` undocumented and denies any remote screen API; both statements predate the MPC SDK and screen-sharing specification. `song.write_project` can create whole projects, but is a Python function, not a tool.
- **Maturity:** 0.1.0, 19 commits over two days (2026-11-04 to 05). The author confirmed generated projects on a Live II with 2.15.1 (`HANDOVER.md`). **Licence:** MIT.

### 5.3 mpc-addin-remote: the live device

- **Controls:** the running MPC. It captures the display through DRM, writes touches into the touchscreen's evdev node, and opens its own ALSA sequencer port.
- **Transport and location:** Streamable HTTP, `POST /mcp` on port 6720, JSON replies without SSE. It is a C shared library loaded **into the MPC process** by `LD_PRELOAD` (`src/mcp.c:1`, `src/remote.c:1-5`). It also serves a web page and plain HTTP routes. A `standalone` binary can run the same code beside MPC for trials.
- **Tools (22, `src/mcp_tools.h`):**
  - Screen: `screenshot`, `tap`, `double_tap`, `long_press`, `drag`, `scroll`, `touch`, `wait_for_screen`, `get_screen_info`
  - MIDI: `play_notes`, `send_midi`, `midi_listen`, `midi_status`
  - Hardware controls: `list_buttons`, `press_button`, `learn_button`, `turn_knob`, `button_listen`
  - System: `device_status`, `list_files`, `find_files`, `read_text_file` (read-only, limited to the `mcp_files` folders)
- **Requirements:** root SSH and an installer that edits the MPC's systemd service. Builds exist for armhf and aarch64. Buttons are built in for Force, Live III and MPC Sample; other models need teaching, and MPC One buttons do not work. On MPC Sample, presses need `/dev/midi_inject`, from a separate custom kernel module that is not in stock firmware.
- **Risk: highest of the four.** It is third-party native code running as root inside the audio application; a fault can crash MPC, and a firmware update can break it. **There is no login.** The default bind is `127.0.0.1`, reached by `ssh -N -L 6720:127.0.0.1:6720 root@<device>`. Do not set `bind=0.0.0.0` (the first install offers it; the default is no).
- **Browser exposure, even on loopback through the tunnel** (read from `src/remote.c`, not tested): `Origin`/`Host` checks exist only on `POST /mcp`, and `Origin: null` passes them (`serve_mcp`). The plain GET routes `/tap`, `/down`, `/move`, `/button`, `/turn`, `/dial` and `/learn` have **no check at all** (`handle`). Inference: any web page open while the tunnel is up can send taps and button presses, for example through an image URL, unless the browser blocks requests to local addresses. Close the tunnel when not in use.
- **Maturity:** the most engineered: 64 commits, 13 tags up to 1.4.1, sanitizer runs, tests with the official MCP client. Device record: Key 37 (3.9.1.2, 3.10.1.12) and MPC Sample (1.3.0.12) only (`tested.json`); Force and Live III have button maps but no recorded test. Unknown: behaviour on 3.11. **Licence:** MIT.

Inference: for new work on 3.10.1 or later, a small MCP server **on the computer** speaking the official port 7447 protocol could supply the screenshot and touch tools with no code in the MPC process, and with a password on the connection. It would not supply hardware buttons, on-device MIDI or system status.

### 5.4 mpc-bridge: reading the song

- **Controls:** nothing through MCP. It finds the open project, fetches the saved `.xpj` (or its newer AutoSave) over SSH, and renders notes, drum grids, chords and pad data as text.
- **Transport and location:** stdio, on the computer (`src/mcp.ts:172-178`). Each call runs the system `ssh` and normal host-key checking applies (`src/ssh.ts`).
- **Tools (3, all read-only):** `get_overview`, `get_sequence`, `get_material`. The CLI adds `list`, `fetch`, `script build`, `script deploy` and `script remove`.
- **Requirements:** Node.js 24+, MPC OS 3.10.1+, developer mode, an SSH key on the unit. The default host is `mpc-live-iii.local`, and it searches `/nvme/MPC Documents`. Inference: Gen 1 units with other mount points need `extraProjectDirs`.
- **Risk: low through MCP**, because it only reads. The exposure is developer mode itself: root SSH without a password by default (README, "Preparing the MPC"). `script deploy` **first deletes** everything in `MPC Documents/Devices/mpc-bridge/`; `--restart` closes the open project. Song content goes to your AI provider (README, "Privacy").
- **Limits:** sees saved state only. No mixer, effects, routing, audio tracks or plugin settings.
- **Maturity:** version 0.1.0, marked private, no tags, 386 commits, active to 2026-12-13. Tested on a Live III with 3.10.1. Writing notes (spec 008) and live state (009) are only ideas. Saving through a Lua script (007) is in the build phase, with no `script/` folder or `src/channel.ts` in this checkout. **Licence:** MIT.

It is the best local reference for reading `.xpj` (`vendor/mpc-bridge/docs/xpj-format.md`, `src/parse.ts`). The official format documentation is still an outline.

## 6. Compared with the Maschine+ MCP server

| | Maschine+ (official) | MPC (best available) |
| --- | --- | --- |
| Provider | Native Instruments, built in | Community only |
| Transport | Streamable HTTP, port 3019 | stdio, or HTTP 6720 through an SSH tunnel |
| Authentication | None | None in the servers. stdio is local; the HTTP one relies on SSH, and the MPC's root SSH has no password by default |
| Create groups, patterns, notes | Yes | No live song-level tool. Lua could do it; mpc-mcp can play MIDI in |
| Read notes | Yes (`get_notes`, line 1735) | mpc-bridge, saved state only |
| Plugin parameters | Yes | MIDI CC or screen taps |
| Screenshots | Yes | mpc-addin-remote, or the official TCP protocol |
| Generic UI input (tap, button, knob) | None listed; `press_dialog_button` only | mpc-addin-remote; touch through the official TCP protocol |
| Build plugins | Not a listed function | AkaiMCP |

Maschine+ column: `docs/sources/maschine-plus-lab.txt`, "MCP Server" (line 591) and "New workflows with the MCP server", "The tools" (from line 1700).

**What carries over:**

- **No drop-in compatibility.** Both sides speak MCP, but tool names, arguments and song models differ. An agent workflow needs an adapter for each device.
- **Both use Lua, for different things.** Maschine+ scripts replace the built-in hardware UI; MPC scripts are controller drivers against the `mpc.*` API. Inference: only pure-Lua helper code would move across.
- **Plugin binaries do not move.** Maschine+ takes Linux x86-64 VST2/VST3 (glibc 2.35 or older); MPC takes ARM VST2. Inference: DSP source can be shared if the wrapper and UI are kept separate. AkaiMCP's builds therefore cannot target a Maschine+.
- **Standard MIDI files and WAV audio** are the practical shared content.
- Inference: mpc-mcp's MIDI tools are not MPC-specific and should drive a Maschine+ from any MIDI port the computer sees. The built-in server makes that mostly redundant.
- Inference: for a tool covering both, define a small common interface (transport, add notes, screenshot, load project), back it with the NI server on Maschine+, and on MPC with a Lua script plus the port 7447 client.

## 7. Unknowns

- Whether any community server works unchanged on MPC 3.11. None documents a 3.11 test.
- Whether `mpc.filesystem` works from user scripts on 3.11 standalone, and whether `mpc.exporter` still crashes.
- Whether user scripts can receive MIDI from a virtual port on standalone. mpc-bridge found no tool or kernel module to create one on 3.10.1.12 (spec 007, "Facts"). mpc-addin-remote does create an ALSA sequencer port, but nobody here has shown a script bound to it.
- How to switch on developer mode on 3.11. The FAQ and AkaiMCP's README describe the Developer Panel enhancement (3.10.1+); the Plugin SDK and mpc-bridge describe tapping Version 3x, Serial number 2x, Firmware version 1x in Preferences > Info (`vendor/mpc-plugin-builder-sdk/docs/install-and-test.md`, step 2). Both may work.
- Whether inMusic plans an MCP server. No source says so.
