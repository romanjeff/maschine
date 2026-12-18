# Novation Peak: MIDI receive summary

Data file: `novation-peak.json`. Basis: User Guide v1.2 plus the 2.0/2.1 addenda. The 2.2 changes come from Novation's release notes as reproduced on a third-party site. Nothing here has been tested on hardware.

## Aftertouch
- **Polyphonic aftertouch (0xA0): received, per note.** User Guide p.27: "When polyphonic aftertouch is received, the pressure applied during a note event is interpreted as a modulation event for this one note only."
- **Channel aftertouch (0xD0): received**, through the same `AftTouch` modulation source (p.27).
- **Own keyboard:** none. Peak is a desktop module, so this is purely about what it receives.
- **Switching it on:** p.12 lists "Aftertouch" among the Settings-menu MIDI options and says they all default to On, but the settings pages (pp.34-35) show no such switch. Look for one if pressure does nothing. The patch needs a Mod Matrix slot with `AftTouch` as source A or B, a destination, and non-zero Depth. The init patch has every slot on Direct, so pressure does nothing there (p.39).
- **Destinations (pp.39-40):** oscillator pitch, VSync and shape; mixer levels; VCA level; filter drive, frequency and resonance; LFO 1/2 rate; envelope times; FM amounts. Firmware 2.0 adds pan, all-oscillator shape, and envelope delay/hold/sustain. The FX Mod Matrix also lists AftTouch; what it does with per-note pressure is not documented.
- **Possible shortcut, inferred:** the matrix is writable by NRPN, so the plug-in could set up pressure itself. Example for slot 16 to filter: 16:0=2, 16:1=0, 16:3=18, 16:2=64+depth. The index numbers come from the order of the firmware 1.2 lists, not a printed table. Firmware 2.0 added sources and destinations, so check the numbers on the unit. Also, this overwrites whatever the patch has in that slot.
- **MPE:** not mentioned in any official document read. Treat as unsupported.

## Settings on the synth
| Setting | Value |
|---|---|
| MIDI CONTROL > MidiChan | match the plug-in (default 1) |
| MIDI ENABLE > CC/NRPN | Receive or Rec+Tran (default Rec+Tran) |
| MIDI ENABLE > Bank/Patch | Receive or Rec+Tran (default Rec+Tran) |
| MISC > PatchCue | Off |
| Firmware | 2.2 or later, for CC-pair resolution |

## Channel, bend, program change
- One channel, one 8-voice part (p.35).
- Pitch bend defaults to +/-12 semitones, up to +/-24. It is set per oscillator and stored in the patch: NRPN 0:20, 0:29, 0:38, value 64 + semitones (pp.12, 18, 40-41).
- Program change 0-127 within banks A-D (pp.11, 35). Bank select: CC 0 = 0, then CC 32 = bank counted from 1 (A = 1, B = 2, C = 3, D = 4), then the program change. CC 0 = 1 alone is ignored. Tested on hardware 2026-12-17 via TouchingPads (the manual does not document the values).

## CC, CC pairs and NRPN
The JSON has 254 documented entries: 59 plain CCs (3 are mode messages), 18 CC pairs, 176 NRPNs, and arp clock rate, which has no MIDI control.
- **CC only:** envelope ADSR, resonance, drives, shape amounts, glide, effect levels and times.
- **CC pairs (0-255):** oscillator coarse/fine, LFO 2 > pitch, mixer levels, filter frequency, LFO 1 > filter, LFO 1/2 rate. Send the first CC = value >> 1, then the second CC = (value & 1) * 64. A forum user observed that encoding; Novation does not publish it. Sending only the first CC should give 128 steps.
- **NRPN only:** waveforms, filter shape/slope, unison, bend range, envelope velocity, most effect detail, arp, Mod Matrix, and everything added in 2.x.

## Gotchas
1. **Do not send CC38 in NRPN messages.** Peak uses CC38 for Oscillator 2 ModEnv2 > Pitch. Send CC99, CC98, CC6 only. All documented values fit in 7 bits; CC6-only reception is inferred and needs a hardware check.
2. **Several standard CC numbers mean something else here:** CC65 is Osc 3 Range, not portamento on/off. CC91 and CC93 are Mod Env 1 Decay and Release, not effect sends. CC71-73 are Osc 3 shape controls.
3. **Before firmware 2.2, the second CC of a pair was ignored,** so filter sweeps step more.
4. **Mod wheel, breath, expression and sustain CC numbers are not printed** in the Peak documents, so they are not in the JSON. The 2.1 addendum (p.15) only says wheel, breath and expression work over external MIDI.
5. **Switch labels are mostly inferred** from menu order; notes in the JSON say where.
6. **Firmware 2.x does not print NRPNs for** LFO 3/4 wave, rate and sync, FX Mod Matrix, envelope delay/hold/repeats, or delay mode. Fourteen candidates from a community database are kept apart in `thirdPartyParameters`.
7. `Atouch Scale` (64:3) is in the shared Peak/Summit list, but the feature is Summit-only (p.14).

## Sources
- [Peak User Guide, v1.2](https://fael-downloads-prod.focusrite.com/customer/dev/s3fs-public/downloads/Peak%201.2%20Manual%20-%20English.pdf): pp.9, 12, 18, 27 (aftertouch), 34-35 (settings), 37-40 (tables), 40-43 (MIDI list).
- [Summit and Peak 2.1 Addendum](https://fael-downloads-prod.focusrite.com/customer/prod/downloads/summit_peak_2.1_firmware_update_addendum_v1_english_en.pdf): pp.3-17 (features, fixes), 18 (MIDI list).
- [Summit and Peak 2.0 Addendum V2](https://fael-downloads-prod.focusrite.com/customer/prod/downloads/Summit%20&%20Peak%202.0%20Firmware%20Update%20Addendum%20V2%20English%20-%20EN.pdf): pp.14-15.
- [Firmware 2.2 release notes](https://keyboardchronicles.com/2023/08/13/novation-peak-and-summit-2-2-firmware-release-notes/): Novation text, third-party host.
- Third-party: [midi.guide CSV](https://raw.githubusercontent.com/pencilresearch/midi/main/Novation/Summit%20and%20Peak.csv); [Steinberg forum](https://forums.steinberg.net/t/hardware-synth-echoing-back-unrelated-midi-data-on-itself/977325) (CC38 problem); [Elektronauts](https://stage2.elektronauts.com/t/can-the-digitone-control-an-external-synths-cc-pair/134825) (pair encoding, seen only as a search excerpt).
- Not readable: Novation's online Peak guide returned HTTP 403. It may contain a newer MIDI list.
