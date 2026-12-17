# TouchingPads

A plug-in for the Maschine+ that makes no sound. It turns the pads and knobs into a controller for a hardware synth:

- **Pad pressure** goes to the synth as aftertouch, for each note on its own (Poly), for all together (Channel) or as a CC.
- **24 named knobs** (pages 2 to 4) send the CCs or NRPNs of your synth. A preset for each synth gives the names.
- **Program changes**, only if you switch them on.

Maschine itself sends the notes, pitch bend and mod wheel, as set on the Sound's CHANNEL > Output > MIDI page. The
plug-in finds out where they go from the notes you play, and sends to the same port and channel. Use one Sound for each
synth.

## Install and update

You need a Maschine+ with Custom VSTs unlocked (SETTINGS > SYSTEM > ADVANCED).

1. Switch the Maschine+ **off** and put its SD card in the PC. Never replace the file while Maschine runs, and never
   take the card out while a plug-in from it is loaded: Maschine crashes.
2. Copy the folder `TouchingPads.vst3` to `Native Instruments/VST/` on the card. Replace the old one, and keep
   **only one** copy on the card, backups under another name included.
3. Remove PadTap, the earlier test plug-in. The two must never be loaded together.
4. Put the card back, switch on, and press RESCAN at ADVANCED > VST > Custom VSTs.
5. Load TouchingPads (vendor Maschine Lab) on a Sound, choose the preset, and play a note. The Output knob on page 5
   shows the port and channel. Until it does, nothing is sent.

Aftertouch must also be assigned to something in the synth's own sound. The comments at the top of each file in
`presets/` say what to set on that synth.

## Knobs

| Page 1 | |
|---|---|
| Preset | The synth. Names, Pressure mode and Program send change at once; the synth gets the preset's setup messages when the knob has rested for 0.4 s |
| Pressure mode | Poly, Channel or CC |
| Pressure curve | Soft 3 to Hard 3, like the pads' velocity curves |
| Pressure start | Pressure below this is ignored |
| Smoothing | Longer is smoother, and later |
| Bank, Program | Sent together 0.4 s after the last turn of either, if Program send is Yes: turning only Bank sends the program too. Bank shows "-" if the preset has no banks |
| Program send | Switching it to Yes by hand sends the current program once, but not within 0.4 s after changing the preset or opening a project: then turn it to No and to Yes again |

Pages 2 to 4 are the preset's knobs; "-" means unused. Page 5 has only Output, and turning it does nothing.

Opening a project sends only the preset's setup messages. Choosing a preset never sends knob values or a program change.
The knobs keep their positions, so the first turn after either may make the sound jump.

The setup messages go out again when the Sound moves to another port or channel, and when a USB synth is plugged in
again. The plug-in cannot see a synth on the DIN output being switched on. If you switch it on late, send them by hand:
turn Preset to another one, wait a second, and turn it back. This also sets Pressure mode and Program send to the
preset's values. What you turn while the synth's port is missing is not
sent later.

## Your own presets

Peak, Artemis, Analog Four MKII, Syntakt, Typhon, Digitone II and Tonverk are built in. To change one or add
another synth, put text files in
`TouchingPads/Presets/` on the SD card (not inside `Native Instruments`), one per synth, ending in `.txt`. Switch the
Maschine+ **off** before you take the card out.

```
name = My Synth
pressure = poly            # poly, channel, or cc 74
program send = no
bank = none                # none, spread 8 (CC 0 = bank * 16 + 8), direct 4 (CC 0 = bank)
setup = cc 7 100           # optional, repeatable, sent when the preset loads; here: volume (CC 7) to 100
knob = Cutoff | cc 29 61 | 0-255
knob = Wave | cc 70 | 0-127
knob = Name | nrpn 1 20 | 0-127 | ch 14 | off, on
```

These lines only show the format; the numbers are in your synth's manual. `presets/peak.txt` is a good file to start from.

- A knob line is: name | what it sends | range | channel, if not the Sound's | names for the values, if wanted.
- `cc 29 61` is a pair of CCs for 256 steps. Use spaces between numbers, not commas.
- Up to 24 knobs; names have at most 14 plain letters, digits and signs. A preset's name has at most 24.
- A `#` after a space starts a comment, but not on the `name` line.
- A file with the name of a built-in preset replaces it. The others follow at the end of the list, sorted by file name.
- At most 64 files are read, each time the plug-in is loaded. A new file appears after loading the plug-in or the
  project again.
- A project that already uses a preset keeps its own copy, so a changed file does not change it. To use the changed file
  there, load a fresh TouchingPads on the Sound, choose the preset, and set its knobs again.

A file with a mistake is skipped, and the log says which line is wrong.

Knobs and program changes together send at most 300 messages a second to one port, so that notes are hardly held up. If
many knobs are automated at once, they take turns and move in coarser steps.

## Log

`TouchingPads/Logs/` on the SD card: one text file each time Maschine starts using the plug-in. Look there first when a
preset is missing, the pressure does not work, or a synth does not answer.

## Not yet tried on the device

Everything above passes its tests on a PC with a pretend synth. Not yet tried on the Maschine+ or a synth:

- whether Pressure mode and Program send visibly move when Preset is turned, and how many turns the 64 positions take
- how finely the knobs turn, above all those with 256 steps
- whether setup messages, knobs, banks and program changes do the right thing on each synth
- opening a project with the synth unplugged, then plugging it in
- pressure as poly or channel aftertouch or CC with these presets, and an hour of normal playing
