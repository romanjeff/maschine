Sources: `docs/sources/maschine-plus-lab.txt`, `docs/sources/the-maschine-plus-system.txt`, `vendor/native-instruments-claude/plugins/maschine-plus/` (commit fb5ce97), `downloads/maschine-plus-2.4.0/files/swarm/`. Date: 2026-12-16.

# Maschine+ MCP server

Citation keys (paths relative to the project root; number = line):

| Key | File |
|---|---|
| LAB | `docs/sources/maschine-plus-lab.txt` |
| SYS | `docs/sources/the-maschine-plus-system.txt` |
| MCP-SKILL | `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-mcp/SKILL.md` |
| mcp.py | `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-mcp/scripts/mcp.py` |
| UI-SKILL | `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-ui-ux/SKILL.md` |
| VST-SKILL | `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-vst/SKILL.md` |
| SETUP | `vendor/native-instruments-claude/plugins/maschine-plus/commands/setup-mcp.md` |
| PROD | `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-mcp/references/production.md` |

Nothing here was tested against a device. The authoritative argument schemas live only on the device (`tools/list`); see [Not settled](#not-settled).

## Summary

- First-party MCP server inside the Maschine app: 117 tools over streamable HTTP at `http://maschine-plus.local:3019/mcp`, no authentication (LAB 531, 604; count from the table at LAB 1721-1762).
- It controls the **Maschine application model** (project, patterns, plug-ins, browser, mixer, products). It does not press hardware buttons, open pages, run shell commands or copy files. Pair it with SSH for those (LAB 616; UI-SKILL 68).
- Needs system update 2.4.0+, an unlocked device and MCP Server switched on (MCP-SKILL 32). Unlocking is permanent (LAB 501).
- Release image only: the developer image has no Maschine, hence no MCP server (UI-SKILL 16-18).

## Transport and endpoint

```
client --HTTP--> :3019 (all interfaces)          127.0.0.1:3009
                 ni-mcp-proxy.socket  --------->  Maschine app (maschine-headless)
                 systemd-socket-proxyd            real MCP server
```

| Item | Value | Source |
|---|---|---|
| URL | `http://maschine-plus.local:3019/mcp`. The ADVANCED page shows it **without** `/mcp`; add it | MCP-SKILL 33-34 |
| Transport | Streamable HTTP, JSON-RPC 2.0 POSTs | LAB 604; mcp.py 36-55 |
| `Accept` header NI's client sends | `application/json, text/event-stream`; the client handles a reply in either form | mcp.py 44, 57-65 |
| Handshake | `initialize` (NI's client offers `protocolVersion` `2025-03-26`), then `notifications/initialized` | mcp.py 73-77 |
| Session | `Mcp-Session-Id` response header, echoed on every later request | mcp.py 45-50 |
| Session lifetime | 30 min after the last request | mcp.py 24-25 |
| Session cap | 1024; then `503 Session limit reached` | mcp.py 24-25 |
| End session | HTTP `DELETE` on the URL with the session header | mcp.py 27-31 |
| Server version | `initialize` result `serverInfo.version`, e.g. `3.7.3 Dev`; first word = resource folder name | mcp.py 94-95 |
| Client timeout used by NI | 660 s per request. Inference: some calls (export, install waits) block for minutes; do not use a 30 s default | mcp.py 49 |
| Result content | `content[]` of `text` (JSON in the cases the scripts parse) and `image` (base64); tool failure is `isError: true`, not a JSON-RPC error | mcp.py 80-86 |

**Why two ports matter when debugging.** The app binds loopback only. The socket on 3019 is *always* open; while the app's server is off the proxy accepts and closes at once (SYS 1289). So a successful TCP connect or port scan proves nothing. Read it this way:

| Probe result | Meaning |
|---|---|
| Connects, empty reply | device up, MCP Server switch off (UI-SKILL 70-72) |
| `curl http://<host>:3019/` gives any HTTP status (`404` on `/` is normal) | server up (SETUP 10-14) |
| curl code `000` | off, unreachable, or name not resolving (SETUP 14-16) |
| macOS 15+: "No route to host" though a browser works | Local Network permission missing for the calling app (LAB 605) |

## Security

- **No authentication, all interfaces, no firewall** (LAB 506, 1020; SYS 1289). Any host on the LAN can control Maschine. Switch on per session, off when done (LAB 1826). The switch state survives a restart (LAB 498).
- Maschine's own setting is the only switch (SYS 1289), and a person must set it on the device (MCP-SKILL 37).
- Reach goes beyond notes. Tools take file paths (`save_sound`, `export_audio`, `load_file`), can install and uninstall products, and can toggle Custom VSTs and Custom Resources on an unlocked device (tool table below). Inference: an attacker on the LAN can destroy project state and write files where user `ni-maschine` may; MCP alone has no documented route to place arbitrary files such as scripts.
- Unknown: whether the server validates `Origin`/`Host`. If it does not, a web page open on your PC could reach it by DNS rebinding. Cheap to test once a device is available.
- Inference: to narrow exposure without changing the read-only system, use an isolated network. `ssh -L` gives you a private path to `127.0.0.1:3009`, but does not close 3019.

## Client setup

Claude Code, user scope (SETUP 21-24):

```
claude mcp add --transport http --scope user maschine-plus http://maschine-plus.local:3019/mcp
```

Tools appear in the **next** Claude Code session (SETUP 27). Other MCP clients take the same URL (LAB 604).

Optional NI plugin with four skills and `/setup-mcp [host]` (LAB 619-625; `vendor/native-instruments-claude/plugins/maschine-plus/README.md` 24-34):

```
/plugin marketplace add https://github.com/NativeInstruments/claude.git
/plugin install maschine-plus@native-instruments
```

Use `/maschine-plus:setup-mcp` if NI's `kontakt-developer` plugin is installed too, because both define `setup-mcp` (README 34).

NI's CLI needs no MCP client, only Python 3 standard library (mcp.py 1-13):

```
mcp.py tools [filter]          # names + descriptions
mcp.py schema <tool>           # arguments: name, type, required, description
mcp.py call <tool> '<json>'    # text result
mcp.py screenshot out.png      # both displays
mcp.py version                 # e.g. 3.7.3
```

`MASCHINE_MCP=http://<ip>:3019/mcp` overrides the endpoint (mcp.py 10), useful when `.local` does not resolve. Inference (general shell behaviour, not from the sources): in Windows PowerShell 5.1, inline JSON quotes get mangled when passed to a native program; run it from Git Bash or drive `mcp.py` as a module (`connect()`, `call(tool, dict)`).

## Tools by area

Complete list of the 117 names: LAB 1721-1762. Details come from the source in the last column. No detail given means only the name is documented here: run `mcp.py schema <tool>`.

| Area (count) | Tools |
|---|---|
| Project, transport (12) | `get_project` `new_project` `load_project` `save_project` `save_project_with_samples` `set_tempo` `get_transport` `start_transport` `stop_transport` `restart_transport` `set_loop` `set_playhead_position` |
| Groups, sounds (15) | `list_groups` `create_group` `focus_group` `set_group_name` `set_group_color` `delete_group` `copy_groups` `cut_groups` `paste_groups` `import_group` `save_group` `list_sounds` `focus_sound` `set_sound_properties` `save_sound` |
| Patterns, scenes (8) | `list_patterns` `create_pattern` `set_pattern` `edit_pattern` `list_scenes` `create_scene` `set_scene` `edit_scene` |
| Notes, events (11) | `get_notes` `add_notes` `get_events` `set_events` `delete_events` `add_midi_events` `get_note_settings` `set_note_settings` `get_scale_engine` `set_scale_engine` `set_event_recording` |
| Arranger (10) | `get_arranger` `set_arranger` `list_sections` `create_section` `set_section` `edit_section` `list_clips` `create_clip` `set_clip` `edit_clip` |
| Plug-ins, modules, parameters (13) | `get_chain` `list_available_plugins` `add_plugin` `move_plugin` `remove_plugin` `list_internal_modules` `create_module` `get_parameters` `set_parameter` `set_parameters` `get_modulation` `add_modulation` `clear_modulation` |
| Snapshots, perform (5) | `get_perform_settings` `set_perform_settings` `store_parameter_snapshot` `recall_parameter_snapshot` `delete_parameter_snapshot` |
| Browser, library (11) | `set_browser` `get_browser` `list_browser_products` `select_browser_item` `load_browser_item` `get_browser_item_previews` `set_prehear` `load_file` `get_content_paths` `rescan_library` `get_location_issues` |
| Sampler (5) | `get_sampler` `load_into_sound` `set_audio_module` `apply_slicing` `split_slice` |
| Routing, export (8) | `get_sound_routing` `set_sound_routing` `get_group_routing` `set_group_routing` `get_master_routing` `set_master_routing` `export_audio` `export_midi` |
| Products (4) | `list_products` `install_product` `uninstall_product` `get_product_tasks` |
| Device (9) | `get_app_info` `get_system_settings` `set_system_settings` `get_hardware_screenshot` `get_open_dialog` `press_dialog_button` `get_performance` `set_performance` `store_performance_data` |
| Advanced features (6) | `set_custom_vsts` `rescan_custom_vsts` `list_custom_vsts` `set_custom_resources` `export_hardware_resources` `reload_hardware_scripts` |

### Documented arguments and behaviour

| Tool | Detail | Source |
|---|---|---|
| `set_pattern` | `name`, `color`, `length_ticks` | MCP-SKILL 96 |
| `add_notes` | works on the focused group/pattern; has `replace`; NI's workflow makes one call per sound with positions and velocities | MCP-SKILL 82, 96; LAB 1781 |
| `set_events` | probability, muted | MCP-SKILL 97 |
| `edit_pattern` | `{"action": "delete"}`; also focuses | MCP-SKILL 178, 211 |
| `set_scene` | `patterns`: a group left out is **removed** from that scene | MCP-SKILL 177-180 |
| `set_arranger` | Idea Space or Timeline, song layer | MCP-SKILL 101 |
| `set_browser` | `tab`, `file_type` (Project, Group, Sound, Instrument, Effect, Loop, One-shot), `search_text`, `product`, `bank`, `subbank`; refused while a search runs | MCP-SKILL 90-91, 121-122 |
| `get_browser` | max 100 results per call, page with `offset`; poll until `busy` is false | MCP-SKILL 121-122 |
| `select_browser_item` | prehear | MCP-SKILL 91 |
| `load_project`, `load_file`, `load_into_sound`, `import_group` | by path on the device | MCP-SKILL 92, 190 |
| `save_sound` | `{"path": ".../User Content/<Product>/<name>.mxsnd"}`; includes plug-in state | VST-SKILL 176-177 |
| `save_project_with_samples` | collects everything into one folder, movable to desktop | LAB 1811 |
| `get_parameters` | fields include `min_display`, `max_display`, `choices`, `steps` | MCP-SKILL 133-146 |
| `set_parameter(s)` | `value` (0-1) or `display` text | MCP-SKILL 104-105, 136 |
| `*_parameter_snapshot` | all project parameters; 64 slots, 4 banks of 16 | LAB 1797 |
| `export_audio` | `{"directory", "group_index", "level": "sound", "sound_index"}` or group level; folder must already exist; tail included | MCP-SKILL 199-204 |
| `get_hardware_screenshot` | image, both displays side by side, 960 x 272 | LAB 1669 |
| `get_open_dialog`, `press_dialog_button` | the only documented UI interaction; other tools wait while a dialog is open | LAB 1805 |
| `get_performance` | engine CPU load as the CPU meter shows it, and overloads since the audio graph last changed | LAB 1817 |
| `store_performance_data` (with `set_performance`) | records CPU, memory and audio load as CSV | MCP-SKILL 110-111 |
| `set_system_settings` | sample rate, buffer size, Ableton Link, airplane mode | MCP-SKILL 111-112 |
| `list_products` | `{"wait_seconds": 30}`; returns `store.state` (`ready`, `not_logged_in`, `no_internet`) and `products[]` with `title`, `upid`, `installed`, `size`, `category` | `.../maschine-plus-mcp/scripts/expansions.py` 77-86, 128-132, 147 |
| `install_product` | takes the upid; follow with `get_product_tasks`, which can report `restart_required` | MCP-SKILL 58-60 |
| `export_hardware_resources` | `{"wait_seconds": 0-300}`, default 60; feature must be on. Also fails without an SD card or while an export runs | UI-SKILL 28 |
| `set_custom_resources`, `set_custom_vsts` | `{"enabled": bool}`, unlocked device only; `set_custom_resources` is refused while a dialog is open | LAB 1765; UI-SKILL 30 |
| `rescan_custom_vsts`, `list_custom_vsts` | feature must be on | LAB 1765 |
| `reload_hardware_scripts` | returns `version`, `previousVersion`, `source`; see [ui-lua.md](ui-lua.md) | UI-SKILL 31 |

## Data model conventions

- Time is in **ticks, 960 per quarter**; 4/4 bar = 3840, 16th = 240 (MCP-SKILL 78).
- Groups, sounds, patterns, scenes and sections are **0-based**. Sound 0 = pad 1, bottom left (MCP-SKILL 79). Lua and the panel labels are 1-based, an easy off-by-one when mixing both.
- Drum hit = note at **pitch 60 (C3)** on that pad's sound, one sound per drum. Melodic = real pitch on one sound (MCP-SKILL 80-81).
- Faders are positions 0..1: 0.75 = 0 dB, 0.5 = about -11.5 dB. Verify with `level_display` (MCP-SKILL 184-185).
- Parameters are the pages Maschine shows (8 per page), not the whole plug-in patch (MCP-SKILL 226).
- Most changes are one undo step each; nothing persists until `save_project` (MCP-SKILL 83).
- Card root: `/run/media/mmcblk0p1/Native Instruments/`; projects in `Maschine 3/Projects/<name>.mxprj` (MCP-SKILL 84, 187).

## Gotchas

1. **Focus is hidden global state.** Sound and note tools act on the focused group and pattern, so call `focus_group` / `create_pattern` / `edit_pattern` first (MCP-SKILL 82). Inference: two clients, or a client and a person at the device, can race on it; serialize writers.
2. **Focusing a pattern edits the focused scene**, as it does on the hardware. Building or rendering parts silently rearranges it. Write all patterns first, then call `set_scene` for every scene with every group (MCP-SKILL 177-180).
3. **`display` is unsafe for some plug-ins.** Kontakt instruments and VST2 plug-ins may format only their current value. Signs: `min_display`/`max_display` missing or equal, or all `choices` identical. Then set by `value` only. Re-sending the text already shown is *accepted* and moves the parameter (NI saw -5.8 dB go to -inf) (MCP-SKILL 129-138).
4. **`set_parameter`'s reply is stale on 3.7.3**: it shows the text from before the call. Read back with `get_parameters` (MCP-SKILL 139-140).
5. Stepped parameters: step k is `k/steps` (MCP-SKILL 146). Some run backwards or are bipolar: Reverb Low Shelf and High Cut are inverted, Beat Delay Stereo has 0 % at 0.5 (PROD, "Module parameters that behave unexpectedly").
6. **`export_audio` renders one pattern**, never the arrangement. A full song has to be exported on the device (MCP-SKILL 216-217).
7. **An open dialog blocks other tools.** Check `get_open_dialog` whenever a call stalls or is refused (LAB 1805; UI-SKILL 30-31).
8. **`reload_hardware_scripts` can return OK without loading your files** (feature off or device locked: the built-in scripts load). Check `source` (UI-SKILL 146-148).
9. `install_product` right after start can fail with "product lists are still being fetched"; retry after a minute. "name resolution failed" or "a timeout occurred" means network loss; call it again (MCP-SKILL 218-220).
10. Session leak: a script that initializes per call and never sends `DELETE` reaches the 1024 cap (mcp.py 24-25).
11. Plug-in load time varies, so check each result before the next step (VST-SKILL 165-166).
12. No tool presses a hardware button, opens a page or focuses a plug-in slot (UI-SKILL 68, 269). For automated UI tests NI adds a temporary Lua timer hook that polls a command file on the card (UI-SKILL 269-270).

## Reliable workflow

1. `get_app_info` once per session: version-dependent quirks above (MCP-SKILL 126).
2. `get_open_dialog`, then `get_project`. Save before experiments (LAB 1822).
3. `mcp.py schema <tool>` before first use of a tool (MCP-SKILL 120). Archive `tools/list` per Maschine version, locally in `device-export/<version>/tools-list.json` (git-ignored: the descriptions are NI's text, so the dump is not committed). It is the only real API spec, and a diff shows breakage after an update.
4. Browse: `set_browser`, poll `get_browser` until not `busy`, `load_browser_item`, then `list_sounds` to read pad names instead of assuming the layout (MCP-SKILL 156-159).
5. Write: `create_pattern`, `set_pattern` length, `add_notes` per sound.
6. Parameters: `get_parameters`, range check (gotcha 3), set, read back. For a target, interpolate between two known points; typically 2-4 sets (MCP-SKILL 141-145).
7. Arrange last: `set_scene` with every group, then sections.
8. Verify objectively. An agent cannot hear: `export_audio`, `tar` over SSH, then `scripts/measure_wav.py --note 57 <files>` for pitch in cents, RMS, peak and decay (MCP-SKILL 194-212). Use `get_hardware_screenshot` for visible changes.
9. `save_project`; switch MCP Server off.

For plug-in development, `rescan_custom_vsts`, `list_custom_vsts`, `add_plugin`, `set_parameters`, `export_audio`, `get_performance` form a scriptable on-target test loop. Inference: composed from documented tools; NI documents the pieces, not this exact pipeline.

## Portability notes (for the MPC comparison)

Inference, from the interface described above:

- Portable: the MCP client layer (standard JSON-RPC over streamable HTTP) and any musical logic that emits abstract notes.
- Not portable: tool names, the focus model, 960 PPQ tick positions, pitch-60-per-sound drums, 0-1 normalized parameters with display text, NI file formats and browser queries. Put these behind a device adapter.
- `mcp.py` contains nothing Maschine-specific beyond the URL, error texts, the `version` parsing and the `screenshot` tool name.

## Not settled

- Unknown: full argument schemas and return shapes of most tools. Dump `tools/list` from the device.
- Unknown: whether any tool reads or writes polyphonic aftertouch. `add_midi_events`, `get_events` and `set_events` are the ones to check with `mcp.py schema`; the sources give only their names, plus probability and muted for `set_events` (MCP-SKILL 96-97).
- Unknown: server-side protocol version negotiation, use of notifications/progress, concurrency behaviour, rate limits.
- Unknown: whether the server offers MCP resources or prompts; the sources mention only tools.
- Unknown: whether it is available on the desktop Maschine 3. These sources describe the Maschine+ only.
- Unknown: whether tool names and arguments are stable across versions; no policy is stated.
