# USB audio and built-in audio at the same time on Maschine+

Research of 2026-12-16, done with the device switched off. **Nothing here has been measured on the device.** Full findings with sources: `research.json`.

## Goals
1. Use the built-in inputs/outputs and a class-compliant USB device together (project 3).
2. Multitrack from Analog Four MKII, Syntakt, Digitone II and Tonverk (project 4).

## Designs compared
| | Bridge plug-in (P) | Virtual sound card (V) | USB gadget (G) |
|---|---|---|---|
| Idea | Maschine stays on `hw:Plus`; our VST3 opens the USB card | Maschine uses `snd-aloop`; a daemon links it to both cards | Maschine+ is a sound card for a computer |
| Meets goal 1 | Yes | Yes | No |
| Inputs | Not limited to Maschine's 8, if several outputs or instances work | 8 mono in total, a Maschine limit | - |
| Added to built-in output | 0 ms | about 5.8 ms | 0 |
| USB in to built-in out (calculated) | about 14-19 ms | about 26-29 ms | - |
| System update | Survives (SD card) | Must be reinstalled | Must be reinstalled |
| Main risk | A bug crashes Maschine | Timing runs in a non-real-time kernel worker; one late tick loses a period for good | Solves another problem |

**Recommendation: P, capture only at first. V is the fallback. G is a separate later idea.**

Unexamined option: an ALSA plug-in PCM inside Maschine's process through `~/.asoundrc` (native inputs without snd-aloop). Unknown whether Maschine would open it, and a mistake could leave it without audio.

## Facts that shape the work
- Two USB clocks drift, so the USB side needs adaptive resampling. ALSA `multi` does not do this.
- Elektron class-compliant audio is 48 kHz; Maschine+ runs 44.1 kHz by default.
- Individual Elektron tracks need Overbridge mode, which excludes class-compliant audio. Overwitch (GPLv3) defines A4 MKII 8, Syntakt 20, Digitone II 42, Tonverk 36 channels to the host. It needs a udev rule for vendor 1935.
- Playback TO Elektron boxes over class-compliant USB is often garbled on Linux; `implicit_fb=1` is the usual fix. Capture is reported to work.
- Multi-output plug-ins: extra stereo pairs appear as input Sources for other Sounds in the same Group (manual). Unproven for a custom VST3.

## Tests, in order
1. Look only: cards, `stream0`, USB layout, `maschine.service`, whether `snd-aloop` exists on the release image.
2. `arecord` the USB device for 10 minutes at FIFO 80 while Maschine plays.
3. Measure the clock difference; unplug and replug.
4. BusProbe: a test plug-in with 4 stereo outputs, a different tone on each.
5. Open the USB card from inside the plug-in, 30 minutes under load.
6. Optional, stops normal audio: does Maschine list a virtual card?

Exact commands are in `research.json` (checks[1].recommendation).

## User's USB audio devices (2026-12-16)

Owned: bento, OP-XY, Tonverk, Analog Four MKII, Syntakt, Digitone II. Nothing measured yet.

| Device | Multitrack to host | How |
|---|---|---|
| bento | 3 stereo pairs, mirroring analog outs 1-3 | standard USB audio expected; confirm with stream0 |
| OP-XY | 8 channels, needs OS 1.2.0 and "8 ch" USB audio mode | class compliance not confirmed; confirm with stream0 |
| Analog Four MKII | 8 | Overbridge mode (Overwitch count) |
| Syntakt | 20 | Overbridge mode (Overwitch count) |
| Digitone II | 42 | Overbridge mode (Overwitch count); open crackling report |
| Tonverk | 36 | Overbridge mode, OS 1.4.0+ (Overwitch count); support merged Nov 2026 |

Sources: 1010music release notes v1.5.30; synthtopia.com and synth-news.com on OP-XY OS 1.2.0; research.json for Elektron.
Order: bento and OP-XY first, then one Overbridge box (Syntakt or Analog Four MKII).
