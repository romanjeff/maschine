# TouchingPads

A plug-in for the Maschine+ that makes no sound. It turns the pads and knobs into a controller for a hardware synth:

- **Pad pressure** goes to the synth as aftertouch, for each note on its own (Poly), for all together (Channel) or as a CC.
- **24 named knobs** (pages 2 to 4) send the CCs or NRPNs of your synth. A preset for each synth gives the names.
- **Program changes**, only if you switch them on.

Maschine itself sends the notes, pitch bend and mod wheel, as set on the Sound's CHANNEL > Output > MIDI page. The
plug-in finds out where they go from the notes you play, and sends to the same port and channel. Use one Sound for each
synth. Choose the synth's port there (for DIN, Maschine Plus MIDI 1), never the port named TouchingPads: that one feeds the
Sound's notes into the plug-in, so nothing reaches the synth and the plug-in has nothing to follow (seen 2026-12-17).

## Install and update

You need a Maschine+ with Custom VSTs unlocked and switched on (SETTINGS > SYSTEM > ADVANCED).

1. Switch the Maschine+ **off** and put its SD card in the PC. Never replace the file while Maschine runs, and never
   take the card out while a plug-in from it is loaded: Maschine crashes.
2. Copy the folder `TouchingPads.vst3` to `Native Instruments/VST/` on the card. Replace the old one, and keep
   **only one** copy on the card, backups under another name included.
3. Remove PadTap, the earlier test plug-in. The two must never be loaded together.
4. Put the card back, switch on, and press RESCAN at SETTINGS > SYSTEM > ADVANCED > Custom VSTs.
5. Load TouchingPads (vendor Maschine Lab) on a Sound, choose the preset, and play two notes. The Output knob on page 5
   shows the port and channel. Until it does, nothing is sent.

Why two notes: one that goes to another synth at the same moment and equally hard could be a coincidence. If the notes
go out transposed, the two must be different ones. Two notes of a chord will do.

Outside Keyboard mode each pad plays its own Sound, so press the same pad twice. With a transposed MIDI output that is
not enough: switch to Keyboard mode and play two different keys.

Aftertouch must also be assigned to something in the synth's own sound. The comments at the top of each file in
`presets/` say what to set on that synth.

## Remove

1. Switch the Maschine+ **off** and put its SD card in the PC.
2. Delete the whole folder `Native Instruments/VST/TouchingPads.vst3`.
3. If you like, delete the folder `TouchingPads` too. It holds the logs and your own presets.
4. Put the card back, switch on, and press RESCAN as above.

Projects that were saved with the plug-in lose its settings: preset, knob positions and place. If you want to go back
to it, do not save such a project without the plug-in, or save it under another name.

Everything of the plug-in is on the card. Notes, pitch bend and mod wheel come from Maschine, so they still reach the
synth.

## After a Maschine update

An update can change how Maschine reads its pads. The plug-in checks this each time it starts, and leaves the pressure
off if anything is not as it knows it. Notes, pitch bend, mod wheel, knobs, presets and program changes do not depend
on it.

1. Check that Custom VSTs is still switched on, and press RESCAN.
2. In an empty project, load TouchingPads on a Sound. Play, press harder, and turn a knob on page 2.
3. Take TouchingPads out of the Sound again, switch off, take the card out, and read the newest log on the PC:

| The log says | It means |
|---|---|
| `pad pressure: on`, and `pad events:` with a number above 0 near the end | The pads are being read |
| `no pad pressure: switched off by pads-off.txt` | You have switched it off, see below |
| `no pad pressure:` and another reason | The pressure is off; the rest works |
| `pad pressure: on`, but `pad events: 0` although you played | The pads send something that the plug-in does not know. No pressure; the rest works |
| `no MIDI output of 'Maschine 3' yet`, and no later line with `Maschine's port` | The plug-in does not find Maschine's MIDI output. No pressure, and knobs at most in projects that already know their synth. Maschine's notes go on |

The check cannot notice everything: if the pressure is there but feels wrong, do not trust it either. You cannot repair
any of this with a setting. It takes a new version of the plug-in, and the log is what is needed to make it. If Maschine
crashes, see "If something is wrong".

**Switching the pad pressure off.** Reading the pads is the one thing the plug-in does inside Maschine itself. To have
all the rest without it, put a file `pads-off.txt` into the folder `TouchingPads` on the card, next to `Presets` and
`Logs`. It may be empty. Use it if Maschine crashes or the pads misbehave after an update, or to try the plug-in
carefully after one: first with the file, then without. It is read when the first TouchingPads is loaded. Windows may
hide the ending: the file must not be called `pads-off.txt.txt`.

## Knobs

| Page 1 | |
|---|---|
| Preset | The synth. Names, Pressure mode and Program send change at once; the synth gets the preset's setup messages when the knob has rested for 0.4 s. So resting that long on another preset while you scroll sends that one's setup |
| Pressure mode | Poly, Channel or CC |
| Pressure curve | Soft 3 to Hard 3, like the pads' velocity curves |
| Pressure start | Pressure below this is ignored |
| Smoothing | Longer is smoother, and later |
| Bank, Program | Sent together 0.4 s after the last turn of either, if Program send is Yes: turning only Bank sends the program too. Bank shows a letter, or "-" if the preset has no banks |
| Program send | Switching it to Yes by hand sends the current program once, but not within 0.4 s after changing the preset or opening a project: then turn it to No and to Yes again |

Pages 2 to 4 are the preset's knobs; "-" means unused. Page 5 has only Output, and turning it does nothing.

Opening a project sends only the preset's setup messages. Choosing a preset never sends knob values or a program change.
The knobs keep their positions, so the first turn after either may make the sound jump.

The setup messages go out again when the Sound moves to another port or channel, and when a USB synth is plugged in
again. The plug-in cannot see a synth on the DIN output being switched on. If you switch it on late, send them by
hand: turn Preset to another one, wait a second, and turn it back. This also sets Pressure mode and Program send to
the preset's values. What you turn while the synth's port is missing is not sent later.

## Your own presets

Peak, Artemis, Analog Four MKII, Syntakt, Typhon, Digitone II and Tonverk are built in. To change one or add another
synth, put text files in `TouchingPads/Presets/` on the SD card (not inside `Native Instruments`), one per synth,
ending in `.txt`. Switch the Maschine+ **off** before you take the card out.

```
name = My Synth
pressure = poly            # poly, channel, or cc 74
program send = no
bank = none                # none, direct N (CC 0 = bank), cc32 N (CC 0 = 0, CC 32 = bank + 1); N = 1-16 banks
programs = 128             # optional: programs per bank, 1-128; 128 if the line is missing
setup = cc 7 100           # optional, repeatable, sent when the preset loads; here: volume (CC 7) to 100
knob = Cutoff | cc 29 61 | 0-255
knob = Wave | cc 70 | 0-127
knob = Name | nrpn 1 20 | 0-127 | ch 14 | off, on
```

These lines only show the format; the numbers are in your synth's manual. `presets/peak.txt` is a good file to start from.

- `bank` says how the synth chooses a bank before the program change, for N banks (1 to 16): `direct N` sends
  CC 0 = bank, counted from 0 (Artemis: A = 0 to H = 7); `cc32 N` sends CC 0 = 0 and then CC 32 = bank, counted
  from 1 (Peak: A = 1 to D = 4). The Bank knob shows A, B, ... and stays on the last bank when turned further.
- `programs` is how many programs one bank has. The Program knob always has 128 positions; past the last program it
  stays there, shows that number and sends nothing more (Artemis: `programs = 64`, as it ignores 64 to 127).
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

## If something is wrong

Page 5 of the knobs and the newest log (see below) answer most questions.

**Maschine does not start, or crashes with the plug-in**

1. Switch the Maschine+ off; holding the power button shuts it down. Only then take the SD card out.
2. On the PC, keep a copy of the newest log, then delete the folder `Native Instruments/VST/TouchingPads.vst3`.
3. Put the card back and switch on. Give it three minutes before you switch it off again, even if the screen stays dark:
   after three failed starts in a row the Maschine+ starts its recovery system, and switching off early can count as
   one. The recovery system alone is no reason to reset anything.
4. Your sound is back to what it was without the plug-in; what you had not saved is lost. If the trouble stays, it is
   not the plug-in, which is only on the card.

If it crashed only when you played the pads or loaded the plug-in, `pads-off.txt` is worth a try: see "After a Maschine
update".

**No pressure**

1. Output on page 5 must show a port and channel. If it says "play two notes" or "(not connected)", check the port on
   CHANNEL > Output > MIDI (the synth's port, not TouchingPads) and the cable, then play two notes (see "Why two notes" above). If it says "no MIDI", restart Maschine.
2. Turn a knob on page 2. If the synth ignores that too, check its channel and whether it receives CCs.
3. If the knobs work: is aftertouch assigned to something in the synth's sound? Does Pressure mode suit the synth? Is
   Pressure start too high?
4. Look for `no pad pressure:` in the log. If the reason names PadTap or a second copy of TouchingPads, remove that one.
   If it is `pads-off.txt`, delete that file from the card. Otherwise see "After a Maschine update".

Only the pads you play give pressure, not a pattern or an external keyboard. A pattern in the same Sound that plays a
note in the same few milliseconds as a pad press can briefly take that pad's pressure.

**The wrong synth answers**

1. Look at Output on page 5. After a change on the CHANNEL page the plug-in follows after two notes, so play two.
2. If Output stays wrong, stop the pattern and play two notes, one after the other. When two Sounds play the same notes at the same
   time, the plug-in cannot tell them apart and stays where it was.
3. If Output is right, look for a second synth or track that listens to the same port and channel.

For each change the log has a line that begins like `instance 0: 'Maschine Plus MIDI 1' ch 8`. It counts the plug-ins
from 0.

**The pressure is stuck**

1. If a note goes on sounding, that is a note without an end, not pressure. Notes come from Maschine, not from the
   plug-in.
2. If new notes sound as if pressed, play the same note again in the same Pressure mode, press, and let go: at the
   end the plug-in sends 0.
3. Look in the log for `cannot send to` and `pressure is left on`: the synth was unplugged or its port was gone while it
   still had pressure. When the port comes back while the plug-in is loaded, the 0 is sent then.

**A preset is missing**

1. The file must be in `TouchingPads/Presets/` on the card and end in `.txt`.
2. Load the plug-in again: it reads the files only then. Your own presets come after the built-in ones, unless they
   have the name of a built-in one.
3. Look in the log for `preset file` and the name of your file. The rest of the line says what is wrong and where, for
   example `line 5: pressure must be poly, channel, or a CC as in 'cc 74'`.

## Log

`TouchingPads/Logs/` on the SD card: usually one text file for each start of Maschine with the plug-in, with date
and time in the name. Switch the Maschine+ **off** before you take the card out. At 5 MB a file gets no more lines of the kinds that come all the time (`notes to pads`
and `stats`), and at 6 MB it ends.

Its first line has the version and the commit it was built from: send it along with any question. Lines that help when
something is missing:

| Line | What it shows |
|---|---|
| `stats:` | every 10 s if something moved: what came from the pads, from Maschine and out of it, and what was sent |
| `unmatched:` | the first notes whose partner was not found, with the nearest one |
| `nearest press:` | the first notes with the pad press that fits them, and the velocity it should have |

## Not yet tried on the device

Everything above passes its tests on a PC with a pretend synth. Not yet tried on the Maschine+ or a synth:

- whether Pressure mode and Program send visibly move when Preset is turned, and how many turns the 64 positions take
- how finely the knobs turn, above all those with 256 steps
- whether setup messages, knobs, banks and program changes do the right thing on each synth
- opening a project with the synth unplugged, then plugging it in
- pressure as poly or channel aftertouch or CC with these presets, and an hour of normal playing
- removing the plug-in while a project still uses it, and the steps for a Maschine that does not start
