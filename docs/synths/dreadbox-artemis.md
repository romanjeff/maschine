# Dreadbox Artemis: MIDI receive summary

6-voice analog polysynth. Based on the v1.2.0 manual and firmware 1.2.0 (27 May 2026), the latest found. Nothing here has been tested on hardware.

## Aftertouch

- **Receives polyphonic aftertouch: yes.** "Both Polyphonic Aftertouch and Channel Aftertouch are supported." (manual p.61)
- **Receives channel aftertouch: yes**, through the same AFTERTOUCH source.
- **Pressure does nothing until it is routed.** Menu > MOD MATRIX > AFTERTOUCH, then move a knob or slider to set an amount from -100 to +100 (p.58, 60-61).
- **Destinations:** any panel knob or slider, the effect sliders, and VCO 1 TUNE.
- **Not stated:** whether poly aftertouch acts per voice, and what happens when several keys drive a global target such as an effect. The manual and the 1.2.0 release notes (p.2) call LFOs and envelopes per voice for polyphonic targets and shared for global ones, but do not say it for aftertouch. Test this first.
- **Can be routed from the plug-in:** send CC 31 = 96 (AFTERTOUCH), then the destination CC as an amount (0 = -100, 64 = none, 127 = +100), then CC 31 = 6 (BASE). Example: CC 75 = 100 for LPF cutoff. The values 96 and 6 are our calculated centres; the manual gives no exact thresholds.

## Settings needed on the synth

| Menu item | Set to | Page |
|---|---|---|
| CHANNEL | The plug-in's channel, or OMNI (not MPE) | 62, 64 |
| CC IN | ON | 62, 64 |
| PC IN | ON, if using program change | 62, 64 |
| PITCH WHEEL | 1 to 12 semitones, matching the plug-in | 62, 64 |
| MOD MATRIX > AFTERTOUCH | At least one destination | 58, 60-61 |

Factory defaults for these are not documented.

## Channels, MPE, programs

- One channel, one sound. DIN and USB both carry MIDI (p.9).
- MPE is supported: lower or upper zone, 1 to 15 channels, timbre on CC 74. The manual gives the MPE bend range as both 0-96 (p.62) and 0-48 (p.64).
- 8 banks of 64 presets (p.11). Bank is CC 0 = bank number: A = 0, B = 1 ... H = 7; 7 and above all select H. The manual's "split across 0-127" (p.70) is wrong for firmware 1.2.x: values 8, 24, 40 ... all gave H. A program change alone selects within the current bank. Tested on hardware 2026-12-17 via TouchingPads.
- Program change 0-63 selects the 64 presets of the current bank; 64-127 are ignored and the Artemis stays on the last preset. Tested on hardware 2026-12-17 via TouchingPads (its Artemis preset has `programs = 64`).

## CC, NRPN, 14-bit

Every documented parameter is a 7-bit CC (p.70-79). No NRPN or 14-bit CCs are listed. All values span 0-127, including switches.

## Gotchas

- **CC 31 stays set.** If it is not on BASE, knobs edit modulation amounts instead of the sound. Send CC 31 = 6 when the preset loads.
- **CC 74 is not cutoff.** It is a modulation source. Cutoff is CC 75.
- **Do not send RPN or NRPN.** CC 6 is LPF EG amount, CC 38 is distortion type and CC 96 is instability, so those messages may change the sound (inference).
- **CC 10 and 11 are not pan and expression.** They are spread and VCA sustain. CC 65 chooses glide ON or AUTO.
- **Firmware matters.** 1.2.0 added options to CC 31, 44, 50 and 93, which moves their switch points. CC 77 is new. CC control needs 1.1.0 or later.
- **Repeated program changes are ignored** from 1.2.0 (release notes p.3). Resending the current program may not reload the preset.
- **Effect and sequencer CCs are numbered 1 to 5.** The names in the JSON come from the panel slider order and are inferred; most change with the effect type.

## Sources

All from Dreadbox.

1. [Artemis Product Manual v1.2.0](https://dreadbox-fx.com/wp-content/uploads/2026/05/ARTEMIS_Manual_v1.2.0.pdf): p.9, 11, 16-29, 37-64, 69-79
2. [Release Notes 1.2.0](https://dreadbox-fx.com/wp-content/uploads/2026/05/Artemis_1.2.0.zip) (PDF in the zip): p.2-4
3. [Release Notes 1.1.0](https://dreadbox-fx.com/wp-content/uploads/2025/08/Artemis_1.1.0.zip) (PDF in the zip): p.3-4
4. [CC List, 2025](https://dreadbox-fx.com/wp-content/uploads/2025/08/Artemis-CC-LIST.pdf): older firmware, used for comparison
5. [Digital Manual, 12 Sep 2025](https://dreadbox-fx.com/wp-content/uploads/2025/09/ARTEMIS-DIGITAL-MANUAL_12_09_2025.pdf): older firmware, used for comparison
