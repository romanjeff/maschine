# PadProbe device test (throwaway)

Version 0.2.1. Status 2026-12-16: built with the 2.4.0 SDK, validator 47/47, logging checked offline. MIDI sending and
live knob renaming have NOT run anywhere yet. Save your project first: a plug-in crash takes Maschine down.

## Install
1. Eject the SD card from Maschine+ (FILE menu), put it in the PC.
2. Merge `sd-card/Native Instruments` from this folder into `Native Instruments` on the card. Put the card back.
3. SETTINGS > SYSTEM > Button 2 (ADVANCED). First time: read the caution, then UNLOCK (permanent, "may void warranty").
4. Select the VST tile, switch Custom VSTs on (Button 5), press RESCAN, then LIST. Expect PadProbe and Zacken.

Never remove the card while a plug-in from it is loaded: Maschine crashes.

## Tests, in a new empty project
| # | Do | Look for |
|---|---|---|
| 1 | Load **Zacken** (vendor Maschine Plus Lab) on a sound, SHIFT + KEYBOARD, hold two pads, press one harder | That note alone gets brighter: pads send poly pressure to plug-ins |
| 2 | Load **PadProbe** (vendor Maschine Lab Spikes) on another sound. Hold pads, press harder and softer, one and then several | Logged. Page 2 "Pad Press" may move too |
| 3 | PITCH, slide the strip. MOD, slide the strip | Knobs 7 and 8 move |
| 4 | Turn knob 3 (Preset) to Synth A, then Synth B | Do the names over knobs 4-6 change? Does the value over knob 5 show a name? |
| 5 | Connect a synth or MIDI monitor to DIN out. Turn knob 1 to the first port, wait a second, play and press | Notes and poly pressure arrive |
| 6 | Repeat 5 with Maschine's own MIDI output for that port switched the other way in SETTINGS > MIDI | Does it still work? Shows whether Maschine blocks the port |
| 7 | Play PadProbe from an external poly-aftertouch keyboard, if you have one | Logged |
| 8 | Switch on the arp for PadProbe, hold pads and vary pressure | Logged: does pressure still arrive? |

## Results
Set knob 1 to Off, remove both plug-ins (or open an empty project), eject the card. The logs are in `PadProbe/` on the card.
If that folder is missing, they went to /tmp on the device, which a restart clears.

## Added 2026-12-16
- Octave: with PadProbe loaded, press KEYBOARD, then OCTAVE+ (Button 6), and play a few pads. Expected in the log: notes shifted by 12.
- Screen files: on the ADVANCED page select Custom Resources, switch it on (Button 5), press EXPORT (Button 7) and wait until it
  finishes. Bring back the exported `Built-in` folder too: it shows whether Buttons 5/6 can become OCTAVE-/OCTAVE+ on our plug-in's page.
- On the plug-in page, note what Buttons 4 to 8 show, with and without SHIFT.

## Sequencer checks (PadProbe 0.2.0), for trigger conditions
Two knobs on PadProbe's page 2: **Condition** and **Notes Back**. Condition is only logged; it does not drop notes yet.
1. **Song position:** record a one-bar pattern on the PadProbe sound, press PLAY and let it repeat at least 4 times. Change the
   tempo once while it plays. Then STOP and PLAY again.
2. **Value per step:** press STEP. Hold a step that has a note, go to page 2 if needed, and turn Condition to 1:2. Give another step
   FILL. Let the pattern repeat at least 4 times. Note whether the knob on screen follows the steps.
   Then duplicate the pattern: are the values copied too?
3. **Notes back, plug-in output:** stop. Set Notes Back to "Plug-in out". Press one pad at a time, about a second apart. Look through
   the other sounds' Input > MIDI settings: is PadProbe offered as a source? Select it if so. Any sound an octave up?
4. **Notes back, MIDI port:** set Notes Back to "MIDI port". In SETTINGS > MIDI, look for an input called "PadProbe" or "notes back" and switch
   it on. Load any synth on another sound and focus it, or set its Input > MIDI to that port. Play PadProbe from a pattern, one note at a time.
5. **Live or sequenced:** set Notes Back to Off. Let a pattern with a few low notes play, and over it play only high notes on the pads.
   Do it again with the arp on, and once while recording. The log's `flags` column should differ between the low and high notes.
6. Set Notes Back to Off before you remove the plug-in.
