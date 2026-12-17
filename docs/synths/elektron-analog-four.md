# Elektron Analog Four (MKI and MKII): MIDI receive summary

Covers OS 1.56, the latest for both generations (checked 2026-12-16). The MKI and MKII MIDI charts list the same numbers, so one preset serves both. Data: `elektron-analog-four.json`.

## Aftertouch

- **Polyphonic aftertouch (0xA0) in: not documented, treat as unsupported.** Neither manual mentions it. A forum user states the A4 has none (third-party). Test on the unit before relying on it.
- **Channel aftertouch (0xD0) in: yes.** The manual says "up to 5 PARAMETER page parameters can be assigned to the MIDI after touch command" (MKII p.36, MKI p.35). It does not name the message type; channel pressure is the conventional reading.
- **Switch it on per Sound:** Sound Settings > AFTERTOUCH > [YES], pick destinations and depths, then save. With nothing assigned, pressure does nothing.
- **Sends it from its own keys:** no. The Analog Four has no aftertouch keyboard; the Analog Keys does.
- **Plug-in consequence:** this preset should send channel pressure, for example the highest pressure among held pads.
- **Possible route to per-note pressure (untested):** put the same Sound on tracks 1-4 and send each note, with its own channel pressure, on channels 1-4.

## Settings needed on the synth

MKI path: GLOBAL > MIDI CONFIG. MKII path: [GLOBAL SETTINGS] > MIDI CONFIG.

1. PORT CONFIG > INPUT FROM: MIDI, USB or MIDI+USB, to match the cable.
2. PORT CONFIG > RECEIVE NOTES: on.
3. PORT CONFIG > RECEIVE CC/NRPN: on.
4. CHANNELS: check the track, PERF and AUTO channels.
5. SYNC > PRG CH RECEIVE: on, only if you want program change.
6. KIT > POLY CONFIG: give the track several voices if you want chords.

## Channels

| Target | Default channel |
|---|---|
| Tracks 1-4 | 1-4 |
| FX track | 5 |
| CV track | 6 |
| Performance | 8 |
| Auto (active track) | 9 |

The defaults come from Elektronauts posts, not the manual. Channel 9 plays whichever track is selected; channels 1-4 always hit the same track.

## CC, 14-bit and NRPN

- **CC covers normal playing:** filters, envelope times, levels, sends, LFO speed and depth, and the ten performance macros.
- **14-bit CC pairs (LSB = CC + 32):** both oscillator pitches, both filter cutoffs, all envelope and LFO depths, mod wheel and breath. Use them for smooth cutoff sweeps.
- **NRPN only, synth tracks:** detune, keytracking, AM, sync mode, oscillator retrig, vibrato fade, filter 2 type, envelope shapes and gate lengths, all modulation destinations, LFO fade, phase, mode and waveform.
- **NRPN only, whole track:** every FX track and CV track parameter.
- **NRPN MSB picks the block:** 0 = macros, 1 = synth, 2 = FX, 3 = CV. Send FX numbers on the FX channel and CV numbers on the CV channel.

## Pitch bend and program change

- **Pitch bend has no fixed range.** It is routed per Sound to up to 5 parameters (MKII p.35, MKI p.35). Route it to oscillator pitch to get a normal bend.
- **Program change selects patterns, not Sounds.** There are 128 patterns, so 0-127 should map to A01-H16 (inferred). Bank select is not mentioned.
- **MPE** is not mentioned.

## Gotchas

- **CC 64 is macro F and CC 11 is macro E.** A forwarded sustain or expression pedal will move them.
- **The channel for incoming macro CCs is not stated.** The chart says they affect "all tracks". Try the PERF channel first.
- **Macros do nothing until set up in the kit.** On the MKII, [FUNC]+[QPER] also mutes them (p.27).
- **"Bend Amount" (CC 85)** is the automatic pitch bend at note start, not MIDI pitch bend.
- **Two volumes:** CC 7 is the Sound volume, CC 95 is the track level.
- **Mute (CC 94):** the chart does not say which value mutes.
- **Chart gaps in both manuals:** PWM Speed has no NRPN LSB (use CC 73 and 82). Noise Color and oscillator Fine Tune have no entry.
- **Switch and selector values** are not documented; only the 0-127 range is.

## MKI and MKII differences

- **MIDI numbers:** none.
- **Menus:** different numbering and key names, same options.
- **USB:** MKI Full Speed, MKII High Speed (both p.13).
- **MKII only:** QPER key, and Outbox 8 features added in OS 1.55D and 1.56. Neither changes MIDI receive numbers.

## Sources

Official:
- [Analog Four MKII User Manual, OS1.56](https://www.elektron.se/media/2026/10/Analog-Four-MKII-User-Manual_ENG_OS1.56_260930.pdf): p.26-30, 35-36, 38, 58-62, 87-100, MIDI chart p.101-109
- [Analog Four User Manual (MKI), OS1.56](https://www.elektron.se/media/2026/10/Analog-Four-User-Manual_ENG_OS1.56_260930.pdf): p.34-35, 58-62, MIDI chart p.98-106
- [Analog Keys User Manual, OS1.56](https://www.elektron.se/media/2026/10/Analog-Keys-User-Manual_ENG_OS1.56_260930.pdf): printed p.30 and Appendix D, cross-check only
- [Analog Four/Keys OS release notes](https://www.elektron.se/release-notes/analog-four-keys-os-release-notes), 1.51 to 1.56

Third-party (Elektronauts forum):
- [Default channels](https://www.elektronauts.com/t/analog-four-mkii-midi-settings/60246), post 1, and [topic 11301](https://www.elektronauts.com/t/11301), posts 2 and 15
- [No poly aftertouch or MPE](https://www.elektronauts.com/t/207264/21), post 21
