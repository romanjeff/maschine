# Melodic MIDI plug-in for Maschine+: design

Status: approved by the user, 2026-12-17. Name: **TouchingPads** [user].

Marks used below: **[user]** decided by the user, **[call]** my call, open to change, **[measured]** seen on the user's Maschine+ 3.7.3.

## Intent

Maschine+ pads sense pressure, but Maschine 3.7.3 does not pass it to plug-ins or MIDI [measured], despite what NI's README says. This plug-in makes the pads a melodic controller for hardware synths: each pad's pressure goes out as aftertouch, and the knobs become named controls for the connected synth.

It is for one person playing their own rig: Peak and Artemis (polyphonic aftertouch), and Analog Four MKII, Syntakt, Typhon, Digitone II and Tonverk (channel aftertouch). [user]

**Success:** hold a three-note chord on Peak or Artemis, press harder on one pad, and only that note changes. It feels playable, notes never hang, and the arp still works.

## Goals

Must have
1. Per-pad pressure out to the port and channel set in the Sound's CHANNEL > Output > MIDI page. The plug-in has no port or channel control. [user, 2026-12-17]
2. Pressure as poly aftertouch, channel aftertouch or a CC, set per preset and changeable on a knob. [user]
3. Selectable pressure curves, like the pads' velocity curves. [user]
4. Presets per synth with named CC knobs. [user]
5. Program and program send (yes/no) on page 1. [user] Bend and mod come from the Smart Strip, which Maschine sends to the synth itself [measured], so the plug-in has no knobs for them. [user, 2026-12-17]
6. The arp, Harmonizer chords and Keyboard mode's octave, root and scale keep working, with pressure. [user]
7. If the pressure source is unavailable, everything else still works. [call]

Should have: smoothing, bank select, pressure start threshold, aftertouch from an external keyboard passed through.

## Non-goals

- Octave, root and scale in the plug-in: Keyboard mode has them. [user]
- Faking polyphony on the five channel-aftertouch synths, for example by rotating channels. [user]
- The drum plug-in (on hold), recording pressure into patterns, trigger conditions, USB audio, Overbridge: later projects. [user]
- Pressure into onboard NI synths. It is the user's second priority, but Maschine gives plug-ins no note output [measured], so it needs its own test of a virtual MIDI port back into Maschine. The pressure code is kept separate from the MIDI output so it can be reused. [call]
- Editing presets on the device.

**Anti-goals:** crashing Maschine in a set, hanging notes, changing a synth's sound when a project loads, blocking Maschine's audio thread.

## Constraints

- VST3 instrument on the SD card (`Native Instruments/VST/`), built with the NI SDK like the spikes. Silent stereo output.
- Runs inside Maschine as user `ni-maschine`. A crash takes Maschine down.
- Maschine marks neither live nor pattern notes [measured], so the plug-in must tell them apart itself.
- Knobs appear in parameter order, eight per page, and parameter IDs never change once saved.
- `process()` never allocates, locks, or touches ALSA or files.
- A plug-in can send notes, bend, mod and channel pressure to DIN, and the Smart Strip reaches it (about every 12 ms). Tested on Artemis and Peak, 219 notes on and off, no errors [measured].
- DIN carries about 1,000 three-byte messages a second.
- Custom plug-ins need an unlocked device with Custom VSTs on.

## Approaches considered

| | What | Trade-off |
|---|---|---|
| **A. Plug-in that reads the pad data (chosen)** | Watches the panel's USB reports from inside Maschine | Full 12-bit pressure, arp free. Depends on how Maschine's USB library is loaded; an update may disable it |
| B. Arp as carrier | Turn very fast arp repeats into pressure | No hooking, but the arp is lost and patterns fill with repeats. Rejected by the user |
| C. A plus a Maschine screen script | Octave on two screen buttons | Dropped: Keyboard mode's buttons already work, and scripts crashed Maschine once |

The user picked A without octave controls on 2026-12-17.

## How it works

```
pads --USB--> Maschine's libusb --(watch)--> pad tracker --+
                                                           +--> note/pad matcher --> curve, smoothing --> MIDI thread --> DIN / USB
Maschine --notes, knobs, strip--> process() ---------------+
```

**1. Pad source.** Same method as `spikes/pad-tap`: replace libusb's one pointer to `ioctl`, call the real one, and copy reports with endpoint 0x84 and report ID 0x02. It refuses to start unless exactly one such pointer is found and it leads to the normal `ioctl`. One source per process, shared by all instances, removed when the last one stops. If it cannot start, pressure is off and notes, knobs and strip work normally; the log says why.

Facts it relies on [measured]: values 0-4095; a new value about every 25 ms per pad while changing; a final 0 on release; pad index 12 is bottom left and 3 is top right.

**2. Matching notes to pads.** A pad's note is learned, never assumed, because Keyboard mode's octave, root and scale change it.

Pad events carry a type: 0 soft press, 1 hit, 2 and 3 their releases, 4 pressure. Only types 0 and 1 count as a press; pressure alone does not.

*Learning from a press.* Maschine sends a pad's note 0.2-3.2 ms after its press [measured, 72 separate presses]. The note's velocity is a fixed, rising function of the press value (no contradictions in those 72), so it identifies the pad when several are pressed almost together. Within 6 ms of a press, notes are matched by velocity first and press order second. All notes of a Harmonizer chord arrive in one block with one velocity, so they all go to that pad. This gives the right answer for the two near-simultaneous chords in the recordings. If the user changes the pad velocity setting, the plug-in relearns the function from single presses and uses order meanwhile.

*Remembering.* Each pad's note or notes are kept after release. If a pad then gives a different note, its octave, root or scale changed: a shift of whole octaves moves every remembered pad, anything else clears the others.

*Arp.* The arp sends notes on its own beat, so a pad added to a running arp gets no note near its press. Such a note goes to the held pad that remembers it, or remembers it whole octaves lower. If held pads are still unknown, the plug-in waits for one arp cycle and pairs the new notes with the unknown pads in ascending order. Only then does each note follow its own pad.

*Velocity as evidence* [added after the PC tests with the user's recording, 2026-12-17]. An arp note carries the velocity of its pad's *current* pressure (228 of 237 certain arp notes within 1), not of the press; an arpeggiated Harmonizer's added notes carry that of the press. This is used in two ways, both only while the learned velocity function is trusted:
- A note whose velocity clearly does not fit a pad (more than 4 off) is not given to that pad, even if the pad remembers the pitch.
- A note that fits exactly one held pad goes to that pad, but only while an arp is seen running on it (its own pitch sounded again within 2 s). Otherwise a pattern with a constant velocity in the same Sound would take the pad.

Two pads that land in one block with equal velocity are paired low to high. After a change of the velocity setting the function is learned afresh; in simulations 3 to 9 of the next 200 presses get no pressure. The exact rules are in `touchingpads/core/PadRules.h`.

Known limit: a pattern in the same Sound that plays the held pad's own pitch looks like an arp.

*Anything else.* While the transport is stopped, an unmatched note follows the hardest-pressed held pad. While it plays, an unmatched note gets no pad pressure, because it is probably from the pattern. [call] A pattern note with the same pitch as a held pad does share its pressure: to the synth they are the same note.

*Several instances.* Only the instance that receives the notes of a press may use pad pressure, until all pads are released. The others ignore the pads. Pads used for other things, such as choosing patterns, give no note and so no pressure.

**Pressure from Maschine itself** (stored in a pattern, or from an external keyboard) is passed on per note. If a pad also drives that note, the higher value wins.

**3. Pressure out.**
- *Poly:* one message per sounding note, with its pad's pressure. Two pads on one note: the higher wins.
- *Channel:* the highest pressure among held pads. [user agreed]
- *CC:* as channel, sent on the preset's CC number.
- Pressure is sent only after its note-on, only when the 7-bit value changes, and is returned to 0 as soon as the note ends.
- **Curve:** Soft 3, Soft 2, Soft 1, Linear, Hard 1, Hard 2, Hard 3. Half pressure gives 96, 87, 76, 64, 51, 36, 22. Applied to the 12-bit value.
- **Pressure start:** pressure below this is sent as 0, and the range above is rescaled, so playing lightly adds none. Default 5%. [call]
- **Smoothing:** Off, or a glide between the 25 ms updates; longer means smoother and later. Default one update (25 ms). [call]
- Output is limited so pressure can never delay notes: notes go first, and pressure is thinned to at most 400 messages a second on DIN, shared by all instances.

**4. Notes and destination.** Maschine sends the Sound's notes itself, as set on its CHANNEL > Output > MIDI page. The plug-in sends no notes; otherwise every note would play twice. Maschine also sends the Smart Strip's bend and mod (CC 1) there [measured]; the plug-in must not repeat them. It adds pressure, CCs and program changes to the same port and channel.

A plug-in cannot read that page, so it learns the destination. It subscribes to Maschine's ALSA output ports, which are open to other programs (199 notes seen on channel 8; after the user switched the CHANNEL page to 10, the next note came on 10 [measured]), and matches each note Maschine sends to the note the plug-in just received, by time, velocity and pitch difference. This gives the port, the channel and Transpose. Pressure therefore always follows its note out.

- The last known destination is saved in the project and used until two notes in a row agree on another place [changed after the final review, 2026-12-17: one match could be a coincidence with another Sound]. If the MIDI output is transposed, the two must differ in pitch. Pressure and CCs therefore follow a change on the CHANNEL page from the second note on; until then a CC still goes to the old place. With none known, nothing is sent.
- If two Sounds could match, the destination stays as it was until a clear match.
- Page 5 shows the learned port and channel as the text of a knob that does nothing when turned (Maschine hides read-only parameters [measured]).
- Destination "None" means no notes and no pressure. MIDI goes out from its own thread, never from `process()`.

**5. Nothing hangs.** Note-offs are Maschine's job. The plug-in returns pressure to 0 when a note ends, the destination or pressure mode changes, or the plug-in stops.

**6. Trigger conditions later.** They need the plug-in to hold back notes, which it cannot do while Maschine sends them. That project will need a second mode in which the plug-in sends the notes, with CHANNEL output set to None and its own port and channel. Not built now; the MIDI output code should allow it.

## Knobs

| Knob | Page 1 |
|---|---|
| 1 | Preset |
| 2 | Pressure mode (Poly / Channel / CC) |
| 3 | Pressure curve |
| 4 | Pressure start |
| 5 | Smoothing |
| 6 | Bank |
| 7 | Program |
| 8 | Program send (No / Yes) |

Pages 2-4 are 24 named CC knobs from the preset. Page 5 has one knob, Output, showing the learned port and channel. Unused knobs show "-" and send nothing.

- Program and Bank are sent only when Program send is Yes, 400 ms after the knob stops. Switching Program send to Yes sends the current program once.
- Loading a project sends **nothing** to the synth, except the preset's setup messages (below). CC knobs send only when turned or automated, so the first turn may jump. [call]

## Presets

One text file per synth on the SD card, in `TouchingPads/Presets/`, editable on a PC. The plug-in reads them when it loads. The project stores a full copy of its preset, so it still opens the same way if the file changes or disappears.

Changing Preset loads the CC names and sets pressure mode and program send. It does not change where MIDI goes: use one Sound per synth, each with its own CHANNEL output. The seven built-in presets are also inside the plug-in, so it works without any files. A faulty file is skipped with a line in the log.

Bank does something only for presets with a known method: Artemis (CC 0, 8 banks spread over 0-127) and Typhon (CC 0 = 0-3, third-party source). Peak's bank message is undocumented and stays off until tested. The Elektrons document none.

A file holds: name, pressure mode (and CC number), program send default, bank method, setup messages, and up to 24 knobs (name, CC, second CC or NRPN if needed, range, optional value names, optional separate channel).

| Preset | Pressure | Notes for the preset |
|---|---|---|
| Peak | Poly | NRPN only through CC 99/98/6, never CC 38. CC pairs need firmware 2.2+. The patch needs AftTouch in its Mod Matrix |
| Artemis | Poly | Setup message CC 31 = 6. No RPN or NRPN. Cutoff is CC 75. Aftertouch must be routed on the synth |
| Analog Four MKII | Channel | Program send off (selects patterns). The macro page may need the performance channel (8 by default, forum report): test |
| Syntakt | Channel | Program send off. Synth-page names depend on the machine |
| Typhon | Channel | No RPN or NRPN. Firmware 4.2+ map |
| Digitone II | Channel | Program send off. Synth-page names depend on the machine |
| Tonverk | Channel | Program send off |

Program send defaults to No for every preset. On Syntakt, Digitone II and Tonverk, the machine-dependent knobs are named by position ("Syn A" to "Syn H") in the main preset; copies with real names for a favourite machine can be added as extra files. [call] Knob pages start from the first three `suggestedPages` in `docs/synths/*.json`; the user called the first page of each for the four priority synths "a nice start". None of the chosen pages needs a second channel, but the file format allows one. Each synth also needs aftertouch assigned in its own sound; the settings are in `docs/synths/*.md`.

## Testing

On the PC: matcher tests fed by the recorded logs in `spikes/pad-tap/logs*`, curve values, stuck-pressure tests (change destination, mode or preset while holding), destination matching with several Sounds, preset parsing with broken files, the pad-source tests from the spike, NI's validator.

On the device, always in an empty project first: each step in the milestones below, then one hour of normal use with no crash, audio dropout or hanging note.

## Milestones

1. **Follow the CHANNEL page.** Learn the destination, send CCs and channel pressure there. *Check: change channel between Artemis and Peak on the CHANNEL page and a CC knob follows; bend and mod arrive once, not twice.*
2. **Poly pressure.** Pad source, matcher, curves, smoothing. *Check: one note of a held chord changes on Peak and Artemis; arp and Harmonizer work.* This is the first useful version.
3. **Presets and named CCs** for the first four synths, program and bank. *Check: one Sound per synth, each with the right knob names.*
4. **Channel pressure synths** and the remaining three presets. *Check: each synth responds.*
5. **Hardening.** Long run, updates, missing ports, install notes.

## Risks

| Risk | Effect | Plan |
|---|---|---|
| A Maschine update changes how USB is read | Pressure stops | Startup checks; everything else keeps working. Ask NI to pass pad pressure on |
| A bug crashes Maschine | Lost set | Small pad source, PC tests, one-hour run, autosave |
| A plug-in may not be able to move its own knobs when the preset changes | Screen shows old values | Test early. Otherwise those knobs get a "From preset" position |
| The destination is learned wrongly or late | Pressure reaches the wrong synth | Change it only on a clear match; show it on page 5; test with several Sounds playing |
| 25 ms updates sound stepped | Rough filter sweeps | Smoothing, judged by ear on Peak |
| Arp with Harmonizer and several pads | Some notes follow the wrong pad or none | Remembered chords cover most cases. [call] Accept the rest |
| Matching rules rest on few chord recordings | Wrong note gets pressure | Record more fast chords with PadTap before milestone 2, and replay them in PC tests |

## The rig

Rig so far [user]: Artemis on MIDI out, channel 8; Peak on the same output, channel 10.

## Left to the builder

File format, class structure, exact smoothing method, log format, timing constants (within the limits above), and how the pad source is shared between instances.
