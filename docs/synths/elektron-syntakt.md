# Elektron Syntakt: MIDI receive summary

Based on the OS 1.42 manual. Data file: `elektron-syntakt.json`. "(3rd party)" marks forum evidence, not Elektron.

## Aftertouch

| | Receives? | Detail |
|---|---|---|
| Polyphonic (0xA0) | **Not documented, probably no** | The manual never mentions it. One user drives a Syntakt through a poly-to-channel converter (3rd party). |
| Channel (0xD0) | **Yes** | Up to 4 targets per Sound from the SYN, FLTR, AMP and LFO pages, each with its own depth (p.32). The manual says only "MIDI aftertouch command". |
| Sent by its own keys | Not documented | MIDI-machine tracks can send an AT value from a knob or LFO (p.59). |

**For the plug-in: send pad pressure as channel pressure on the track's channel.** Tracks are monophonic (3rd party), so nothing is lost on a single track. For chords, rotate notes over several track channels with the same Sound on each; every note then has its own pressure and bend.

Aftertouch does nothing until targets are assigned in each Sound: FUNC + SONG MODE > SETUP > AFTERTOUCH.

## Settings on the synth

- MIDI CONFIG > PORT CONFIG: INPUT FROM includes the port in use; RECEIVE NOTES on; RECEIVE CC/NRPN on (p.76-77)
- MIDI CONFIG > CHANNELS: track, FX and auto channels not OFF (p.77)
- MIDI CONFIG > SYNC: PRG CH RECEIVE on, for pattern changes (p.76)
- OS 1.40A or later, because earlier versions have mapping faults (below)

## Channels, notes, bend, program change

- Tracks 1-12 default to channels 1-12 (p.27). The auto channel reaches the active track. The FX control channel reaches the FX track, delay and reverb (p.77); it defaults to 13 (3rd party).
- Notes 0-11 trigger tracks 1-12 directly. Notes 12-84 play the active track; 60 is middle C (p.27).
- Pitch bend: PITCH BEND DEPTH, per Sound (p.31). Its range and default are not documented.
- Program change 0-127 selects patterns A01-H16, not Sounds (p.27). Bank select reception is not documented.
- MPE is not documented.

## SYN page: names depend on the machine

CC 17-24 (NRPN 1/1 to 1/8) address knobs A-H by position, not by function (p.115). The preset therefore needs a label set per machine: see `machines` in the JSON. Knob positions were read from the manual's screenshots because some machines skip knobs (CH CLASSIC uses only A, D, G and H).

- Knob D (CC 20) is a decay on every sound machine.
- Knob H (CC 24) is OVER, except on UT NOISE and UT IMPULSE, where it is LEV.
- Knob A (CC 17) is a tuning control, except on the UT machines.

Digital (tracks 1-8) and analog (9-12) tracks share the same CC numbers. The differences are the machine list, the filter type options, and Base/Width (CC 26/27), which exist only on digital tracks (p.52-53).

## CC, NRPN and 14-bit

- Every documented parameter has a CC, so the preset can be CC-only.
- 14-bit CC pairs: LFO speed (102/60, 112/62) and LFO depth (109/61, 119/63) (p.116).
- Filter cutoff has no CC LSB. Finer steps need NRPN 1/20 (3rd party).
- CC only, no NRPN: filter trig, LFO trig, VAL1-8, sustain, sostenuto, mod wheel, breath, and the FX filter envelope and pan.

## Gotchas

- **The same CC means different things by channel.** Cutoff is CC 74 on tracks but CC 70 on the FX track. CC 21-24 are SYN knobs on tracks but delay controls on the FX channel.
- Portamento time is CC 9. CC 5 is trig length.
- Mod wheel (CC 1) and breath (CC 2) need targets assigned per Sound, like aftertouch (p.32).
- Amp sustain and release work only with AMP MODE = ADSR (p.54). That mode has no CC listed.
- NRPN faults: amp envelope numbers clashed on OS 1.21A and earlier (3rd party); 1.30 fixed "some NRPN parameters". SY CHIP, BD ACOUSTIC, SD ACOUSTIC and HH LAB were mis-mapped for CC and NRPN until 1.40. FX filter pan had no CC until 1.40A (release notes).
- The manual gives no MIDI value ranges or switch steps. The JSON's 0-127 is the CC range, and its option lists are labels only.

## Sources

- [Syntakt User Manual ENG OS1.42 (260930)](https://www.elektron.se/media/2026/10/Syntakt-User-Manual_ENG_OS1.42_260930.pdf): p.27 notes and program change, 31-32 Sound setup, 50-71 parameters, 75-77 MIDI config, 91-114 machines, 115-118 CC/NRPN tables
- [Syntakt OS release notes](https://www.elektron.se/release-notes/syntakt-os-release-notes), to OS 1.42
- 3rd party, Elektronauts: [poly-to-channel converter](https://www.elektronauts.com/t/x/222203/3185), [monophonic tracks](https://www.elektronauts.com/t/polyphonic/173706), [channel rotation](https://www.elektronauts.com/t/x/247368/361), [NRPN faults](https://www.elektronauts.com/t/x/173511/396), [FX channel 13](https://www.elektronauts.com/t/x/219704)
