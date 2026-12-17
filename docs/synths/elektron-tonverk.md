# Elektron Tonverk: MIDI receive summary

Based on the OS 1.5.1 manual and release notes (both 2026-12-09). Page numbers are from that manual. Full parameter list: `elektron-tonverk.json`.

## Aftertouch

| Type | Received? | Evidence |
|---|---|---|
| Polyphonic (0xA0) | No | Third party only. Four Elektronauts users say so (2026-02-22, 02-24, 04-08 and 05-25). Elektron's manual and release notes never mention poly aftertouch. |
| Channel (0xD0) | Yes | Manual p.55 documents "the MIDI aftertouch command"; two of the same users say it means channel aftertouch. |
| Sent by its own keys | Not documented | MIDI-machine tracks can send aftertouch from the AT parameter (p.106), type not stated. |

- **For the plug-in:** the Tonverk preset should send channel aftertouch, for example the highest pad pressure, instead of 0xA0.
- **Destinations:** up to four parameters per track, each with a bipolar depth. Set them in TRACK SETUP ([FUNC] + [TRIG]) > TRIG > AFTERTOUCH (p.54-55). Until one is assigned, aftertouch does nothing.
- **Check on the hardware:** all the user reports predate OS 1.4.0 to 1.5.1. Those release notes list no change, but a quick 0xA0 test would settle it.

## Required settings

1. MIDI CONFIG > PORT CONFIG: RECEIVE NOTES on, RECEIVE CC/NRPN on, and INPUT FROM set to the port in use: DIN MIDI, USB 1 or USB 2 (p.80).
2. MIDI CONFIG > CHANNELS: give the track a channel, not OFF (p.80).
3. TRACK SETUP > TRIG: assign AFTERTOUCH, MODULATION WHEEL (CC 1) and BREATH CONTROLLER (CC 2), and set PITCH BEND DEPTH, for each track (p.54-55).
4. MIDI CONFIG > SYNC > PROG CH RECEIVE: on only if you want pattern changes (p.80).

## Channel model

- There is one channel per track: 1-8 audio, 9-12 bus, 13-15 send FX, 16 mix. Track N defaults to channel N (p.38), and channels are freely assignable since OS 1.4.0.
- AUTO CHANNEL plays and controls whichever track is active (p.81). Its default is not documented.
- A CC can mean different things on audio, bus, send and mix tracks, so the JSON lists them by `section`.
- MPE is not mentioned.

## CC, NRPN and 14-bit

- **CC:** audio tracks use 79 CCs: 75 from the table (p.131-133), plus CC 1 and 2 (p.55) and CC 64 and 66 (OS 1.3.0 release notes).
- **NRPN only:** LFO fade, waveform, phase and trig mode; mod envelope stages; retrig; filter envelope delay and reset; key tracking; amp mode and reset (NRPN MSB 0, p.133-134).
- **Subtracks machine:** per-subtrack control is by NRPN. MSB 1-8 selects the subtrack, with 53 parameters each (p.134-135).
- **14-bit:** the table is headed "CC MSB" but gives no LSB numbers, so treat CCs as 7-bit. NRPN reaches the full parameter range since OS 1.3.1.
- **Pitch bend:** depth is in semitones per track; range and default are not documented.
- **Program change:** 0-127 selects patterns 1-128 (A01-H16), not presets (p.30). No bank select is documented for receive.

## Gotchas

- A track on the same channel as AUTO receives no MIDI at all (p.81).
- The SRC, FLTR and FX CCs are knob positions, so their meaning changes with the loaded machine. CC 74 (cutoff) and CC 75 (resonance) are the safest fixed labels; on a Subtracks track use NRPN for both.
- CC 19 and, on Wavefinder, CC 27 select a sample or wavetable slot. Sweeping them changes the sound source, so the suggested pages leave them out.
- The Subtracks machine plays only from notes 60, 62, 64, 65, 67, 69, 71 and 72 (p.30).
- Use OS 1.5.1. Earlier versions had wrong or missing mappings, and incoming program changes could hang the unit before OS 1.4.0.
- Elektron gives no value tables, so switch thresholds and option values need testing on the unit.
- The knob names in the JSON notes are read from the manual's screens and text order (p.90-103), not from a CC table.

## Sources

- Elektron, [Tonverk User Manual ENG OS1.5.1 (261209)](https://www.elektron.se/media/2026/12/Tonverk-User-Manual_ENG_OS1.5.1_261209.pdf): p.16, 30, 38, 54-55, 80-81, 90-107, 131-135.
- Elektron, [Tonverk OS Release Notes](https://www.elektron.se/release-notes/tonverk-os-release-notes), OS 1.0.1 to 1.5.1.
- Third party, aftertouch type only: Elektronauts [238273/1012](https://www.elektronauts.com/t/tonverk-technical-q-a/238273/1012), [238273/1018](https://www.elektronauts.com/t/238273/1018), [215901/4152](https://www.elektronauts.com/t/215901/4152) and [251089/2](https://www.elektronauts.com/t/arturia-keystep-for-tonverk/251089/2).
