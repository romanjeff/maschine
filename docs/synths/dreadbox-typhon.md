# Dreadbox Typhon: MIDI receive summary

Firmware 4.2 CC map (April 2026 manual). The latest firmware on the Dreadbox support page (checked 2026-12-16) is 4.2.1 (July 2026), whose notes list only two bug fixes. Page numbers refer to the 4.2 manual unless stated.

## Aftertouch

- **Polyphonic aftertouch (0xA0): unknown.** The manual lists only "Aftertouch" among accepted messages (p.23) and never says which kind. No source found confirms or rules out 0xA0.
- **Channel aftertouch (0xD0): yes, inferred.** It is the usual meaning of a plain "Aftertouch" entry, and a forum user reports Digitakt aftertouch moving the parameters chosen on the Typhon's aftertouch page. The manual does not state the message type.
- The synth is monophonic, so per-note pressure could only ever act on the one sounding note.
- **Turn it on:** Menu > 6 Aftertouch > pick a target > set amount 0-100 (p.20-21). With every amount at 0, nothing happens. Routing is stored per preset, so save it.
- **Targets:** the 40 modulation targets (p.11): pitch, wave, cutoff, resonance, EG levels and times, VCA, modulator rates and depths, FX parameters, sequencer division and tempo. That all 40 apply to aftertouch comes from the Preset Manager's data schema and forum posts, not the manual.
- It has no keyboard, so it does not generate aftertouch itself.
- **Plug-in default:** send channel pressure from the hardest-pressed held pad. Keep 0xA0 as an option until tested.

**Test:** set Menu > 6 Aftertouch > VCF LP cutoff to 100 and lower the cutoff. Hold a note, send only 0xA0 for that note, then only 0xD0, and listen for the filter.

## Required synth settings (p.20, p.22)

| Menu path | Setting |
|---|---|
| 10 Global settings > 1 Midi channels > Input | Plug-in channel, or All |
| 10 > 3 Port Configuration > Inputs | Include the port in use (DIN or USB) |
| 10 > 4 MIDI CC > CC IN | Enable |
| 10 > 4 MIDI CC > CC Handling | Overriding (Additive adds to the stored value) |
| 10 > 5 MIDI PC > PC IN | Enable, if using program change |
| 6 Aftertouch | At least one non-zero amount, saved in the preset |
| 9 Pitch wheel | Bend range, 1-12 semitones |

## Channel model

Monophonic on one input channel (1-16 or All). The factory default channel is not documented. No MPE.

## CC, NRPN, 14-bit

- 100 CCs, all 7-bit. No NRPN or 14-bit controls are documented. The manual gives numbers and names but no value ranges, so 0-127 in the JSON is the protocol range.
- Program change is supported: 256 presets in banks A-D of 64 (p.9). Bank Select as CC0 = 0-3, then PC 0-63, is **third-party information**.

## Gotchas

- **Never send RPN, NRPN or an MPE setup message.** CC98-101 are FX3 type, sequencer length, division and probability; CC6 and CC38 are filter EG level and M2 wave level. A pitch-bend-range RPN would change the sound.
- **The CC map changed in 4.2.** Older charts are wrong: cutoff was CC4 and is now CC74.
- CC10, 11 and 65 are filter sustain, filter release and M3 custom 3 level, not pan, expression and portamento.
- The manual prints CC71 as "VCO RESONANCE". It is treated here as the filter resonance knob.
- Playing notes while the internal sequencer runs transposes the sequence (p.19).
- FX and modulator parameter meanings change with the selected type or mode; see the notes in the JSON.
- FX type ranges (0-5, 0-4, 0-4) match a third-party 4.2 template. Modulator mode 0-3 comes from a pre-4.2 table and is unconfirmed on 4.2. Value mappings for glide mode, legato and sequencer controls were not found.
- Since firmware 3.1.1, loading a preset resets CC values to 0 (Dreadbox notes quoted on Elektronauts p.57).

## Sources

Official:
- [Typhon User's Manual, firmware 4.2, April 2026](https://dreadbox-fx.com/wp-content/uploads/2026/04/Typhon-Users-Manual_2026.pdf): p.8-9 controls and presets, p.10-13 modulators and targets, p.14-16 effects, p.20-22 menu, p.23-24 MIDI implementation
- [Release notes 4.2.1, 4 July 2026](https://dreadbox-fx.com/wp-content/uploads/2026/07/Typhon-Updater-4.2.1-windows.zip): PDF in the zip, p.1
- [Preset Manager 4.2.0](https://dreadbox-fx.com/wp-content/uploads/2026/04/Typhon-Preset-Manager-4.2.0-Windows.zip): embedded preset schema, inspected without running the app
- [Manual, firmware 3, December 2020](https://cdn.shopify.com/s/files/1/0527/2557/9960/files/Typhon-Users-Manual.pdf): p.22, old CC list, comparison only

Third-party:
- [pencilresearch CC database](https://raw.githubusercontent.com/pencilresearch/midi/main/Dreadbox/Typhon.csv): all 100 CC numbers agree with the manual
- [Komplete Kontrol template for firmware 4.2](https://community.native-instruments.com/discussion/47108/template-dreadbox-typhon): FX type ranges, bank select 0-3
- [typhon_randomiser table](https://github.com/fletchjeff/typhon_randomiser): switch value order, pre-4.2
- [Elektronauts thread](https://www.elektronauts.com/t/dreadbox-typhon/134235): p.57 preset load, p.87 bank select, p.113 aftertouch
- [Unofficial Typhon Wiki](https://dreadboxunofficial.github.io/TyphonWiki/docs/midi/midi-cc/): bank select, firmware 2.0.2
