Sources: `docs/sources/maschine-plus-lab.txt`, `docs/sources/the-maschine-plus-system.txt`, `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-ui-ux/` (commit fb5ce97), `downloads/maschine-plus-2.4.0/files/{swarm,panel,color-scheme}/`. Date: 2026-12-16.

# Maschine+ UI: Lua and stylesheets (Custom Resources)

Citation keys (paths relative to the project root; number = line):

| Key | File |
|---|---|
| LAB | `docs/sources/maschine-plus-lab.txt` |
| SYS | `docs/sources/the-maschine-plus-system.txt` |
| UI | `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-ui-ux/SKILL.md` |
| LUA | same folder, `references/lua.md` |
| API | same folder, `references/lua-api.md` |
| PANEL, OVERLAY | same folder, `examples/panel/PanelPage.lua`, `examples/panel/make_overlay.py` |
| SAVER, APPLY, SWARM | same folder, `examples/screensaver/Screensaver.lua`, `examples/screensaver/apply.py`, `examples/swarm/SwarmPage.lua` |
| CTRL, ENH | inside `downloads/maschine-plus-2.4.0/files/swarm/swarm-overlay.tar.gz`, under `swarm-overlay/Custom/3.7.3/Scripts/Maschine/MaschineMH1071/`: `MaschineControllerMH1071.lua`, `Pages/EnhancementsPage.lua` |

Versions covered: system 2.4.0, Maschine 3.7.3. Nothing here was tested on a device by us.

## Summary

- The whole hardware UI (pages, buttons, knobs, LEDs, both displays) is Lua 5.4 plus CSS-like stylesheets plus PNGs, compiled into the Maschine binary. Custom Resources overlays it **per file** from the SD card and reloads it while the project stays open (UI 9-12).
- This is UI scripting **inside** the Maschine process, not a sandboxed plug-in API. It is full-trust, undocumented beyond names, and versioned with Maschine.
- Needs 2.4.0+, an unlocked device and the release image (UI 16-18).
- Two built-in scripts and one stylesheet root can be read **today without the device**: CTRL, ENH and `MaschineMH1071Styles.txt` in the swarm archive, plus `ControlPageMK3.lua` in `panel-overlay.tar.gz`. They are NI's files with example lines added. Good first reading; NI recommends ENH (UI 272).

## Overlay mechanism

On the card, `/run/media/mmcblk0p1/Native Instruments/Maschine Resources/`:

| Folder | Role |
|---|---|
| `Built-in/<version>/` | written by EXPORT, 1210 files, about 1 min. Reference only: Maschine never reads it. Re-export rewrites only that version's folder (UI 27) |
| `Custom/<version>/` | yours; you create it. A file replaces the built-in one at the **same relative path**; everything else stays built-in. A new file at a new path is loadable too (UI 29; LUA 55-58) |

Layout inside `<version>` (UI 39-46): `Scripts/{Shared,Maschine}/...` (`.lua`), `stylesheets/{Shared,Maschine}/...` (`.txt`), `pictures/{Shared,Maschine}/...` (`.png`). `MH1071` is the internal name of the Maschine+ (LAB 1380).

Why it works: `require "Scripts/Shared/X"` uses the path as the key, and with the overlay on `package.path` is `Custom/<version>/?.lua`, falling back to the compiled-in scripts (LUA 53-58).

Not overridable: fonts (only compiled-in ones, via `font-name`), strings, sounds (UI 48), the 16 group/sound colours, browser product artwork (LAB 1671-1678).

### Version folders

`<version>` is Maschine's version without the build (`3.7.3`), **not** the system version (`2.4.0`). Maschine reads only its own version's folder (UI 26, 29).

The reason for the separation: an override replaces the *whole* file, so a copy from another version silently reverts whatever that build changed (UI 74-76).

After a Maschine update: it starts with built-in resources and shows a notice; your files remain in the old folder (UI 81-84). Options (LAB 1690-1698):

1. **USE OLD** (button 8): copies the old folder unmerged. Offered only when the new `Custom/<version>` does not exist (UI 32). Safe only if the update did not touch the files you replaced.
2. **Re-run a generator script** on the new export. Preferred: keep patches as scripts with exact-match anchors that fail loudly (`patch()` in OVERLAY 58-66).
3. **Three-way merge**: `scripts/adapt.py <Built-in old> <Built-in new> <Custom old> <Custom new>`. Conflicts are written as `<file>.conflict` so the built-in one applies meanwhile. It needs `Built-in/<old>`, so **archive every export off the card** (UI 86-114). A clean merge can still call a removed function (UI 104-107).

## Edit, push, reload

| Action | Device | MCP tool |
|---|---|---|
| Switch | Button 5 / Knob 5 | `set_custom_resources {"enabled": bool}` (unlocked, no open dialog) |
| EXPORT | button 7 | `export_hardware_resources {"wait_seconds": 0-300}`, default 60; feature must be on |
| RELOAD | button 6 | `reload_hardware_scripts`; fails while a dialog is open |
| USE OLD | button 8 | none documented |

(UI 28-32; button order from ENH, `FEATURES` table, entry `custom-resources`.) Switching on only stores the setting; the overlay loads at the next reload or start. Switching off restores built-ins at once (UI 30).

Source conflict: UI 28 says the EXPORT button needs the feature on; the 3.7.3 page code enables it whenever the state is readable and no export is running (ENH 484-488). Minor: if in doubt, switch it on.

NI's loop, from the `scripts/` folder of the skill (UI 54-62):

```bash
V=$(scripts/version.sh)
scripts/mcp.py call export_hardware_resources
scripts/pull.sh ~/mplus Built-in                # -> ~/mplus/Built-in/$V
# edit copies under ~/mplus/Custom/$V, same relative paths
luac -p <each changed script>                   # syntax check: do not skip
scripts/push.sh ~/mplus/Custom/$V               # tar over ssh, sync, reload
scripts/mcp.py screenshot shot.png              # 960 x 272
ssh root@maschine-plus.local 'journalctl -u maschine --since "-2min" | grep -v "trace\]" | tail'
```

Needs SSH Access and MCP Server on. `push.sh --replace` clears the remote folder first; without it, files you deleted locally remain active on the device (UI 64).

**Check the reload answer every time.** With your overlay: `"source":"Using Custom/<version>"`. With the feature off or the device locked it still answers `{"ok":true}` but loads built-ins; the journal then says `Loading scripts from Bundle` (UI 146-148). Source wrinkle: UI 31 says `source` describes the state *before* the reload, because the reload runs after the call returns. So treat the journal line `Loading scripts from .../Maschine Resources/Custom` plus a screenshot as the real confirmation.

Windows host notes:
- The helpers are POSIX shell with `ssh` and `tar`: use WSL or Git Bash. `mcp.py` is plain Python.
- Neither `lua` nor `luac` was on this PC's PATH on 2026-12-16. Install **5.4** to match the device; `luac` from another version gives wrong syntax verdicts.
- Inference: `Path.write_text` on Windows writes CRLF, and `apply.py` (skill and Lab versions) uses the locale encoding instead of UTF-8 (APPLY 48-63). Run the generators in WSL. Unknown: whether NI's stylesheet parser accepts CRLF.

Device notes: the card is exFAT mounted `sync`, about 1 MB/s, so push one tar stream; busybox needs `head -n 5`, not `head -5` (UI 313-315). On macOS set `COPYFILE_DISABLE=1`.

## Failure behaviour

| Failure | Result |
|---|---|
| Script error while loading | Intended: all custom scripts dropped, built-ins loaded, log `The scripts in ... did not load, loading the built-in scripts` (LAB 1431-1437). The log names file and line just above |
| Same, as observed by NI | Fallback started, then `maschine-headless` died with SIGSEGV. **Open project lost** (UI 126-129) |
| Crash within 30 s of a reload, any cause | Start-up guard: next start skips the overlay and shows a notice; RELOAD tries again. One crash per attempt, no boot loop (UI 130-134) |
| Error in a handler (timer, button) after load | Not tried by NI; wrap in `pcall` (UI 142-143) |
| Broken stylesheet | **No fallback**; displays may be unreadable. `rm` the file over SSH, then reload via MCP or RELOAD (LAB 1688) |
| Bad attribute value such as `[frame=3]` | Parser error `Expecting Identifier`, rule dropped (UI 292-293) |
| Script blocks too long | Device unresponsive; the hardware watchdog resets the board. Happened once to NI (LUA 66-68). The app itself feeds the watchdog (SYS 489), and three failed boots in a row start recovery (SYS 489) |

Source conflict: LAB 1431 says a failed load switches Custom Resources **off**; UI 126-134 describes the stored setting being re-applied at start, with the guard skipping it. Check the switch after any failure.

Rules that follow:

1. Save the project before the first push of a new script (UI 139-140).
2. `luac -p` everything. It catches syntax only, not undefined globals or missing constants.
3. Wrap page registration and constructors in `pcall`, and null the page entry on failure (OVERLAY 125-134).
4. Wrap per-tick work in a latch that stops after the first error (`guarded`, PANEL 166-179). Otherwise the error repeats 50 times a second.
5. Compare `systemctl show maschine -p NRestarts` before and after each push (UI 135-136).
6. Keep an SSH session open while editing styles (LAB 1688).
7. Run page logic on the PC in plain `lua` with stubs for `NI`, `NHLController`, `LEDHelper`, `classy`, `PageMaschine` (UI 220-221). This is the cheapest test stage; build it early.

The guard also counts a power-off within 30 s of a reload as a crash (UI 134), so wait before switching off.

Recover: remove the bad file or rename `Custom/<version>`, `sync`, RELOAD; or switch the feature off (UI 135, 151-152).

## Architecture

```
Maschine app (C++)
  -> NHLController, the controller object
  -> MaschineControllerMH1071.lua    class : MaschineStudioController
       PageManager:register(id, path, class, flag)
       events: onSwitchEvent onPadEvent onEncoderEvent onWheelEvent onTouchEvent
       onControllerTimer, 50 Hz -> active page: onControllerTimer, updatePadLEDs, updateGroupLEDs
  -> PageStack: pushPage / popPage / getTopPage
  -> Page (class : PageMaschine) -> NI.GUI widgets, styled by name / class / attribute
```

(CTRL 23, 142-245; UI 158-206.)

| Under `Scripts/` | Contents |
|---|---|
| `Maschine/MaschineMH1071/` | Maschine+ controller and own pages |
| `Maschine/MaschineMK3/`, `Maschine/MaschineStudio/` | inherited pages: most editing pages live here |
| `Maschine/Shared/`, `Components/`, `Helper/` | settings tabs, shared parts |
| `Shared/` | `Helpers/classy`, `Pages/PageMaschine`, dialogs, `Helpers/MaschineHelper` |

Exports also contain Jam, Mikro and Komplete Kontrol scripts. They use names that are `nil` on the Maschine+ (UI 168; LUA 89-91).

## Lua environment

- **Lua 5.4**, not LuaJIT; 64-bit integers; no `setfenv`, `unpack`, `bit32`, `loadstring` (LUA 6-9).
- All standard libraries are open, including `io`, `os`, `debug`, `package`. NI adds e.g. `string.split`, `table.copy`, `math.bound`, defined in `Scripts/Shared/Helpers/MiscHelper.lua` (LUA 11-26).
- Reading an undefined global **throws**; assigning creates it. Use `local`, and `rawget(_G, "Name")` to probe (LUA 33-34; UI 264-265).
- `ipairs({nil, nil})` runs zero times; count explicitly (UI 207).
- `print` goes to the journal at *trace* level, which the usual `grep -v "trace\]"` filter hides (LUA 43-51).
- Never call `os.exit`: it ends Maschine (LUA 28-29).

**Security.** Scripts run as user `ni-maschine` with `io.open`, `os.execute` and `io.popen` (LUA 60-65). That user may also call the system's D-Bus services, including `com.nativeinstruments.System.Ssh`, whose `Enable(password)` enables root login with a given password (SYS 1050-1070, 1085-1092). It is also in group `disk`, with raw write access to the whole eMMC, boot and recovery partitions included (SYS 828-831, 862). Inference: an untrusted overlay is equivalent to giving its author root, and can brick the device. Read third-party Lua before loading it, and never touch `/dev/mmcblk*` from a script.

## API summary

`references/lua-api.md` lists **names only** (3.7.3), dumped from a live Lua state (API 1-7). For arguments and returns, grep the exported scripts (LUA 70-82):

```bash
cd ~/mplus/Built-in/$V/Scripts
grep -rn 'NI.DATA.ParameterAccess' .
```

Functions use `.`, methods use `:`. If a name is not in that file, it does not exist on 3.7.3 (LUA 90-91).

| Table / object | For | Frequently needed |
|---|---|---|
| `App` (`NI.DATA.Maschine`) | model root | passed to most calls |
| `NHLController` (`NI.HW.MH1071`) | controller | `getPageStack()`, `setPadMode`, `setEncoderMode`, `getPadMode`, `setLEDColorLUT`, `updateLEDs` (API 1101-1131; the dump lists them under base types such as `MaschineControllerBase`, so search there) |
| `NI.HW` | constants | `PAGE_*`, `BUTTON_*`, `LED_*`, `PAD_MODE_*`, `ENC_MODE_CONTROL` / `ENC_MODE_NONE`, `FEATURE.*` (API 1095-1107) |
| `NI.GUI` | widgets | `insertBar`, `insertLabel`, `insertMultilineLabel`, `insertPictureBar`, `insertLevelMeter`, `insertProgressBar`, `insertAnimation` (API 757) |
| `NI.GUI.Widget` | methods on widgets | `setAttribute`, `setNoAlign`, `setPos`, `setVisible`, `setActive`, `setWidth`, `setHeight`, `getStringProperty` (API 1075) |
| `NI.DATA.*Access` | model writes | e.g. `ParameterAccess.setFloatParameter`, with `...NoUndo` variants (API 345) |
| `NI.DATA.StateHelper`, `ParameterCache` | focus, parameters | `getFocusSlot(App)`, `getParameterByPosition(App, 0..7)` (PANEL 56, 249) |
| `MaschineHelper`, `LEDHelper`, `ScreenHelper` | NI Lua helpers | `getModulatedValueNormalized`, `isPlaying`, `setLEDState`, `updateButton` |
| `NI.UTILS` | misc | `Symbol("attr")`, `TICKS_PER_QUARTER`, `NativeOSHelpers` |

There is **no** documented canvas, line, rotate or per-pixel call (LAB 2297).

Dangerous:
- `NI.UTILS.NativeOSHelpers`: `reboot`, `poweroff`, `rebootToRecovery`, `enableUSBStorageMode`, `unlockEnhancements` (irreversible) (LUA 94-96).
- Do not enumerate `NI` tables or Maschine objects with `pairs`: it hung, then crashed Maschine (LUA 97-99).

`ParameterCache.isValid(App)` is false inside `onControllerTimer`; do not gate polling on it (UI 254-255).

## Adding a page

1. **Borrow a page id.** Ids are a C++ enum, so you cannot create one. Verified free: `NI.HW.PAGE_DEMO`, `PAGE_TAP_TEMPO`, `PAGE_ARPEGGIATOR` (UI 189-194). That means **three added pages at once** unless you find further unused ids. NI's examples already claim two or three of them: swarm takes ARPEGGIATOR, fireplace TAP_TEMPO, and the panel takes the first one free (LAB 2345; APPLY 8-9). Inference: for more screens, put several views behind one page id.
2. **Write the page** in `Scripts/Maschine/MaschineMH1071/Pages/`.
3. **Register it** in `createPages` of the controller override, after the `PAGE_POWER` line, guarded (pattern from OVERLAY 121-135):

```lua
if NI.HW.PAGE_DEMO then
    local Ok, Err = pcall(function()
        self.PageManager:register(NI.HW.PAGE_DEMO, MaschineMH1071.."MyPage", "MyPage", true)
    end)
    if not Ok then
        print("MyPage did not load: "..tostring(Err))
        self.PageManager.Pages[NI.HW.PAGE_DEMO] = nil
    end
end
```

   `register` `require`s the file immediately (UI 208-209), so file-level errors surface here. Unknown: the meaning of the fourth argument. Most built-in pages pass `true`; a few omit it (CTRL 145-243).

4. **Import its stylesheet** in `stylesheets/Maschine/HW/MaschineMH1071/MaschineMH1071Styles.txt` (OVERLAY 207-209).
5. **Open and close**: `NHLController:getPageStack():pushPage(id)` and `popPage()`.

Minimal page, condensed from PANEL 19-24, 91-146, 205-230, 328-340. Untested:

```lua
require "Scripts/Shared/Pages/PageMaschine"
require "Scripts/Shared/Components/ScreenMaschine"
local class = require 'Scripts/Shared/Helpers/classy'
MyPage = class('MyPage', PageMaschine)

function MyPage:__init(Controller)
    PageMaschine.__init(self, "MyPage", Controller)
    self.Screen = ScreenMaschine(self)
    self.Screen:addScreenButtonBar(self.Screen.ScreenLeft,  {"BACK", "", "", ""}, "HeadButton")
    self.Screen:addScreenButtonBar(self.Screen.ScreenRight, {"", "", "", ""}, "HeadButton")
    self.Text = NI.GUI.insertLabel(self.Screen.ScreenLeft, "MyPageText")   -- Label#MyPageText
    self.Text:style("", "")
    self.Text:setNoAlign(true)
end

function MyPage:onShow(Show)
    if Show then
        self.Text:setPos(20, 100)
        self.Text:setText("hello")
        if NI.HW.FEATURE.PADS then NHLController:setPadMode(NI.HW.PAD_MODE_SOUND) end
    end
    PageMaschine.onShow(self, Show)
end

function MyPage:updateScreenButtons(ForceUpdate)   -- not the base: it may claim button 1 for pin
    self.Controller:updateScreenButtonLEDs(self.Screen.ScreenButton)
end

function MyPage:onScreenButton(Index, Pressed)
    if Index == 1 then
        if Pressed then NHLController:getPageStack():popPage() end
        return
    end
    PageMaschine.onScreenButton(self, Index, Pressed)
end
```

Borrowed-id side effects, the non-obvious part:
- Pad behaviour is keyed by page id; an unknown id gets **dead pads**. Set the pad mode in `onShow(true)`; the base class restores it on hide (UI 245-247).
- On some ids the base class makes button 1 the pin button. Handle it before the base, and skip the base `updateScreenButtons` (UI 266-268).

Live knobs: `setEncoderMode(NI.HW.ENC_MODE_CONTROL)` on show, `ENC_MODE_NONE` on hide, then give eight parameters to `self.ParameterHandler:setParameters` and `self.Controller.CapacitiveList:assignParametersToCaps`. Maschine applies the turns itself (UI 248-250; PANEL 205-261).

Global input hook: wrap the five `on*Event` class methods before the line `ControllerScriptInterface = MaschineControllerMH1071()` (UI 203-206; APPLY 206-229). If you swallow a press, swallow its release too (SAVER 115-137).

**Pad pressure.** The handler is `onPadEvent(PadIndex, Trigger, PadValue)` (CTRL 626). The files we have only pass `PadValue` on (CTRL 661), and the API name list has no aftertouch or pressure entry. Unknown: whether `PadValue` is velocity or pressure, and whether the handler fires while a pad is held. Check `HardwareControllerBase` in the export, then log it. The documented route for pad pressure is a custom VST3: see [plugins.md](plugins.md), section 7.

## Timing, LEDs, drawing

- Timer: **50 Hz measured** (UI 195-197). The comment "about 25 times a second" at SAVER 192 is stale. Budget is 20 ms per tick, shared with the rest of the controller UI; NI's game steps on every second tick.
- Create widgets once in setup; only show, move or change them later, and touch a widget only when its value changed (LAB 1487-1489). NI measured no added CPU for two full-screen animated pages (UI 219-220).
- Displays: two, 480 x 272 each, with a 35 px head row (UI 277). A sprite spanning both needs one widget per display (LAB 1485).
- LEDs: `LEDHelper.setLEDState(id, LS_OFF | LS_DIM | LS_DIM_FLASH | LS_BRIGHT, ColorIndex)`. Pads use a colour lookup table, **not free RGB**: 0-based index into `LedColors.lua` (0 red, 16 white), three brightness steps. `LS_DIM_FLASH` is a steady middle level, not a flash (UI 198-202).
- Pad 1 is bottom left, pad 13 top left.

**Animation and rotation** are done with picture strips: frames stacked vertically in one PNG, selected by an attribute, because Lua cannot set style properties (LAB 1469, 2301):

```
Label#MyKnob          { image: url("Maschine/HW/MH1071/My/knob.png"); animations: 64; width: 66; height: 66; }
Label#MyKnob[frame=f0] { animation-index: 0; }
Label#MyKnob[frame=f1] { animation-index: 1; }
```
```lua
Knob:setAttribute(NI.UTILS.Symbol("frame"), "f"..Frame)
```

Generate the rules by script. Do not put `animation-index` in a more specific rule: it wins and the picture sticks on frame 0 (UI 291-296). A 40-frame full-screen strip (480 x 10880 px) at 12.5 fps works; NI also ships 64-frame starfields (UI 229-230, 295).

Inference: strips decode to about width x height x 4 bytes (64 full-screen frames is about 33 MB per display), on a device with 4 GB shared with samples. Unknown: the actual in-memory format and any size limit.

## Stylesheets

- Root: `stylesheets/Maschine/HW/MaschineMH1071/MaschineMH1071Styles.txt`, a list of `@import url("...")` lines for about 60 files (UI 279-282).
- Syntax: `Type#Name.Class[attribute=value] { property: value; }`, `//` comments, `@define $var`, unitless pixels, **`rgba` alpha 0-255** (LAB 1630).
- Colours: most come from `stylesheets/Shared/HW/MaschineStudio/Colors.txt`; 22 of the 60 files contain literal colours, and tiles and icons are PNGs, so editing Colors.txt alone restyles text and lines only (UI 283-290; LAB 1652).
- Whole skin: `scripts/recolor.py <Built-in/v> <Custom/v> [--dark R,G,B] [--light R,G,B]` maps by brightness; 22 stylesheets, 280 pictures, 1.7 MB; needs Pillow and NumPy (UI 302-309).
- Replacement pictures must keep pixel size and frame count (UI 288-290).
- Widgets are laid out in rows or columns unless `setNoAlign(true)` plus `setPos` (LAB 2328). A `Bar` without explicit size does not grow to fit children (UI 287). `MultilineLabel` does not wrap (UI 185).
- Stylesheets can carry data: custom string properties on an invisible bar, read with `getStringProperty(name, default)` (UI 260-261).
- A new look for an existing page is usually stylesheet-only; a new element needs Lua and a rule (UI 177-180).

## Worked examples

| Example | Teaches | Where |
|---|---|---|
| Colour scheme | smallest useful change | LAB 1586-1698; `downloads/.../color-scheme/recolor.py` |
| Screensaver (swarm) | page, sprites, timer, pad LEDs, input hook | LAB 1326-1584; `downloads/.../swarm/` |
| Plug-in panel | live parameters, patching a built-in page, stylesheet as data | LAB 2184-2412; `downloads/.../panel/` |
| ADVANCED page | NI's own recent page, commented | ENH |

Do not copy the swarm and panel `Custom/3.7.3` folders over each other: both contain full copies of the controller script and the stylesheet root. Run the second generator with your existing `Custom` folder as its target (LAB 2287-2293).

The two sets of examples differ: the Lab `apply.py` takes two arguments; the skill's version also needs `--swarm <dir>` or `--fireplace <dir>` and Pillow.

Suggested order: Colors.txt tint, then a stylesheet tweak on one page, then the minimal page above opened from a patched button, then the panel example with your own plug-in.

## Limits

- Scripts see only what `NI.*` exposes. The sources show no audio-rate callback: use a VST for DSP.
- Settings of your own: the ADVANCED feature list and Maschine's preferences cannot be extended. Persist to a file with `io.open` (LAB 1570). Keep files small and write rarely; the I/O blocks the UI.
- Script state is lost on every reload (LAB 1582).
- No hot reload of a single page: RELOAD reloads every controller's Lua and the skin (UI 118-119).
- No MCP tool presses buttons or opens pages. For automated tests NI uses a temporary timer hook that polls a command file (UI 269-270); SAVER 163-188 is a working pattern.
- Undocumented internal API with no stability promise: expect work on each Maschine update.
- Unknown: unit of the `Animation` widget's `timer` (UI 296-297); whether overlays affect an attached external controller in practice.

## Licensing of derived files

| Material | Terms | Source |
|---|---|---|
| Lab example downloads (`downloads/.../files/`) | MIT, inMusic NI GmbH | LAB 2618; SPDX headers |
| Same-named examples in the Claude plugin | Apache-2.0 | LAB 2619; UI 321 |
| Exported built-in files **and your changed copies** | Property of inMusic NI GmbH, not MIT or Apache. You may change them and use the copies **on your own Maschine+** | LAB 2622 |

Consequences:
- NI grants use on your own device; redistribution is not granted there. Inference: do not commit `Built-in/`, or full patched copies in `Custom/`, to a public repository. Unknown: whether the general licence agreement says more.
- Publish a **generator** (your new files plus a patch script that runs on the user's own export), as `make_overlay.py` does. The technical best practice is also the licence-safe one.
- `patch()` anchors quote a few lines of NI code. Keep them minimal.
- When reusing example code, take the copy whose licence you want and keep its header.

## Portability to MPC

Inference: an overlay is Maschine+ only. Lua page code, `NI.*` calls, page ids, stylesheets and 480 x 272 dual-display pictures have no meaning elsewhere. Reusable parts are pure-Lua logic kept free of `NI.*`, picture-generation scripts and design assets. For tools meant to run on both, put the logic in a plug-in or an external MCP client (see [mcp.md](mcp.md)) and treat this layer as a thin skin.
