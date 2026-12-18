# Trig conditions spike 2: groups, scenes, API discovery (throwaway)

Status 2026-12-18: written and checked on the PC only: a Lua 5.4 syntax check of both generated files, and a smoke
run in plain Lua 5.4 against a stub model (two groups, one scene) with four selection models: selection global or
per focused pattern, `selectEvents` replacing or adding to the selection. Global: the flip alternates 37/0/37/0
and the user's single selection (in group A, or another note in the focused group B) is kept. Per focused
pattern: the first flip is caught by the read-back and latches off, the note stays at 37.
Revised after a crash-safety review: Q6a is log-only, song mode uses only the estimate, probability deltas stay
in range, the current value is checked before each change.
**Nothing here has run on the Maschine+ yet.** Not product code: delete when the questions are answered.

Target: Maschine 3.7.3, controller scripts `MaschineMH1071`. Background: [spike 1](../trig-cond/README.md),
[ui-lua.md](../../docs/maschine-plus/ui-lua.md).

Spike 1 showed, on the device: probability flips between passes of the **focused** pattern work through
"select one event + `modifySelectedNoteEventsProbability`", about 2 ms of Lua per flip, and about 50 flips merge
into one undo step. The product must work with scenes and the arranger, where every group plays its own pattern
at the same time. Spike 2 asks whether that is reachable. It changes **no UI**: the Events page stays NI's.

## What it tests

| Q | Question | What the spike does |
|---|---|---|
| Q4 API discovery | Is there a per-event id or user field, a per-event probability setter, or a way to address events of a pattern that is not focused? | Logs, once, the raw name lists of: a note event, EventPattern, Sequence, EventSet, Group, Groups, Patterns, Sound, Sounds, Song, Scene, a scene's pattern reference, Scenes, Section, Sections, ArrangerState, Workspace, StateCache, TransportInfo, App; and of every `NI.DATA` table whose name contains Event, Pattern, Scene, Section, Arranger, Song, Selection, Transport, Probab, Sequence, IdeaSpace, Clip, Note, Group, Sound, Workspace or Step. Names that look relevant are repeated on `Q4 CANDIDATES` lines. Nothing found is ever called, Q6a included |
| Q5 Per-group playback | Can a timer follow, for every group, which pattern plays now and count its passes? | Full scan of all groups every 100 ms (5 timer ticks); groups that play a marker pattern are also followed on every tick. Per group: mode (`idea` = Idea Space, `song` = arranger), scene, section, pattern name, start, length, position, pass counter. Pass counter resets on a change of pattern, scene or section, and on PLAY |
| Q6 Flip in a non-focused group | Can the probability of a note in **another** group's playing pattern alternate between passes **without changing focus**? | Only for notes you set to exactly **37 %** in a pattern named `TCSPIKE...` (the marker). Odd passes of that group's pattern play it at 37 %, even passes at 0 %. Only while the transport plays. Restored to 37 on STOP and on the kill switch |

### How Q4 reads names without calling anything
`next`, `rawget` and `getmetatable` only. They do not run any metamethod, so nothing of Maschine is called.
`pairs` and loops that index Maschine's tables hung and then crashed Maschine (NI's own experience), so neither
is used on NI tables. The 3.7.3 name list in the NI skill (`references/lua-api.md`) was made the same way.

What that list already says: `NI.DATA.NoteEvent` has only `getNote`, `isSelected`, `new`; `EventSet` has `clear`,
`empty`, `insert`, `size`; no name anywhere sets the probability of one event. So the likely Q4 answer is
"no per-event id and no per-event setter". The device dump confirms this, or finds what the list missed
(for example members that the list shows only under a base type).

### How a marker is learned (Q6)
Not by selecting anything. When you focus a `TCSPIKE...` pattern, select exactly one note and set its
probability to 37, and that stays for 1 s, the spike stores the note (group, pattern name, sound, tick, pitch):
log `MARK learned`. It never reads the probability from a note it has changed. If you later select a marker and
it shows anything other than 0 or 37, the spike forgets it (`MARK forgotten`) and never touches it again.
Markers are kept in `TrigCond2/markers.txt` with their last state, so a reload can put a note left at 0 back to 37. A marker loaded from that file is only ever restored to 37, never flipped to 0, until you select it and it reads 37 again (`MARK re-learned`). A clean kill switch (`0 left`) deletes the file, so markers never carry into another project. After a READ-BACK MISMATCH the setter is treated as suspect: neither the latch nor the kill switch runs it again; the log lists the markers to set back to 37 by hand.

### How a flip works (Q6), and what stops it
Tried in this order:
- **(a)** log only: a function on a note-event type whose name starts with `set` and contains `Probab` is logged
  as `Q6a per-event setter candidate found (NOT called)`. It is **never called** here: a raw setter may skip the
  Access/undo layer while the audio thread reads the data, so a crash is likelier than a catchable Lua error.
  If one shows up, a later spike calls it after a person has read its signature, behind its own flag file
  (for example `TrigCond2/q6a`), with a flushed log line before the call. Expected: none exists.
- **(b)** with the target pattern's objects fetched fresh in this tick (no object is kept between ticks):
  1. Your selection in the focused pattern must be empty or exactly one note, and the target pattern must have
     nothing selected. Otherwise the flip waits: `FLIP DEFER`.
  2. If you have one note selected, it is deselected first (also in the focused pattern: `selectEvents` may add
     to a selection), so the setter cannot change it. If your one selected note is the marker itself, it stays
     selected and nothing is deselected or re-selected.
  3. `SelectionAccess.selectEvents(App, TargetPattern, TargetGroup, Sound, EventSet)` selects the marker.
  4. Checks: did focus change? Is exactly one note selected in the target pattern? Is nothing selected in the
     focused pattern? If any answer is wrong, nothing is changed (`abort=`).
  5. Current value check with `getSelectedNoteEventsProbability(Song, TargetGroup, false)` before any change.
     Focused target: the reader is proven, so any value other than the one the spike believes aborts and
     forgets the marker (`MARK forgotten ... reader shows`). Non-focused: a value 1..100 that differs does the
     same; an empty, -1 or 0 reading counts as "reader unusable" and the change goes ahead unverified.
  6. `modifySelectedNoteEventsProbability(App, Want - current)`: the in-range delta form proven by spike 1
     (NI only ever passes small deltas). Only when the current value is unknown (after a mismatch, or `?` in
     `markers.txt`) does it use -100 then +Want, logged and flushed first as `FLIP #n PROBE delta -100`.
  7. Read-back with the same reader. It counts as trustworthy only if, before the change, it showed the value
     the change started from (always for the focused group). Then it must show the wanted value at the end.
  8. The target pattern and the focused pattern are deselected, your selection is put back, and focus, your
     selection and the target's selection are compared with the state before.

The first 5 flips and every forced (kill) flip write and flush `FLIP #n begin ...` before the first native write,
so a crash can be traced to the call that caused it.

Flips **latch off for the session** (log `!!!!! Q6 FLIPS LATCHED OFF`) if focus changed, the restore did not
match, a trusted read-back disagrees (the setter did not reach the target, and may have reached something
else), a flip raised an error, or three flips in a row aborted. The latch then sets every marker back to 37
through the kill path. While latched, restores to 37 (STOP, scene change, load) still run, unless the latch reason
was a read-back mismatch (the setter itself is suspect) or a restore while latched also went wrong; then only the
kill switch restores.

### API names used
All appear in NI's 3.7.3 scripts with the same arguments, except where marked GUESS. The generator stops if one
of the marked lines moved.

| Name | Seen in |
|---|---|
| `TransportAccess.getPlayPosition(App)`, `SongAlgorithms.isIdeaSpacePlaying(Song)`, `IdeaSpaceAlgorithms.getPlayingPattern(Song, Group)`, `IdeaSpaceAlgorithms.patternCurrentPlayPosition(Song, Pattern, PlayPos)`, `Song:getIdeaSpacePlayingScene()` | `MaschineMK3/TouchstripControllerMK3.lua` (the touch strip's play position, per focused group) |
| `TransportAccess.getPlayingSection(App)`, `Section:getScene()` | `Shared/Helpers/ArrangerHelper.lua` `getPlayingScene` |
| `SceneAccess.getPattern(Scene, Group)` | `Maschine/Helper/PatternHelper.lua` |
| `SectionAlgorithms.getName(Section)`, `Song:getScenes():calcIndex(Scene)`, `Song:getTicksPerBar()`, `Group:getFirstPattern()`, `Group:getPatterns():getNext(P)` | ArrangerHelper, IdeaSpaceBase, PatternHelper, ... |
| `Group:getPatterns():getFocusObject()` | In the 3.7.3 API name list (Patterns has it), **not called by any NI script** |
| `EventPatternTools.getSelectedNoteEventsProbability(Song, Group, false)`, `SequenceAlgorithms.getNumSelectedNoteEventsInRange(Seq, Begin, End)` | `Shared/Helpers/EventsHelper.lua` |
| `EventPatternTools.modifySelectedNoteEventsProbability(App, Delta)` | `MaschineStudio/Pages/EventsPageStudio.lua` |
| `SelectionAccess.selectEvents(App, Pattern, Group, Sound, EventSet)`, `deselectAllEvents(App, Pattern, Group)` | `Jam/Pages/StepPage.lua` |
| `Pattern:getSoundSequence(Sound)`, `EventPatternAccess.getSoundNoteEvents(Pattern, Sound, Tick, 1, Note)` | StepHelper, Jam StepPage; length 1 proven on the device by spike 1 |
| Spike 1 helpers: `getNoteEventByNote(Seq, t, t, ...)`, `getFirstSelectedNoteEventInRangeTime`, focus getters | EventsHelper; the `(t, t)` form proven by spike 1 |
| GUESS, off by default: `patternCurrentPlayPosition` in **song** mode | NI calls it only in Idea Space, with `getPlayingPattern`'s result. In song mode the spike uses only its own estimate (play position since the section was first seen, rounded down to a bar; `SONGPOS estimate=` every 1 s). With the flag file `TrigCond2/songpos` it probes the native call once per section change and group, after a flushed `SONGPOS probe` line, logs `SONGPOS native=... valid=... estimate=...`, and stops probing for the session after the first invalid result |
| GUESS: `getSelectedNoteEventsProbability(Song, Group, false)` reads the selection in **that** group's pattern | That is what Q6 step 6 checks before trusting it |

## Build

On the PC, from this folder:
```
python -I make_overlay.py "<export>/Built-in/3.7.3" <out>
wsl -e luac5.4 -p <out>/Scripts/Maschine/MaschineMH1071/MaschineControllerMH1071.lua <out>/Scripts/Maschine/MaschineMH1071/TrigCond2Spike.lua
```
It writes `MaschineControllerMH1071.lua` (NI's file plus a 6-line guarded `require` before `-- The Instance`,
nothing else; the script checks that) and `TrigCond2Spike.lua`. It stops without writing if an anchor in NI's
files is missing or appears twice, or if the controller you give it still loads spike 1.

If another overlay's `MaschineControllerMH1071.lua` is on the card, copy it to the PC and add `--controller <file>`.
It must not contain spike 1's block: spike 2 must run without spike 1's Events page hooks.

## Install

Paths on the device. On the card in a PC, the same paths start at the card's root.
1. **Spike 1 off first.** If spike 1 is installed: press STOP, run `touch /run/media/mmcblk0p1/TrigCond/off` and wait
   2 s (its notes go back), then delete `TrigCondSpike.lua` from the overlay folder below. Spike 2's controller file replaces spike 1's.
2. Start with an **empty, unsaved** project. Nothing you would mind losing may be open.
   List the overlay: `find "/run/media/mmcblk0p1/Native Instruments/Maschine Resources/Custom/3.7.3/Scripts" -type f`.
   **Stop** if it contains a controller from another overlay that you did not pass with `--controller`.
3. Create the folder `/run/media/mmcblk0p1/TrigCond2/`. Without it the spike does nothing.
4. Copy the two generated files to `/run/media/mmcblk0p1/Native Instruments/Maschine Resources/Custom/3.7.3/Scripts/Maschine/MaschineMH1071/`, then `sync`.
5. Note `systemctl show maschine -p NRestarts`. On the Maschine+: SETTINGS > SYSTEM > ADVANCED, Custom Resources on (Button 5), RELOAD (Button 6).
   Do not switch off during the next 30 s (the start-up guard would count it as a crash).
6. Check: `TrigCond2/log.txt` has `TrigCond2Spike loaded`, `TrigCond2Spike start`, `API resolved; missing: none`,
   then over the next few seconds many `Q4` lines ending in `Q4 done`. `NRestarts` unchanged.

## Device test

Watch the log: `ssh root@maschine-plus.local tail -f /run/media/mmcblk0p1/TrigCond2/log.txt`.
Ticks: 960 per quarter note, 3840 per 4/4 bar. Group A is `g0`/`G1`, sound 1 is `s0`.

1. **Group A.** In Scene 1, Group A, Sound 1: a 1-bar pattern with notes on steps 1, 5, 9, 13. Rename it `TCSPIKE-a`.
   Log: `G1 CHANGE ... pattern=TCSPIKE-a ... len=3840`.
2. **Group B.** Select Group B (still Scene 1), Sound 1: set the pattern length to 2 bars and put notes on steps 1, 9
   (bar 1) and 17, 25 (bar 2). Rename it `TCSPIKE-b`. Log: `G2 CHANGE ... pattern=TCSPIKE-b ... len=7680`.
3. **Marker.** Still in Group B: EVENTS, select only the note on step 9 (SELECT, knob 4), go to page 2 and set
   PROBABILITY to **37**. Leave it selected for 2 s. Log: `MARK learned g1|TCSPIKE-b|s0|t1920|n<pitch>`.
   Press NONE so nothing is selected.
4. **Q4.** Nothing to do. If no note existed when the spike started, the `NoteEvent` and `EventSet` dumps appear
   now (`Q4 OBJ NoteEvent`). `Q4 done; per-event setter candidates for Q6a (not called): none` is the expected result.
5. **Play with A focused (Q5, Q6).** Select Group A. Press PLAY for at least 8 bars. Listen to B's beat-3 note in bar 1:
   B pass 1 plays it (37 %, so about one time in three), pass 2 never, pass 3 about one in three, ...
   37 % is hard to judge by ear, so the log is what counts:
   `G1 TCSPIKE-a pass=N` every bar, `G2 TCSPIKE-b pass=N` every 2 bars, and one `FLIP #` line per B pass.
   Read each FLIP line: `focusChanged=false`, `nTarget=1`, `nFocusPattern=0`, `rb0`/`rbMid`/`rb1`, `restored=true`,
   and on the next line `readerTrusted=` and `now applied=`. A latch line instead means (b) does not work; note its reason.
6. **With a selection.** While it plays, in Group A select one note (SELECT, knob 4). The flips go on, and your
   selection must survive (watch for flicker). Then select ALL: the log shows `FLIP DEFER user selection is 4 events`.
   Press NONE: flips resume.
7. **Check the note by eye.** Press STOP. Log: `STOP`, then a FLIP back to 37. Select Group B, select the step-9 note:
   page 2 shows 37. Log: `MARK observed ... value=37`.
8. **Scene switch.** Create Scene 2. In it, give Group A a new 2-bar pattern `TCSPIKE-a2` and keep Group B on `TCSPIKE-b`.
   Focus Group A, PLAY in Scene 1, then switch to Scene 2 while playing.
   Log: `G1 CHANGE ... scene=Scene 2 ... pattern=TCSPIKE-a2` and `G2 CHANGE ... scene=Scene 2 ... pattern=TCSPIKE-b`,
   both counters back to 1, and B's flips continue from pass 1 (`arm-change`).
   Optional: a Scene 3 where Group B plays a new pattern without a marker: log `left-change` restore of the marker
   (`via=walk`: the old pattern is found by walking the group's patterns).
9. **Arranger (if easy).** Switch to the arranger (song view), make a section with Scene 1 and one with Scene 2, PLAY from
   the start. Log: `mode=song`, `section=...`, and every 1 s `SONGPOS estimate=...` per group. Note whether pass
   counters reset at section changes and wrap in time with the music.
   Optional, last: STOP, `touch /run/media/mmcblk0p1/TrigCond2/songpos`, RELOAD, play the arrangement again. Each
   section change logs `SONGPOS probe` then `SONGPOS native=... valid=... estimate=...`. If Maschine crashes,
   the last log line is the probe: report that, delete the flag file.
10. **Kill switch.** While it plays: `touch /run/media/mmcblk0p1/TrigCond2/off`. Within 2 s: `KILL restore (off) done, 0 left`.
    If it says `KILL left N`, set those notes back to 37 by hand. Then RELOAD: no new log lines.

Bring back `TrigCond2/log.txt` and `TrigCond2/markers.txt`.

### Reading the log
Format: `<unix seconds> <process cpu seconds> T<tick> <message>`. `os.clock()` is the CPU time of the whole
Maschine process, so cpu values are an upper bound.

| Prefix | Meaning |
|---|---|
| `API resolved; missing:` | names that are not functions on this Maschine |
| `Q4`, `Q4 OBJ`, `Q4 CANDIDATES`, `Q4 done` | name lists: `name/f` function, `/t` table, `/u` userdata, `/n` number, `/s` string, `/b` boolean. `<mt>` = metatable |
| `G<n> CHANGE`, `G<n> <pattern> pass=` | Q5 per-group pattern changes and wraps |
| `SONGPOS`, `POS invalid` | Q5 position: song-mode estimate, native probe only with the `songpos` flag file; Idea Space native position invalid |
| `PLAY start`, `STOP`, `TIMER` | transport; timer rate with the largest tick and scan cost |
| `MARK learned / observed / forgotten` | Q6 markers |
| `FLIP #`, `FLIP #n begin`, `FLIP #n PROBE`, `FLIP DEFER`, `FLIP UNRESOLVED`, `Q6a` | Q6 attempts (`Q6a` lines are names only) |
| `!!!!! Q6 FLIPS LATCHED OFF`, `KILL` | the experiment stopped itself, or the kill switch ran |
| `ERROR` | a hook failed and switched the spike off |

## Remove
1. Press STOP, `touch /run/media/mmcblk0p1/TrigCond2/off`, wait 2 s, check `KILL restore (off) done, 0 left`.
2. Delete `TrigCond2Spike.lua` and `MaschineControllerMH1071.lua` from `Custom/3.7.3/Scripts/Maschine/MaschineMH1071/`
   (or put back the controller you passed with `--controller`), `sync`, RELOAD. Or switch Custom Resources off.
3. Delete the `TrigCond2` folder.

## Risks and what was done

| Risk | Done |
|---|---|
| A load error crashes Maschine and loses the project | Empty unsaved project only. `pcall(require)`; NI's controller changes by 6 lines only; `luac5.4 -p` clean |
| Listing the API hangs or crashes Maschine | `next`/`rawget`/`getmetatable` only, never `pairs` or indexing loops on NI tables; spread over many ticks (4 tables or 1 object per step) |
| A stale object pointer is used after you delete a group or pattern (crash) | No Maschine object is kept between ticks: only indices and names. Everything is fetched again, sizes checked before `at()` |
| A nil argument reaches C++ as a null pointer | The call helpers refuse any nil argument |
| The setter changes one of **your** notes (it acts on "the selection") | Your single selected note is deselected before; the setter runs only if the target is the only selected note the spike can see (target pattern 1, focused pattern 0). Not checked: selections in patterns that are neither playing nor focused, so use an empty project |
| The marker changed under the spike (you turned it, or replaced the note) | The current value is read before each change; a different value forgets the marker instead of overwriting it |
| Focus or selection changes under you | Compared before and after every flip; any change latches flips off. Multi-selections are never touched (DEFER) except by the kill switch |
| A note other than the marker changes | Only notes learned at exactly 37 from your own selection, in `TCSPIKE...` patterns; forgotten if you set them to anything else |
| A marker left at 0 | Restored on STOP, on scene/pattern change, on the kill switch and on latch; `markers.txt` lets a reload restore it (lines out of range are dropped). A timer-error latch does not restore (state untrusted): RELOAD without the `off` file, or set it by hand |
| Undo fills with flips | Spike 1: about 50 flips = 1 undo step. Test project only |
| The UI stalls | At most one flip per tick; full scan every 100 ms; per-tick cost logged in `TIMER` lines |
| Known crashers | No `ParameterAccess`, no `os.execute`, nothing under `/dev` |

Limits (design questions for later, not bugs of the spike): the flip happens right after the marker plays,
so a pass needs to be longer than a timer tick plus the audio look-ahead; song-mode position is an estimate
unless `native` proves valid; a section that repeats the same scene is not seen as a change; two patterns with the
same `TCSPIKE` name in one group are not told apart.
