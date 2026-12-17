Draft, not sent.

# Maschine+: pad pressure does not reach plug-ins or MIDI

**Device and versions:** Maschine+, Maschine 3.7.3, system 2.4.0, Custom VSTs on.

## What happens

The pads of the Maschine+ sense pressure. While a pad is held, the hardware reports its pressure over USB, for
each pad on its own, in 4,096 steps and about every 25 ms while it changes. It ends with 0 when the pad is let go.

Maschine does not pass this on:

- A custom VST3 instrument receives the notes of the pads, but no poly pressure events (`kPolyPressureEvent`).
- The MIDI output of a Sound carries the notes, but no aftertouch from the pads.

## What we expected

The README of your Maschine+ plug-in examples says: "Maschine+ sends polyphonic pressure for each pad. Zacken uses it to
open the filter of the note on that pad."

Maschine already uses the pressure itself: with the arpeggiator on, the velocity of the repeated notes follows how hard
the pad is being pressed at that moment.

## How to see it

1. Load a custom VST3 instrument that writes all its incoming events to a file. Play a pad, hold it and press harder.
   The file has the note-on and the note-off, and no pressure between them.
2. Set a Sound's CHANNEL > Output > MIDI to the MIDI output and connect a MIDI monitor. Do the same. The monitor shows
   the notes and no aftertouch.

## What a musician loses

Pressing harder on one note of a held chord, to open its filter or add vibrato, is one of the most expressive things a
pad can do. Today it does nothing, neither in a custom plug-in nor on a connected synth. Synths with polyphonic
aftertouch, such as the Novation Peak and the Dreadbox Artemis, cannot be played with it from the Maschine+, and synths
with channel aftertouch get none either.

## What we ask for

1. Send the pads' pressure to VST3 plug-ins as poly pressure events, as the README describes.
2. Send it to a Sound's MIDI output, with a choice of polyphonic aftertouch, channel aftertouch or off.
3. If this is already planned or needs a setting that we have missed, please tell us. Until then, a note in the README
   would help other developers.

<!--
For you, before sending. Delete this part.

Where each fact is recorded ("design" is docs/superpowers/specs/2026-12-17-melodic-midi-plugin-design.md; its mark
[measured] means seen on your Maschine+ with 3.7.3):

- No pressure to plug-ins or MIDI on 3.7.3: design, section "Intent" [measured].
- 4,096 steps (0-4095), about every 25 ms while changing, 0 at the end: design, "How it works", 1 [measured].
- Pads report continuous pressure over USB: also docs/maschine-plus/platform.md, the line "Input: one report for buttons
  and knobs, another for the 16 pads".
- A Sound's MIDI output carries the pads' notes: design, "How it works", 4 [measured].
- The arpeggiator's velocity follows the current pressure (228 of 237 notes within 1): design, "How it works", 2,
  "Velocity as evidence".
- NI's README: quoted from vendor/maschine-plus-sdk-examples/README.md; noted in docs/maschine-plus/plugins.md,
  section 7, "Polyphonic pressure". That page only says what NI documents, not what was measured.
- Peak and Artemis have poly aftertouch, the other synths channel aftertouch: design, "Intent" (your statement).

Please check before sending:

- MIDI output: docs/ has only the one sentence in "Intent", no recording of it. Repeat step 2 under "How to see it" with a
  MIDI monitor, without TouchingPads loaded.
- System 2.4.0: docs/ names it as the version of the documentation and the SDK, not as read from your device. Compare
  with SETTINGS > SYSTEM.
- If NI asks how the USB values were measured, decide yourself how much to say.
-->
