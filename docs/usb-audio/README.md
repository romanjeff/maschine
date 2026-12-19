# USB audio and built-in audio at the same time on Maschine+

Research of 2026-12-16. Only what is under "Measured" comes from the device; the rest is calculated or documented. Full findings with sources: `research.json`.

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

## Measured on the Maschine+ (2026-12-17, 3.7.3, no USB device attached)

- `hw:Plus` is itself a USB device: 4 out, 2 in, 24 bit in S32_LE, 44.1-96 kHz, asynchronous with its own feedback endpoint. Maschine runs it at 44.1 kHz, 128 x 2.
- One USB controller (`xhci_hcd`, one interrupt, all on core 1) serves the pads, built-in audio and any USB device.
- `snd-aloop.ko` exists on the release image, so the virtual sound card fallback needs no extra kernel module.
- Card "MAS" is the MIDI side of the port to a computer; it has no audio.

## Decision

The user asked for this to be built alongside TouchingPads (2026-12-17). Approach: bridge plug-in, capture first. Work happens on branch `usb-audio`.

## M0 results on the device (Task 12, 2026-12-18, Maschine 3.7.3 at 44.1 kHz)

**Step 1: multi-output plug-ins and process() calls** (`spikes/bus-probe`, commit 71cb912):
- Outputs 2-4 of a plug-in on Sound 1 are offered as audio input sources of other Sounds ("A1:S1 - Group A1: BusProbe-2/-3/-4", values `A1:S1-2`..`-4`). With Sound 1's output set to None, Sound 2 fed from `A1:S1-3` brought the master meter from 0 to 0.126, the plug-in's level of -18 dB. **One Receiver can feed several Sounds.**
- Muting Sound 1 (`muted`) does not stop its extra outputs from feeding Sound 2. The master meter did not react to `muted` or `audio_mute` at all: it seems to be taken before the mute.
- process() runs continuously, about 347 calls per second of 128 frames, when idle, muted, stopped and playing. A muted Sound gets no note events.
- **`continuousTimeSamples` is not supplied:** `kContTimeValid` is never set, and the field holds a constant (160). `kSystemTimeValid` is not set either. The state is 0x3600 when stopped and 0x3602 when playing: tempo, time signature, cycle, musical position, and `projectTimeSamples` while playing. **On the device the Receiver uses its fallback clock** (`ProcessClock::blockStart` with `ctsValid=false`). The PC tests used the cts path only, so Task 13 is the first real test of the fallback.

**Step 2: system** (over SSH):
- `/proc/asound/Plus/pcm0p/sub0/status` is RUNNING, and `hw_ptr` advanced about 44,400 frames in one second. The card supports 44100, 48000, 88200 and 96000, and the current rate is 44100.
- `maschine.service`: User=ni-maschine (uid 808, groups disk, input, audio, ni-registry, messagebus). PrivateDevices, PrivateTmp and ProtectSystem are all off, and LimitRTPRIO=97.
- A file in `/dev/shm` made by root with group audio and mode 0660 was read by uid 808, also through Maschine's own mount namespace (`/proc/<pid>/root`).
- With the Syntakt and A4 MKII plugged into the Maschine+ (Overbridge mode), both appear as ALSA cards (2 and 3, at usb-0000:00:15.0-3.1 and -3.2).

**Step 3: delay compensation** (`spikes/latency-probe`, commit 5936880):
- Setup: LatencyProbe on Sound 1, panned left. It reports 1000 samples and clicks at the note's sample offset. Zacken on Sound 2, panned right, reports none and is about 17 samples late. Both play notes at ticks 0 and 1920. The group was exported over MCP (16-bit, 44.1 kHz).
- Onsets: left at 0 / 44099 / 88199, right at 19 / 44118 / 88220.
- **Maschine applies no plug-in delay compensation in the export.** With compensation, the right side would start about 1000 samples later. The Receiver's reported latency therefore does nothing, and its fixed delay has to be offset by hand (the Receiver's Offset knob) or accepted.
- LatencyProbe's "Latency" parameter is not shown on Maschine's pages, so the 0 setting could not be used.

**Step 4: boxes plugged into the Maschine+** (Syntakt and A4 MKII in Overbridge mode on a USB hub at port 3; bento on port 4):
- `lsusb -t`: the Elektron vendor interfaces 0-3 have no driver (free for `bridged`), and their MIDI/audio-class interfaces 4-5 sit on `snd-usb-audio`. Card numbers changed after a Maschine restart (A4 hw:1, Syntakt hw:2, bento hw:4), so `bridged` must never rely on card numbers.
- **USB MIDI in Overbridge mode works both ways.** Maschine+ to the box: `amidi -S` notes on the boxes' channels (Syntakt 9, A4 11) played on both, confirmed by ear. Box to Maschine+: `amidi -d` received the user's notes from the A4 (channel 11) and the Syntakt (channel 9, velocity 127). Maschine holds only `/dev/snd/seq`, so the raw ports were free. Notes on channel 1 did nothing: each box listens only on its own channels.
- **bento, class compliant:** capture is 6 ch S24_3LE at 48 kHz only, and playback 2 ch with an async sync endpoint. The USB mixer has no volume or mute controls.
  - 600 s `arecord` at SCHED_FIFO 80 to /dev/null while Maschine ran: exit 0, **0 overruns**.
  - Content: channels 1-2 carry the bento's OUT1 (peaks 0.70-0.74 once OUT1 was turned up; an earlier 10 s sample with OUT1 low was exact zeros), and channels 3-6 were silent in this project.
  - **Clock difference bento vs Maschine+: +22.8 ppm** (frame counters over 585 s, ratio 1.0884602 against 48000/44100). The 117 s segments read +8.7 to +29.1 ppm, which is reading jitter. That is well inside the drift loop's range (1000 ppm clamp).


**Step 5: resampler cost on the Atom.** Measured with `resampler_bench_test`, run once from `/tmp` while Maschine was idle (load 0.37):
- Rate: 48000 -> 44100, SRC_SINC_FASTEST, per 128-frame output block, which lasts 2902 us.
- Cost: 8 ch 137.9 us (4.8 % of one core), 20 ch 219.6 us (7.6 %), 42 ch 331.8 us (11.4 %). The ratio 42/8 is 2.41, within the 4.40 budget.
- All checks passed (delayFrames 20, worst call 0.90 frames).
