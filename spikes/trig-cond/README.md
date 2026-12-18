# Trig conditions spike (throwaway)

Status 2026-12-17: written and checked on the PC only (`luac5.4 -p`, plus a smoke run of the pass logic against
hand-written stubs in plain Lua 5.4: 4 notes with OFF / 1:2 / FIRST / !PRE gave the expected pattern for 4 passes).
Revised the same day after a crash-safety review (pattern tag, note walk, kill-switch report, flip guard).
**Nothing here has run on the Maschine+ yet.** Not product code: no tests, no plan, delete when the questions are answered.

Target: Maschine 3.7.3 (system 2.4.0), controller scripts `MaschineMH1071`. Background: [ui-lua.md](../../docs/maschine-plus/ui-lua.md).

## What it tests

| Q | Question | What the spike does |
|---|---|---|
| Q1 UI | Can a CONDITION control sit next to PROBABILITY on Events page 2 without breaking the page? | Wraps three methods of `EventsPageMK3` (the class the MH1071 controller registers for `PAGE_EVENTS`): `setupCustomEncoders` adds a custom encoder in slot 6 drawn in parameter widget 2; `updateParameters` draws it on page 2; `onScreenEncoder` sends knob 2 on page 2 to it. Everything else goes to NI's code. Values: OFF, FIRST, !FIRST, PRE, !PRE, then A:B and !A:B for B = 2..8. It applies to the selected events of the **focused sound**. Stored in `TrigCond/conditions.txt` |
| Q2 Execution | Can a Lua timer track passes and change the probability of specific events in time for the next pass? | In the 50 Hz controller timer: reads the play position, counts passes (pass 1 = after PLAY or after the focused pattern changes), evaluates each conditioned event for the next pass right after it plays, and sets its probability to 0 % (fail) or the stored value (pass). While stopped it prepares pass 1. At most 2 changes per tick |
| Q3 Side effects | What do the changes do to undo and to the project's "changed" state? | Logs `canUndo`, `canUndoMarker`, `hasProjectChanged`, `isCurrentProjectChanged` before and after every change, and whenever they change. Undo has no count or history in the Lua API, so you also check it by hand (test step 7) |

**Tag.** The spike only reads, stores or changes conditions for a pattern whose name starts with `TCSPIKE`.
Any other pattern (so any real project you open) is ignored: no arming, no flips, and knob 2 shows `untag`.
Without this, the default name `Pattern 1` + group 1 + sound 1 + beats 1-4 would match a real four-on-the-floor kick.

Key used to find an event again: group index, pattern name, sound index, tick, note (pitch). The Lua API gives
no event id and no pattern id. A note event object only offers `getNote` and `isSelected`.

### How a probability change works
There is no per-event probability setter. The only setter is `modifySelectedNoteEventsProbability`, which
changes the selected events. So each change does this:
1. Take a snapshot of your selection. It works only if your selection lies within the focused sound, otherwise the change waits and the log says `DEFER`.
2. Select only the target event (`getSoundNoteEvents` gives an event set, then `SelectionAccess.selectEvents`).
3. Read its probability, apply the difference, and read it again. If one call does not reach the value, the spike changes it 1 at a time and logs the number of calls (`iters`).
4. Restore your selection and the focused sound, compare it with the snapshot, and log `RESTORE ... OK` or `MISMATCH`.

### API names used
All found in NI's 3.7.3 scripts, used the same way, unless marked GUESS. Each one is looked up at the first
timer tick and called only if it is a function. Missing names are listed in the log line `API resolved; missing: ...`.

| Name | Seen in |
|---|---|
| `NI.DATA.EventPatternTools.modifySelectedNoteEventsProbability(App, Delta)` | EventsPageStudio (Delta +-1). GUESS: the unit (percent?); probed via `iters` |
| `...getSelectedNoteEventsProbability(Song, Group, false)`, `getNumSelectedNoteEventsInPatternRange(App)`, `getSelectedNoteEventPosition`, `getSelectedNoteEventsPitch`, `selectNoteEventsInTime(App, Seq, Start, End)` | EventsHelper |
| `...getNoteEventByNote(Seq, Begin, End, Note, Bool, Cond)` | EventsHelper. GUESS: the bool means "selected only", and the end tick may or may not be inclusive. Both range forms are probed and logged |
| `NI.DATA.SequenceAlgorithms.getFirstSelectedNoteEventInRangeTime`, `getNumSelectedNoteEventsInRange`, `invalidTick` | EventsHelper. Repeated calls list the selected events |
| `NI.DATA.EventPatternAccess.getSoundNoteEvents(Pattern, Sound, Tick, Len, Note)` | Jam StepPage. The length to use (0 or 1) is probed |
| `NI.DATA.SelectionAccess.selectEvents(App, Pattern, Group, Sound, EventSet)`, `deselectAllEvents` | Jam StepPage only, so it is unknown whether MH1071 behaves the same. Logged |
| `NI.DATA.TransportAccess.calcPatternPosition(App)` | Jam StepPage |
| `App:getTransportInfo():getPositionAsTicks()`, `StateCache:playPositionStepEditor()` | JogwheelLEDHelper, Jam (logged for comparison) |
| `Workspace:getPlayingParameter()` | MaschineHelper.isPlaying |
| `NI.DATA.GroupAccess.setFocusSound(App, Group, Sound, false)` | MaschineHelper.setFocusSound |
| `TransactionManager:canUndo()`, `canUndoMarker()` | ActionHelper |
| `StateCache:isCurrentProjectChanged()` | Jam PageJam |
| `App:hasProjectChanged()` | GUESS: in NI's list of API names, but no script uses it. Called only at start and around flips (cost unknown); its first call's CPU time is logged |

Absent from the 3.7.3 name list, so not available to Lua: a probability setter for one event, an undo count
or history, a no-undo variant of event edits, the time of a `NoteEvent`, iteration over an `EventSet`
(it only has `clear`, `empty`, `insert` and `size`), and a millisecond clock. Timestamps are `os.time()`
(seconds), `os.clock()` and the timer tick `T<n>`. `os.clock()` is CPU time of the **whole Maschine process**
(all threads, audio included), so `process_cpu_*` values overstate what the Lua code costs: read them as an upper bound.

## Build

On the PC, from this folder:
```
python -I make_overlay.py "<path to your export>/Built-in/3.7.3" <out>
wsl -e luac5.4 -p <out>/Scripts/Maschine/MaschineMH1071/*.lua
```
It writes two files under `<out>/Scripts/Maschine/MaschineMH1071/`:
- `MaschineControllerMH1071.lua`: NI's file plus a 6-line guarded `require` before `-- The Instance`.
- `TrigCondSpike.lua`: the spike.

The script stops without writing if any anchor in NI's files is missing or appears more than once, which
happens if a Maschine update moved them.

**If `Custom/3.7.3/Scripts/Maschine/MaschineMH1071/MaschineControllerMH1071.lua` already exists on the card**
(for example from the swarm, panel or lua-pad-log overlays), copy it to the PC first and add
`--controller <that file>`. Otherwise you replace the other overlay's version and lose its changes.

## Install

Paths on the device. On the card in a PC, the same paths start at the card's root.
1. Start with an empty project. Nothing you would mind losing may be open.
   Before you copy anything, list what is already in the overlay: `find "/run/media/mmcblk0p1/Native Instruments/Maschine Resources/Custom/3.7.3/Scripts" -type f`.
   **Stop** if it contains any of `EventsPageMK3.lua`, `EventsPageStudio.lua`, `EventsPageBase.lua`, `CustomEncoderHandler.lua`,
   `EventsHelper.lua` or `classy.lua`: the spike's hooks were checked only against NI's versions. A `MaschineControllerMH1071.lua` is fine with `--controller` (see Build).
2. Create the folder `/run/media/mmcblk0p1/TrigCond/`. This turns the spike on: without the folder it does nothing.
3. Copy the two generated files to `/run/media/mmcblk0p1/Native Instruments/Maschine Resources/Custom/3.7.3/Scripts/Maschine/MaschineMH1071/`.
   Over SSH: `scp` both files there, then run `sync`.
4. On the Maschine+, open SETTINGS > SYSTEM > ADVANCED and select Custom Resources. Switch it on (Button 5) if it is off, then press RELOAD (Button 6).
   Do not switch the device off during the next 30 s: the start-up guard would count that as a crash.
5. Check: `journalctl -u maschine --since "-2min" | grep -i -E "Custom|TrigCond|did not load"` shows `Loading scripts from .../Custom`.
   `TrigCond/log.txt` contains `TrigCondSpike loaded`, and on the next line `TrigCondSpike start`, `API resolved; missing: ...` and `UI hooks installed`.
   Also compare `systemctl show maschine -p NRestarts` with its value before step 4: if it went up, Maschine crashed.

## Device test

Watch the log while you test: `ssh root@maschine-plus.local tail -f /run/media/mmcblk0p1/TrigCond/log.txt`.

1. **Pattern.** In a new project that you have not saved, give Sound 1 a one-bar pattern with four notes, one on each beat (STEP mode: steps 1, 5, 9, 13). Keep PROB LOCK off.
   Then rename the pattern so it starts with `TCSPIKE` (use a name no other project has, for example `TCSPIKE-test1`): hold PATTERN, press SHIFT + Button 5 (RENAME). Do this **before** step 3: conditions are keyed by pattern name.
   Log: `ARM nothing to do for g0|Pattern 1` before the rename is expected.
2. **Native page intact (Q1).** Press EVENTS. Page 1 must look and work as before. Press RIGHT to go to page 2: knob 1 shows PROBABILITY as before, and knob 2 should now show **CONDITION** with `-` (nothing selected), or `untag` if the pattern name does not start with `TCSPIKE`.
3. **Set conditions (Q1).** Press SELECT (Button 2). Use knob 4 (EVENT) to select event 2, then go to page 2 and turn knob 2 until it shows `1:2`. The order is OFF, FIRST, !FIRST, PRE, !PRE, 1:2, and each step needs a short turn.
   Then select event 3 and set it to `FIRST`, and select event 4 and set it to `!PRE`. Turn knob 1 (PROBABILITY) once on any of them and check that it still works.
   If you select several events with different probabilities, the log says `UI refused` instead of guessing a stored value.
   Press NONE (Button 6 in select mode) so that nothing is selected.
   On screen: the value follows the selected event. Log: `UI set ...`. About a second later, `SIDECAR written 3 entries`.
4. **Play (Q2).** Press PLAY and let it run for at least 5 passes. Expected sound (beat 1 2 3 4, `-` = silent):
   pass 1 `1 2 3 -`, pass 2 `1 - - 4`, pass 3 `1 2 - 4`, pass 4 `1 - - 4`, pass 5 `1 2 - 4`.
   Log: `TIMER ~50 ticks/s`, `PLAY start`, `POS` every half second, `WRAP pass=N` once per bar, and `EVAL` and `FLIP` lines.
5. **Restart.** Press STOP, then PLAY. Pass 1 must sound like `1 2 3 -` again. Log: `STOP`, `ARM pass 1`, `PLAY start`.
6. **With a selection (Q2 restore).** While it plays, select only event 1 (SELECT, knob 4) and go to page 2.
   Watch whether the screen flickers or the selection jumps. Log: `RESTORE selection via selectEvents(1) OK`.
   Then select all events (ALL): the log should show `selectNoteEventsInTime` restores, or `DEFER` if the selection cannot be restored.
7. **Undo (Q3).** Press STOP and wait 2 s. Press UNDO once (SHIFT + pad 1) and note what changed: a probability value on page 2 of one event, or your last real edit?
   Press it a few more times and count the presses until the pattern's notes or conditions change. Log: `Q3 ...` lines.
   Optional: save the test project under a throwaway name, press PLAY for 2 passes, then STOP. Does the project show as changed (asked to save on New)? Log: `hasProjectChanged`.
8. **Kill switch.** Press NONE first (kill mode changes probabilities even when your selection cannot be restored, so it may change the selection). While it plays, run `touch /run/media/mmcblk0p1/TrigCond/off`. Within 2 s: log `KILL done, 0 left flipped`, and all four notes play every pass.
   If the log says `KILL left N events NOT at their stored probability`, set those events back on page 2 by hand.
   Then press RELOAD: the log gets no new lines, and Events page 2 shows only PROBABILITY.

Bring back `TrigCond/log.txt` and `TrigCond/conditions.txt`.

### Reading the log
Format: `<unix seconds> <cpu seconds> T<tick> <message>`.

| Prefix | Meaning |
|---|---|
| `API resolved; missing:` | names that were not functions; anything listed there is a finding |
| `PROBE` | one-off answers: pattern identifiers, which argument form worked |
| `UI` | Q1: hooks, knob turns, enumeration cross-check (`UI check single`) |
| `TIMER`, `PLAY`, `POS`, `WRAP`, `STOP`, `PATTERN`, `ARM` | Q2a: timer rate, position, pass counter, pattern switches |
| `EVAL` | condition result per event and pass |
| `FLIP` | Q2b: `before`/`after` probability, `iters` (>0: Delta is not in percent), `nsel` (should be 1), `focusMovedTo`/`neededFocusSwitch` (selection is scoped to the focused sound), CPU time |
| `RESTORE`, `FLIP DEFER` | selection restore result, or why a change waited |
| `Q2 FLIPS LATCHED OFF` | a restore mismatched or a flip failed: no more flips (selection drift is not allowed to continue). Only the kill switch changes probabilities after this |
| `Q3`, `FLIP-Q3` | undo and changed-state flags |
| `ERROR` | a hook failed and switched itself off. The message names the hook |

## Remove
1. With the TCSPIKE pattern still focused, press STOP and NONE. Run `touch /run/media/mmcblk0p1/TrigCond/off` and wait 2 s, so that the probabilities go back to the stored values.
   Check the log for `KILL done, 0 left flipped`. **Create the `off` file before opening any other project** while the overlay is installed.
2. Delete `TrigCondSpike.lua` and `MaschineControllerMH1071.lua` from `Custom/3.7.3/Scripts/Maschine/MaschineMH1071/`.
   If you built with `--controller`, put the earlier controller file back instead of deleting it.
   Then run `sync` and press RELOAD.
3. To return to NI's scripts at once, switch Custom Resources off on the ADVANCED page (Button 5).
4. Delete the `TrigCond` folder.

## Safety risks and what was done

| Risk | Done |
|---|---|
| A load error crashes Maschine and loses the open project (NI saw this once) | Test with an empty, unsaved project only. The controller loads the spike through `pcall(require, ...)`. A crash within 30 s of a reload triggers the start-up guard. `luac5.4 -p` is clean. NI's controller file changes by 6 lines only |
| An error in a hook repeats on every tick or breaks the page | Every hook body runs in `pcall`. The first timer error switches the whole spike off, and the first UI error switches off its UI hooks. NI's timer always runs first, and NI's encoder code handles every knob except knob 2 on page 2 |
| Another project's probabilities changed without any edit (same pattern name, group, sound, ticks) | The spike acts only on patterns named `TCSPIKE...`; sidecar entries for other names are not loaded. Create `off` before opening any other project |
| Notes left at 0 % (spike switched off by an error, overlay removed while stopped, project saved during the test) | The kill switch restores stored values first, even without a restorable selection, and logs every event it could not restore (`KILL left N`). `conditions.txt` holds each event's original probability. A timer-error latch does **not** restore, because the state is untrusted then: check page 2 by hand. Never save a real project with the spike loaded |
| A native call gets an argument NI never passes | Note walk uses 0..127 with `COND_GREATER_EQUAL` then `COND_GREATER`, as EventsHelper does. The `Patterns:find(Pattern)` probe was removed |
| Selection left changed or drifting after an error or a bad restore | The flip body runs in its own `pcall` and the restore always runs afterwards. Any restore mismatch or flip error latches flips off |
| Undo history fills with probability changes, so UNDO reverts those instead of your edits | That is Q3. Test project only |
| Your selection or focused sound changes during playback | Snapshot and restore, checked and logged. If the selection cannot be restored, the change waits (`DEFER`) instead of changing it |
| The UI stalls (timer budget is 20 ms per tick) | At most 2 changes per tick. Log flushed once a second, capped at 100 000 lines, sidecar written at most once a second, kill-file check every 2 s |
| Known crashers | No `ParameterAccess.setFloatParameterNoUndo` and no `ParameterAccess` calls at all. No `pairs` over NI tables, no `os.execute`/`os.exit`, nothing under `/dev` |
| Overwriting another overlay's controller | `--controller` option. The script refuses a file that already contains the spike |
| SD card wear and speed (exFAT, mounted sync) | Small text files only, buffered writes |
| Wrong results from guessed semantics | Each guess is probed and logged rather than assumed. See the GUESS entries above |

Known spike limitations, which are design questions for later: PRE with no earlier conditioned note counts as
false, and PRE/!PRE do not feed the next PRE. Changing the probability natively after setting a condition is
overwritten by the next change (the stored value is not updated). Renaming a pattern orphans its conditions.
Only the focused group's focused pattern is handled. Scenes and song mode are not handled.
