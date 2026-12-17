# Elektron Digitone II: MIDI receive summary

OS 1.12, manual dated 2026-11-25. Data file: `elektron-digitone-2.json`. Page numbers are the printed pages of the official manual unless marked third-party.

## Aftertouch

| Question | Answer |
|---|---|
| Receives polyphonic aftertouch (0xA0)? | **No**, on third-party evidence. Elektron does not state it. |
| Receives channel aftertouch (0xD0)? | **Yes.** Up to four destinations per preset. |
| Its own keys send it? | Not documented for the [TRIG] keys. MIDI-machine tracks can send aftertouch with the AT parameter (p.100). |

- **Official text:** "Opens a menu where you can assign up to four parameters to the MIDI aftertouch command" (p.39). It never says polyphonic or channel. The release notes up to 1.12 do not mention aftertouch.
- **Third-party evidence against poly:** for the Digitone II itself, Sound On Sound's review lists "No polyphonic aftertouch" as a con, CDM says it is "not there yet", and Elektronauts users say the same (2025-01-07 and 2025-12-11). On the original Digitone, a user found it ignores polyphonic aftertouch and reported that Elektron support confirmed this. None of these describes a 0xA0 test on OS 1.12.
- **For the plug-in:** this preset should default to channel pressure, for example the highest pressure among held pads. All held notes on the track then move together.
- **Destinations:** any SYN, FLTR, AMP, FX or MOD parameter, with a depth that offsets the track value (p.38-39).
- **MPE:** not mentioned anywhere in the manual or release notes.

## Required settings

1. SETTINGS > MIDI CONFIG > PORT CONFIG: INPUT FROM = MIDI, USB or MIDI+USB; RECEIVE NOTES on; RECEIVE CC/NRPN on (p.75).
2. SETTINGS > MIDI CONFIG > CHANNELS: track channel matches the plug-in; set FX CONTROL CH if you use send-effect knobs (p.76).
3. In each preset, PRESET SETUP > TRACK: assign AFTERTOUCH, MODULATION WHEEL (CC 1) and BREATH CTRL (CC 2) destinations, and set PITCH BEND DEPTH (p.38-39).
4. PLAY MODE = POLY for chords (p.37).

## Channel model

- 16 tracks, one channel each, default 1-16 (p.24, 76).
- AUTO CHANNEL plays and controls whichever track is active. Its default is not stated.
- FX CONTROL CH carries delay, reverb, chorus, compressor and master overdrive. Its default is not stated.
- Program change 0-127 selects **pattern** 1-128, not a preset (p.24). It needs PRG CH RECEIVE on (p.74). No incoming bank select is documented.
- Pitch-bend range and unit are not stated.

## CC and NRPN

- The JSON has 239 rows: 224 with a CC, 235 with an NRPN. Many rows share numbers because the SYN and filter machines reuse them. There are 93 distinct CC numbers and 149 distinct NRPNs.
- **SYN knobs depend on the machine.** Pages 1-4, knobs A-H, are always CC 40-47, 48-55, 56-63 and 70-77 (p.112-113). The JSON names them for FM Tone, FM Drum, Wavetone and Swarmer.
- **NRPN only:** LFO 3 and the Euclidean sequencer (p.114-115). Filter Trig and LFO Trig are CC only (p.112).
- **No 14-bit CC pairs:** the CC LSB column is blank throughout. The manual says to use NRPN for high-resolution parameters (p.112).
- **Where NRPN matters most:** FM Tone RATIO B (CC reaches only values 0-2, third-party data), ratio offsets, oscillator tune, filter frequency, and LFO speed and depth.
- **Value ranges are third-party.** The manual's tables give none, so min, max and switch values come from pencilresearch/midi. Switches take the raw index (0, 1, 2...), not a split of 0-127.

## Gotchas

- **Amp Sustain:** the manual prints CC 86, the same as Amp Decay (p.113). The JSON uses CC 87, from a third-party source that reports reading it from the OS 1.12 image. NRPN 1/33 is not in conflict. Test this one first.
- **CC numbers change meaning by channel.** CC 16 is filter frequency on a track channel and chorus depth on the FX channel (p.113, 115). The plug-in needs a second channel for FX knobs.
- **Low notes:** notes 0-15 trigger tracks 1-16 when the tracks are on their default channels. Note 127 (G10) on the FX control channel is tap tempo (release notes, OS 1.10). Chromatic play is documented for notes 16-84 only, with note 60 called C5 (p.24).
- **A preset file cannot know the loaded machine.** The SYN pages are only correct for the machine they are named after.
- **External mixer CCs:** the Input L and Input L R rows share the same CCs and NRPNs (p.116). The manual does not say which channel they use. The JSON assumes the FX control channel and marks this as inferred.
- **Machine selection:** NRPN 1/106 reportedly selects the SYN machine; users found no working way to select the filter machine (third-party, not in the manual).

## Sources

- Official: [Digitone II User Manual, OS 1.12](https://www.elektron.se/media/2026/11/Digitone-2-User-Manual_ENG_OS1.12_261125.pdf): p.23-24, 26, 37-39, 74-76, 89-105, 112-118
- Official: [Digitone II release notes](https://www.elektron.se/release-notes/digitone-ii), OS 1.00A to 1.12
- Official: [Japanese manual, OS 1.00A](https://www.elektron.se/media/2025/09/Digitone-II_UserManual_JP_OS1.00A.pdf): p.112, same CC 86 duplicate
- Third-party: [pencilresearch/midi](https://github.com/pencilresearch/midi), `Elektron/Digitone II.csv`, 2026-10-12
- Third-party: [Sound On Sound review](https://www.soundonsound.com/reviews/elektron-digitone-ii), [CDM launch article](https://cdm.link/elektron-digitone-ii-syntakt-130/)
- Third-party: Elektronauts [186090](https://www.elektronauts.com/t/186090) (original Digitone, poly aftertouch), [222352/480](https://www.elektronauts.com/t/222352/480) and [223090/59](https://www.elektronauts.com/t/223090/59) (Digitone II, poly aftertouch), and [258533](https://www.elektronauts.com/t/258533) (machine selection)
