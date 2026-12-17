# TouchingPads Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A VST3 plug-in for Maschine+ that sends each pad's pressure, and named CC knobs, to the synth chosen on the Sound's CHANNEL page.

**Architecture:** All decisions live in a plain C++ core (`touchingpads/core`) that takes timestamped events and returns MIDI messages, so recorded pad logs can test it on the PC. One process-wide `Hub` thread feeds it from three queues (pad reports, notes from each plug-in instance, Maschine's own MIDI output) and sends the result through ALSA. The VST3 layer only queues notes and knob values.

**Tech Stack:** C++20, VST3 SDK through NI's examples (`vendor/maschine-plus-sdk-examples`), ALSA sequencer, CMake/Ninja with the Maschine+ SDK in WSL, Python 3 for the preset generator.

**Spec:** `docs/superpowers/specs/2026-12-17-melodic-midi-plugin-design.md`

## Global Constraints

- The plug-in never sends notes, pitch bend or CC 1 from the Smart Strip: Maschine sends those itself.
- `process()` never allocates, locks, or touches ALSA or files.
- Loading a project sends nothing except the preset's setup messages.
- If the pad source cannot start, everything else works and the log says why.
- Parameter IDs never change once a build has been used in a project.
- Glibc symbols no newer than 2.35; no `-march` beyond the SDK's `goldmont`.
- Pressure on one DIN port: at most 400 messages a second, all instances together.
- Plug-in name `TouchingPads`, vendor `Maschine Lab`, class ID and state magic `TPAD` new and fixed in Task 1.
- Device work: only in an empty, unsaved project; ask the user before installing, loading or changing a project; never write the SSH password into a file or commit.
- `spikes/` is throwaway: copy ideas and the named functions, do not link to it.

## Review Focus

1. Pads pressed while nothing arrives at this Sound (choosing a pattern, another Sound focused): no pressure is sent. Task 4.
2. The same note held by two pads, one released: pressure falls to the other pad's value, not 0. Task 5.
3. The CHANNEL output changed while a pad is held: the old synth gets pressure 0. Task 5.
4. A USB MIDI device unplugged and plugged back in: no crash, sending resumes. Task 2.
5. A preset file saved on Windows (CRLF, UTF-8 BOM) or cut off in the middle: the first loads, the second is skipped with a log line. Task 7.

## Files

```
touchingpads/
  CMakeLists.txt  build.sh  README.md
  core/   Events.h  Curve.{h,cpp}  PadReport.{h,cpp}  VelocityMap.{h,cpp}  PadMatcher.{h,cpp}
          DestinationLearner.{h,cpp}  PressureEngine.{h,cpp}  Preset.{h,cpp}  Engine.{h,cpp}
  io/     Queue.h  PadSource.{h,cpp}  MidiLink.{h,cpp}  Hub.{h,cpp}  Log.{h,cpp}
  plugin/ TouchingPads.cpp
  presets/*.txt            generated once, then edited by hand
  tools/make_presets.py
  tests/  Check.h  one test file per core unit  data/*.csv
```

`core/` includes no VST3, ALSA or Linux header. Tests follow NI's style: `CHECK(expr)` prints the failing line, exit status is the number of failures.

**Build and test command**, used by every task (from Windows): `MSYS_NO_PATHCONV=1 wsl -u root bash /mnt/c/Users/rjrom/maschine/touchingpads/build.sh`. It configures as `spikes/build-spikes.sh` does, builds, runs all tests with the SDK's loader, runs NI's validator, and prints `ALL OK` last only if everything passed.

---

### Task 1: Skeleton, build script and knobs

**Files:** Create `touchingpads/CMakeLists.txt`, `build.sh`, `core/Events.h`, `tests/Check.h`, `plugin/TouchingPads.cpp`, root `.gitignore`.

**Interfaces produced** (`core/Events.h`, namespace `touchingpads`):
```cpp
struct PadEvent { int64_t ns; uint8_t pad, type; uint16_t value; };   // type 0 soft press, 1 hit, 2/3 release, 4 pressure
struct HostNote { int64_t ns; int instance; bool on; uint8_t pitch, velocity; bool playing; };
struct OutNote  { int64_t ns; int port; uint8_t channel; bool on; uint8_t pitch, velocity; };  // seen leaving Maschine; channel 0-15
struct Destination { int port = -1; uint8_t channel = 0; bool known() const { return port >= 0; } };
struct MidiMsg { int port; uint8_t status, d1, d2; };
```
Parameter IDs: 0 Preset, 1 Pressure mode, 2 Pressure curve, 3 Pressure start, 4 Smoothing, 5 Bank, 6 Program, 7 Program send, 8-31 CC knobs, 32 Output.

- [ ] **Step 1:** If the user agreed to git, run `git init` at the project root with `.gitignore` covering `downloads/`, `vendor/`, `device-export/`, `docs/sources/`, `spikes/**/logs*`, `spikes/**/out`, `*.so`. Otherwise skip every commit step in this plan.
- [ ] **Step 2:** Write `build.sh` and `CMakeLists.txt` on the pattern of `spikes/pad-tap`.
- [ ] **Step 3:** Write the plug-in: silent stereo output, one event input, the 33 parameters in ID order. Defaults: Preset first, mode Poly, curve Linear, start 5%, smoothing 25 ms (range Off to 100 ms), bank 0, program 0, send No. Unused CC knobs are titled `-`. Output shows `play a note`.
- [ ] **Step 4:** Run the build command. Expected: validator `0 tests failed`, then `ALL OK`.
- [ ] **Step 5: Device check** (ask first). Load it, turn every page. Expected: pages as in the spec, knob 1 of page 5 titled Output.
- [ ] **Step 6: Device check.** A temporary build whose Preset knob also sets Pressure mode through `performEdit` from `setParamNormalized`. If the Pressure mode knob moves on screen, presets set it that way in Task 7. If not, add a first position `Preset` to Pressure mode and Program send, as the spec's risk table says. Record the answer in `touchingpads/README.md`.
- [ ] **Step 7:** Commit `feat: TouchingPads skeleton`.

### Task 2: Follow the CHANNEL page

**Files:** Create `core/DestinationLearner.{h,cpp}`, `io/Queue.h`, `io/MidiLink.{h,cpp}`, `io/Hub.{h,cpp}`, `io/Log.{h,cpp}`, `tests/destination_test.cpp`. Modify `plugin/TouchingPads.cpp`.

**Interfaces produced:**
```cpp
class DestinationLearner {
public:
    void onHostNote(const HostNote &);
    void onOutNote(const OutNote &);
    Destination destination(int instance) const;
    int transpose(int instance) const;                 // out pitch minus host pitch
    void restore(int instance, Destination);           // from a saved project
    void remove(int instance);
    static constexpr int64_t kWindowNs = 20'000'000;
};
class MidiLink {                                       // Hub thread only
public:
    bool open();                                       // own ALSA client; subscribes to every readable port of client "Maschine 3"
    void poll(std::vector<OutNote> &out, int64_t now); // also rescans ports on ALSA announce events
    bool send(const MidiMsg &);                        // false if the port is gone
    int portByName(const std::string &);               // -1 if absent; ports keep their number while the process lives
    std::string portName(int port) const;
};
class Hub {                                            // one per process, never destroyed; thread runs while instances exist
public:
    static Hub &get();
    int add();  void remove(int instance);
    bool pushNote(const HostNote &);                   // audio thread, lock-free
    void setKnob(int instance, int param, double value); // audio thread, atomic store
};
```
`io/Queue.h` is the Vyukov queue from `spikes/pad-tap/Tap.h`, as `template <class T, size_t N> class Queue`.

A match is an out note with the same on/off and velocity as a host note within `kWindowNs`, in either order. It changes the destination only if exactly one instance has such a note; if several do, use the one whose current transpose fits, otherwise change nothing.

- [ ] **Step 1: Failing tests**
```cpp
// one instance, note 60 v80 at t=0, out note port 1 ch 7 pitch 60 v80 at t=2 ms
CHECK(l.destination(0).port == 1 && l.destination(0).channel == 7 && l.transpose(0) == 0);
// out pitch 72 for host 60                        -> transpose 12
// channel changes 7 -> 9 on the next note         -> destination channel 9
// out note arrives 2 ms BEFORE the host note      -> still learned
// instances 0 and 1 both get v80 within the window, no history -> both unknown
// same velocity 25 ms apart                        -> not matched
// restore(0, {1, 7}) then no notes                 -> {1, 7}
```
- [ ] **Step 2:** Run the build command. Expected: compile failure for the missing class.
- [ ] **Step 3:** Implement `DestinationLearner`; run until `ALL OK`.
- [ ] **Step 4:** Implement `MidiLink`, `Log` (own thread, SD card folder `TouchingPads/Logs/`, 5 MB cap) and `Hub`. The Hub loop wakes every 2 ms and on ALSA input. `send` goes direct to the kernel port that Maschine's port is connected to. Ignore clock events. Each learned destination is logged with the time difference between the two notes.
- [ ] **Step 5:** Make the Output knob show `<port name> ch N`, with N from 1.
- [ ] **Step 6:** Temporarily let CC knob 1 send CC 74 to the destination (Peak: use CC 79, resonance).
- [ ] **Step 7: Device check** (ask first). Play; switch the CHANNEL channel 8 to 10 and play again. Expected: Output follows, the CC knob moves the right synth, bend and mod arrive once (check with `aseqdump`). If the logged time difference ever exceeds 10 ms, raise `kWindowNs` to twice the largest.
- [ ] **Step 8: Device check.** Unplug and replug a USB MIDI device while loaded. Expected: no crash, log shows the port go and return, sending resumes.
- [ ] **Step 9: Device check.** Put poly and channel pressure in a pattern (`add_midi_events`) and watch Maschine's port. If Maschine sends them itself, the plug-in must ignore host pressure; if not, it forwards them. Record which in `README.md`; Task 5 uses it.
- [ ] **Step 10:** Commit `feat: follow the Sound's MIDI output`.

### Task 3: Pad source

**Files:** Create `core/PadReport.{h,cpp}`, `io/PadSource.{h,cpp}`, `tests/padreport_test.cpp`, `tests/padsource_test.cpp`, `tests/fakeusb.cpp`. Modify `io/Hub.cpp`.

**Interfaces produced:**
```cpp
int parsePadReport(const uint8_t *data, int length, int64_t ns, std::span<PadEvent, 21> out); // returns the count
class PadSource { public: bool start(std::string &why); void stop(); bool pop(PadEvent &); uint32_t dropped() const; };
```

- [ ] **Step 1: Failing tests** for the parser: `{02, 05,41,23, 09,4F,FF, 00,00,00, 07,40,01}` gives two events, (5, type 4, 291) and (9, type 4, 4095); a 64-byte report gives 21; a report with ID 01, one of length 2, and an empty one give 0; pad numbers above 15 are dropped.
- [ ] **Step 2:** Port `spikes/pad-tap/taptest.cpp` to `PadSource` (same checks, plus: with no libusb loaded, `start` returns false and `why` is not empty).
- [ ] **Step 3:** Run; expected failure. Implement by porting `tapIoctl`, `visit`, `protect`, `install` and `uninstall` from `spikes/pad-tap/Tap.cpp`, keeping every refusal check and the `RTLD_NODELETE` pin. The hook pushes whole reports; the Hub thread parses them.
- [ ] **Step 4:** Run the build command. Expected: `ALL OK`, including 40 on/off cycles under load with no lost transfer.
- [ ] **Step 5:** Commit `feat: read pad pressure`.

### Task 4: Match notes to pads

**Files:** Create `core/VelocityMap.{h,cpp}`, `core/PadMatcher.{h,cpp}`, `tests/matcher_test.cpp`, `tests/data/taps.csv` (copy of `spikes/pad-tap/logs2/tap-20261217-075810-765-0.csv`).

**Interfaces produced:**
```cpp
class VelocityMap {                                // press value -> velocity
public:
    VelocityMap();                                 // starts from kMeasured
    double expected(int pressValue) const;         // linear between points
    void learn(int pressValue, int velocity);
    bool trusted() const;                          // false after 3 misses in a row of more than 4; true again after 8 learned points agree
};
class PadMatcher {
public:
    static constexpr int kNoPad = -1, kHardest = -2;
    void onPad(const PadEvent &);
    void onNote(const HostNote &);
    int padFor(int instance, int pitch) const;     // 0-15, kNoPad or kHardest, for a sounding note
    bool owns(int instance) const;                 // this instance received notes of the current hold
    uint16_t value(int pad) const;                 // latest raw value
    int hardestHeld() const;                       // kNoPad if none
};
```
`kMeasured` (value, velocity): 3,5 8,9 16,13 25,16 39,20 64,26 87,30 119,35 164,41 214,47 258,51 307,56 357,60 455,67 538,72 651,78 768,84 864,88 959,91 1172,98 1498,106 1858,113 2766,123 4095,127.

Rules, in order, for a note-on (constants: `kPressWindowNs = 6'000'000`):
1. Notes of one block (`ns` equal) with equal velocity are one group. Among presses in the window that have no notes yet, take the one whose `expected` is nearest; on a tie of 1 or less, or when the map is not trusted, the earliest. The pad remembers the group's pitches.
2. A held pad of the owning instance that remembers the pitch, or the pitch minus 12, 24, 36 and so on.
3. Unknown held pads (arp): collect unmatched pitches since the set of held pads last changed. When one repeats, and the number of distinct pitches equals the number of unknown pads, pair them in ascending order. Pad order is `(3 - pad/4)*4 + pad%4`.
4. Otherwise `kHardest` if `!playing`, else `kNoPad`.

When rule 1 gives a pad a new pitch: if it differs from the remembered one by whole octaves, shift all remembered pads; otherwise clear the others. Ownership starts with rule 1 and ends when no pad is held; rules 2-4 apply only to the owner.

- [ ] **Step 1: Failing unit tests**
```cpp
// pads 10 (1085), 9 (1279), 8 (468) at 0, 12.0, 13.4 ms; notes 66 v95 at 0.8, then 65 v101 and 64 v68 at 14.8
CHECK(m.padFor(0,66)==10 && m.padFor(0,65)==9 && m.padFor(0,64)==8);
// pads 4 (179), 5 (155) at 0, 1.4 ms; 92,96,99 v43 at 1.5; 93,97,100 v40 at 4.4
CHECK(m.padFor(0,99)==4 && m.padFor(0,93)==5);
// arp octave: pad 12 plays 84, later 96 arrives while held               -> pad 12
// arp joins: pads 8,9,10 held, 64 known, cycle 64,65,66,64,65            -> 65 is pad 9, 66 is pad 10 from the second cycle
// OCTAVE+: pad 12 was 60, now 72; pad 9 remembered 65                    -> pad 9 remembers 77
// pattern note 50 while pad 12 is held, playing = true                   -> kNoPad; playing = false -> kHardest
// pressure (type 4) with no press                                        -> not held, owns() false
// press on pad 3, note goes to instance 1                                -> owns(1), not owns(0)
// presses with no note at all (choosing a pattern)                       -> owns() false for all
```
- [ ] **Step 2: Failing replay test** over `taps.csv`: every note-on within 6 ms after a press whose pad plays it in chromatic order (`60 + 24*(octave shift) + order`) must get that pad; expect 0 wrong. Print the number checked and require at least 70.
- [ ] **Step 3:** Run, see failures, implement, run until `ALL OK`.
- [ ] **Step 4: More recordings** (ask first; uses the installed PadTap). The user plays about 20 fast three-note chords, 10 with Harmonizer, 10 with the arp and added pads. Save as `tests/data/chords.csv`, add to the replay test. Expected: 0 wrong for plain chords and Harmonizer. If any are wrong, stop and bring the case to the user.
- [ ] **Step 5:** Commit `feat: match notes to pads`.

### Task 5: Curves and pressure out

**Files:** Create `core/Curve.{h,cpp}`, `core/PressureEngine.{h,cpp}`, `core/Engine.{h,cpp}`, `tests/curve_test.cpp`, `tests/engine_test.cpp`. Modify `io/Hub.cpp`.

**Interfaces produced:**
```cpp
int applyCurve(int curve, double start, int raw);   // curve 0 Soft 3 .. 3 Linear .. 6 Hard 3; raw 0-4095; returns 0-127
enum class Mode { Poly, Channel, Cc };
struct Settings { Mode mode; int curve; double start; int smoothingMs; int cc; };
class Engine {                                      // owns PadMatcher, DestinationLearner and one PressureEngine per instance
public:
    void onPad(const PadEvent &);  void onHostNote(const HostNote &);  void onOutNote(const OutNote &);
    void onHostPressure(int instance, int pitch, int value);   // only if Task 2 step 9 says so
    void set(int instance, const Settings &);
    void add(int instance);  void remove(int instance, std::vector<MidiMsg> &out);
    void tick(int64_t now, std::vector<MidiMsg> &out);         // every 2 ms
};
```
Curve: `x = max(0, (raw/4095 - start) / (1 - start))`, result `round(127 * pow(x, g))`, `g = log(T/127)/log(0.5)` with T = 96, 87, 76, (Linear g = 1), 51, 36, 22.

Pressure starts only after the note's `OutNote` was seen. Pitch sent is host pitch plus transpose. Smoothing glides linearly from the last sent value to the new one over `smoothingMs`. `tick` sends only changed values; when over 400 a second on a port, the oldest unsent notes go first and the rest wait with their newest value.

- [ ] **Step 1: Failing tests**
```cpp
// start 0, raw 2048: curves 0..6 -> 96,87,76,64,51,36,22; raw 0 -> 0 and raw 4095 -> 127 for all; start 0.05, raw 200 -> 0
// Poly: chord on 3 pads, raise pad 9 -> only 0xA0 for its note, on the learned port and channel
// Channel: pads at 1000 and 3000 -> one 0xD0 with the higher; CC mode -> 0xB0 with the set CC
// no pressure message before the OutNote; nothing at all while the destination is unknown
// note off -> value 0 is sent once; the next press starts from 0
// one pitch from two pads, one released -> falls to the other pad's value, not 0
// destination changes while held -> 0 to the old place, then the value to the new one
// mode Poly -> Channel while held -> 0xA0 value 0 for each note first
// smoothing 25 ms, step 0 -> 127: rises each tick, reaches 127 by 26 ms; Off: at once
// 16 pads changing every tick for 1 s -> at most 400 messages, and after they stop every last value is correct
// remove(instance) while held -> 0 for everything it raised
```
- [ ] **Step 2:** Run, see failures, implement, run until `ALL OK`.
- [ ] **Step 3:** Connect the Hub: each wake, drain the three queues, sort by `ns`, feed the Engine, `tick`, send.
- [ ] **Step 4: Device check, first useful version** (ask first). Peak channel 10 with `AftTouch` in a Mod Matrix slot, Artemis channel 8 with aftertouch routed. Hold a three-note chord and press one pad. Expected: only that note changes; arp and Harmonizer work; no stuck notes; `NRestarts=0`, no new overloads. The user judges smoothing at Off, 25 and 50 ms; set the default to their choice.
- [ ] **Step 5:** Commit `feat: polyphonic pressure`.

### Task 6: Save and load

**Files:** Modify `plugin/TouchingPads.cpp`, `io/Hub.{h,cpp}`. Create `tests/state_test.cpp`.

State: `lab::vst::writeState` with magic `TPAD`, version 1 and all 33 values, then `uint32` length and the UTF-8 port name, `uint8` channel, then `uint32` length and the preset text (empty until Task 7).

- [ ] **Step 1: Failing tests:** save and load gives the same values, port name and channel; a state cut off after any byte is refused without a crash and keeps current values; version 2 is refused; loading sends no MIDI message.
- [ ] **Step 2:** Implement; run until `ALL OK`.
- [ ] **Step 3:** Commit `feat: project state`.

### Task 7: Presets, CC knobs, program change

**Files:** Create `core/Preset.{h,cpp}`, `tools/make_presets.py`, `presets/peak.txt`, `artemis.txt`, `analog-four-mk2.txt`, `syntakt.txt`, `tests/preset_test.cpp`. Modify `plugin/TouchingPads.cpp`, `io/Hub.cpp`.

**File format:** one `key = value` per line, `#` comments, up to 24 `knob` lines.
```
name = Peak
pressure = poly            # poly, channel, or cc 74
program send = no
bank = none                # none, spread 8 (CC 0 = bank * 16 + 8), direct 4 (CC 0 = bank)
setup = cc 31 6            # optional, repeatable, sent when the preset loads
knob = Cutoff | cc 29 61 | 0-255
knob = Wave | cc 70 | 0-127
knob = Name | nrpn 1 20 | 0-127 | ch 14 | off, on
```
**Interfaces produced:**
```cpp
struct Knob { std::string name; int cc = -1, cc2 = -1, nrpnMsb = -1, nrpnLsb = -1, min = 0, max = 127, channel = -1; std::vector<std::string> values; };
struct Preset { std::string name; Mode pressure; int pressureCc; bool programSend; int bankKind; std::vector<std::array<uint8_t,2>> setup; std::vector<Knob> knobs; std::string text; };
std::optional<Preset> parsePreset(std::string_view text, std::string &error);
void knobMessages(const Knob &, double normalized, Destination, std::vector<MidiMsg> &out);
```
A CC pair sends `value >> 1`, then `(value & 1) * 64`. NRPN sends CC 99, 98, 6 and never 38.

- [ ] **Step 1: Failing tests:** the example above parses; Peak cutoff at 1.0 sends `29=127, 61=64`; NRPN order is 99, 98, 6; CRLF and a UTF-8 BOM load; a file cut off mid-line, a 25th knob, CC 128 and an unknown key are refused with the line number in `error`; a knob without a name is refused; every file in `presets/` parses, and none sends CC 38, 98-101 for Artemis or Typhon.
- [ ] **Step 2:** Implement the parser; run until `ALL OK`.
- [ ] **Step 3:** Write `make_presets.py` (run with `python -I`): reads `docs/synths/*.json`, takes the first three `suggestedPages` in order and each parameter's `shortName` (cut to 14 characters), CC numbers and range. Generate the four files, then check each by hand against its `docs/synths/*.md`. Syntakt's machine knobs are named `Syn A` to `Syn H`. Artemis has `setup = cc 31 6` and `bank = spread 8`.
- [ ] **Step 4:** Plug-in: built-in copies compiled in; files in `TouchingPads/Presets/` on the SD card replace a built-in of the same name or add to the list, read when the plug-in loads, sorted by name after the built-ins. A turned Preset knob applies after 400 ms still: titles change (`restartComponent(kParamTitlesChanged)`), pressure mode and program send are set the way Task 1 step 6 found, setup messages are sent. The project stores the preset's text and uses it over the file.
- [ ] **Step 5:** CC knobs send only on change, at most every 5 ms per knob. Program and Bank send only with Program send on Yes, 400 ms after the last turn; switching it to Yes sends the current program once.
- [ ] **Step 6: Failing tests then pass:** project load sends only `setup`; Program send No sends nothing; three quick program turns send one program change, bank first.
- [ ] **Step 7: Device check** (ask first). One Sound per synth. Expected: knob names change with the preset and move the named parameter on Peak and Artemis. Ask the user how Analog Four and Syntakt are connected, then check those too.
- [ ] **Step 8:** Commit `feat: synth presets`.

### Task 8: The remaining three synths

**Files:** Create `presets/typhon.txt`, `digitone-2.txt`, `tonverk.txt`.

- [ ] **Step 1:** Generate, then check by hand. Typhon: `bank = direct 4`, no RPN or NRPN. Digitone II and Tonverk: machine knobs named by position, as on Syntakt. All three: `pressure = channel`. Leave out Tonverk CC 19 and 27.
- [ ] **Step 2:** Run the build command. Expected: `ALL OK` (the Task 7 test covers all files).
- [ ] **Step 3: Device check** (ask first), per synth: notes, channel pressure after assigning aftertouch on the synth, three knobs per page. Fix names or numbers that are wrong and note them in `docs/synths`.
- [ ] **Step 4:** Commit `feat: Typhon, Digitone II and Tonverk presets`.

### Task 9: Hardening and handover

**Files:** Create `touchingpads/README.md` sections: install, remove, preset format, settings needed on each synth, what to do after a Maschine update.

- [ ] **Step 1:** Run the core tests with `-fsanitize=address,undefined` and the Hub and pad-source tests with `-fsanitize=thread` in a host build. Expected: no reports.
- [ ] **Step 2: Device check.** Three Sounds with TouchingPads, a pattern playing on two, the user playing the third. Expected: pressure reaches only the played synth, pattern notes stay unaffected.
- [ ] **Step 3: Device check.** One hour of normal use. Expected: `NRestarts=0`, no new overloads, no stuck notes, log under 5 MB.
- [ ] **Step 4: Device check.** Save, reopen and delete the plug-in in a project. Expected: same sound, nothing sent on opening but setup messages, no crash.
- [ ] **Step 5:** Draft the report to NI about missing pad pressure for the user to read; send nothing.
- [ ] **Step 6:** Commit `docs: TouchingPads guide`.
