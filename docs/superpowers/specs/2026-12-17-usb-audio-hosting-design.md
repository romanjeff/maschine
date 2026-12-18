# USB audio and Overbridge hosting on Maschine+: design

Status: draft for the user's approval, 2026-12-17. Working name: **the bridge** (the user may rename it).
Evidence marks: [measured] on this Maschine+, [documented] with a source, [inferred] by us.

## 1. Intent

The user wants the Maschine+ to be the centre of a hardware setup: audio from USB devices arrives as ordinary
Maschine Sounds, and Maschine audio can be sent out to those devices and back, for example through an Analog
Heat +FX or a Digitone II's reverb. Today Maschine+ opens exactly one audio device: with a USB interface chosen,
the built-in inputs and outputs are gone, and Elektron Overbridge multitrack is not supported at all.

It must be usable for live playing, mixing and recording at the same time, so latency is kept low and, above all,
constant and known.

## 2. Devices (owned by the user)

| Device | Mode | To Maschine | From Maschine | Source |
|---|---|---|---|---|
| 1010music bento | class-compliant | 3 stereo pairs (to confirm) | stereo | docs/usb-audio/README.md |
| OP-XY | class-compliant (8 ch mode, OS 1.2.0+) | up to 8 (to confirm) | to confirm | same |
| Analog Four MKII | Overbridge 2 | 8: Main, Synth Track 1-4, Input | 6: Main, Synth Track 1-4 | Overwitch devices.json; Elektron Overbridge manual App. D |
| Syntakt | Overbridge 2 | 20: Main, Track 1-12, Analog FX, Delay/Reverb, Input | 8: Main, Pre FX (analog FX block), Track 9-12 (analog voices) | same |
| Digitone II | Overbridge 2.1 | 42: Main, Track 1-16 stereo, Delay, Reverb, Chorus, Input | 8: Main, Delay, Reverb, Chorus | same |
| Tonverk | Overbridge 3 (isochronous) | 36 | 2: Assignable (routed on the Tonverk) | same |
| Analog Heat +FX | Overbridge 2 | 4: Main (its analog input), FX Return | 4: Main (to its analog output), FX Send (whole FX chain) | devices.json; Heat +FX manual 6.5 |

Where the inputs enter each box [documented, Overbridge manual App. B]: Syntakt Track 9-12 inputs enter at the start of
the analog voice (before overdrive, analog filter and amp), Pre FX enters the analog FX block; Digitone II inputs feed
its delay, reverb and chorus; Analog Four MKII synth-track inputs pass the track's VCA, which must be triggered.
All Elektron Overbridge audio is 48 kHz; Maschine runs at 44.1 kHz.

## 3. Goals

1. Every received track or pair can become an ordinary Maschine Sound, so Maschine's own insert effects, Groups as
   buses, Aux 1/2 sends, Master effects, Ext outputs and internal sampling all apply. The bridge does no mixing.
2. Audio can go to the devices: an **FX Loop** plug-in usable as an insert on a Sound, as a Group (bus) effect, as a
   send effect (a Sound with an effect in slot 1 is a bussing point that Aux sends reach) and as send-only.
3. Destinations and sources are named, not numbered: "Digitone II: Reverb", "Syntakt: Analog FX",
   "Syntakt: Track 9 voice", "Heat +FX: FX chain", "bento: Out 1-2".
4. Several devices at once on the two USB-A ports, with a per-device on/off switch and a per-device choice of which
   tracks are used.
5. Built-in audio and the pads are untouched: Maschine keeps `hw:Plus`; nothing is added to its path.
6. Two-way MIDI with the boxes keeps working (expected through each box's normal USB MIDI port, see 9.4).

## 4. Non-goals and anti-goals

- Non-goals: an Overbridge-style editor for the boxes' parameters; streaming to a computer; replacing Maschine's
  mixer; trigger conditions or the drum plug-in.
- Anti-goals: anything that can crash Maschine, stall its audio thread, disturb the pads or TouchingPads, or make a
  saved project depend on luck (a delay that changes between sessions). A missing device must never block Maschine.
- Overbridge is never a plug-in that loads its own libusb file (user decision).

## 5. Constraints

- Maschine+: Atom E3940, 4 cores, PREEMPT_RT 5.15, glibc 2.35. Maschine runs as `ni-maschine` (uid 808), 44.1 kHz,
  128 frames x 2. Its ALSA thread is FIFO 85, three workers FIFO 84, the USB IRQ thread FIFO 85; NI advises FIFO
  70-84 for other audio threads [documented, platform.md:43].
- One USB controller serves the panel, built-in audio and both USB-A ports [measured]. Assume USB 2.0 (480 Mbit/s).
- The root file system, including `/etc/systemd/system`, is replaced by a system update; `/ni` and the SD card survive
  [documented, platform.md section 6].
- Plug-ins: VST3 on the SD card; the example framework allows 32 parameters (raise it); no stepped parameters yet.
- Overwitch (the reference for the Overbridge protocol) is GPLv3; its code stays in the bridge program, never in a
  plug-in. Personal use only for now.

## 6. Approaches

| | 1. Mixed | **2. Background program for all (chosen)** | 3. All inside Maschine |
|---|---|---|---|
| Overbridge | root program | root program | in Maschine, libusb linked in |
| bento, OP-XY | in Maschine, ALSA | root program | in Maschine |
| A bug in device code | Overbridge part cannot crash Maschine | nothing can crash Maschine | crashes Maschine |
| After an NI update | bento works; Overbridge needs one SSH command | one SSH command for all | one SSH command (udev rule) |

A virtual sound card (snd-aloop) was dropped: +5.8 ms on everything including the pads, 8 inputs at most, and no
audio at all after an update.

**Chosen: 2**, by the user, 2026-12-17: one approach for every device, no device code in Maschine, and the SSH step
is needed after updates anyway; updates come every few months at most. Cost: if the program stops, all USB audio
stops (Maschine keeps running); every plug-in depends on shared memory with it.

## 7. Design

### 7.1 Parts

1. **bridged** (working name): a root program in `/ni/bridge/`. One process per enabled device, started by a
   supervisor that watches USB hotplug [our call: a fault in one device's code cannot silence the others]. Back ends:
   ALSA (class-compliant) and Overbridge (v2 interrupt and v3 isochronous, ported from Overwitch's engine).
2. **Receiver** plug-in (VST3 instrument-type, no MIDI needed): knobs Device, Source (named track or pair), Mono/Stereo,
   Gain, Offset; a level meter; status text ("not connected", "bridge not running").
3. **FX Loop** plug-in (VST3 effect): Destination (named), Return (the matching source, chosen for you, can be changed),
   Mode (Insert / Send only), Mix (dry/wet with the dry delayed to match), Measure (times the round trip with a click),
   Send gain, Return gain. Destinations that need a trigger on the box (Analog Four tracks, Syntakt tracks 9-12) are
   marked as such. [our call] The bridge and the FX Loop send no MIDI: the user opens the voice with trigs on the box
   or with notes from Maschine's own MIDI output (for example a held note or a gate pattern).
   [our call] Each destination has one owner: a second FX Loop choosing a destination already in use shows "in use"
   and passes its input through. To feed one box effect from several places, put one FX Loop on a Sound and reach it
   with Aux sends; Maschine does the summing. One writer per ring keeps the shared memory lock-free.
4. **Setup**: `/ni/bridge/config.json` is the source of truth (per device: on/off, mode, sources in use, latency
   profile, names). A Setup plug-in shows and edits it page by page; over SSH it can be edited directly.
5. **install.sh** on `/ni/bridge/`: installs the systemd units, checks the result; run once after each NI update.

### 7.2 Clocking (Maschine is the master)

- Per device one delay-locked loop on the device side and one resampler per direction for all its channels
  (the zita/Overwitch method), so all tracks of a device stay sample-aligned [documented: research.json drift].
- The Maschine side is learned from the plug-ins: every process() call publishes {block counter, monotonic time} to
  shared memory, through one shared counter in the plug-in library so all instances agree on the block number.
  `/proc/asound/Plus/pcm0p/sub0/status` is the cross-check and the fallback when no plug-in runs [inferred; test M0].
- Each device has a fixed target delay chosen at start (latency profile Low or Safe). It never changes while running;
  after an underrun the stream re-syncs to the same delay rather than growing it.
- Rings in shared memory are indexed by Maschine's frame number, so a Receiver reads block N minus the delay minus its
  Offset, and every instance on every thread reads the same frames.

### 7.3 Latency

**Pad response comes first** (user, 2026-12-17). Nothing the bridge does may delay Maschine's own sounds.

Budget, box output to Maschine's output, from the parts of the chain (all estimates until measured):

| Part | Low | Safe |
|---|---|---|
| Overbridge transfer batching and the drift loop's margin (2 transfers + 1.5 Maschine blocks) | about 7 ms (10 blocks of 7 frames) | about 11 ms (24 blocks) |
| Resampler filter | about 1 ms | about 1 ms |
| Maschine's own output buffer (128 x 2) and its USB queue | 6-9 ms | 6-9 ms |
| **Total** | **about 14-17 ms** | **about 18-21 ms** |

An FX Loop round trip adds the way out (about 7-11 ms more). For comparison, a box's analog output into Maschine's
line input costs about 6-9 ms. Targets: Low is the default and aims at 15 ms or less; 20 ms box-to-ear and 35 ms for
an FX Loop insert round trip are the limits above which the milestone fails; recording only needs the delay to be
constant. The drift loop's margin is tightened once M0 has measured the real timing jitter; Maschine's own buffer
cannot be changed by the bridge.

Plug-ins do **not** report their delay to Maschine by default, so a compensating Maschine cannot hold back the pads.
A per-plug-in switch turns reporting on (for mixing or recording sessions). Receivers have Offset, which can also be
negative within the ring's history, and the FX Loop's Mix keeps its own dry/wet in phase. Send effects (reverb,
delay) are unaffected in practice.

### 7.4 Shared memory and safety

- One segment per device in `/dev/shm`, fixed size, created by the program, group `audio`, mode 0660; never resized
  while mapped. Header: magic, version, layout, heartbeat, device state, names.
- Plug-ins map it outside process(), bounds-check every index, never wait, never lock, never allocate in process().
  No data or a stale heartbeat gives silence with a short fade, and the status text says why.
- Unplug: fade to silence, recover by itself on replug (Overwitch needs about 7 s to lock) [documented].

### 7.5 Bandwidth and CPU

- Overbridge sends every track of a box in every transfer, so the USB lever is which devices are on (or putting a box
  in class-compliant mode); choosing sources only saves CPU [inferred from Overwitch's frame format].
- Resampling cost estimate on one Atom core: 8 ch about 3-5 %, 42 ch about 16-22 % [inferred, research.json]. Only the
  sources in use are resampled.
- Thread priorities: USB handling FIFO 80, resampling below Maschine's workers; exact values from test M0.3.
- [our call] CPU budget for the bridge under a heavy project: at most half of one core in total; Setup warns when the
  chosen sources would exceed it.
- [our call] More than two devices go through a powered USB 2.0 hub, multi-TT if one can be had (it matters for
  full-speed devices such as possibly the bento and the OP-XY; Elektron recommends multi-TT hubs for several boxes).

### 7.6 Failure behaviour

| Event | Result |
|---|---|
| Device unplugged | its Receivers and FX Loops fade to silence, show "not connected", resume on replug |
| bridged stops or crashes | all bridge plug-ins silent with "bridge not running"; Maschine and built-in audio unaffected |
| NI system update | units gone: plug-ins show "bridge not installed"; run install.sh once over SSH |
| USB bandwidth refused | that device does not start; the log and Setup say so |

### 7.7 Playing a box from its own Sound (user, 2026-12-17)

A Sound with a Receiver whose CHANNEL > Output > MIDI is set to the box's USB MIDI port and a track's channel is a
channel strip for that track: Maschine itself sends the Sound's notes to the box [measured for DIN, 2026-12-17], and
the track's audio returns into the same Sound. Pad mode with one Sound per drum track plays and mixes each track
separately; Keyboard mode plays a melodic track, and TouchingPads can add pad pressure on the same Sound. No bridge
code is needed for this. Pad-to-ear delay is the bridge's delay plus MIDI (about 16-20 ms with the Low profile).
Requires the box's USB MIDI port in Overbridge mode (open point 9.4); DIN works as a fallback.

## 8. Milestones (each ends with a device test with the user)

- **PC first (before M0's device steps):** two Elektron boxes connected to the user's PC and passed to Linux (WSL2)
  with usbipd (installing it needs the user's go-ahead): the Overbridge back end, the drift loop and the shared-memory
  protocol are built and tested there with real boxes, including both at once.
- **M0, checks, no new product code:** BusProbe (multi-out, process() on muted/idle Sounds, ProcessContext times);
  `/proc` clock readable while Maschine runs; Maschine's service sandboxing vs `/dev/shm`; plug-in delay compensation
  (a plug-in reporting 1000 samples plus a click); with each box: `lsusb -t`, endpoint descriptors, USB MIDI present
  in Overbridge mode, 10 minutes of Overwitch's recorder under a heavy project. The bento 10-minute `arecord` test.
- **M1:** bridged + Receiver with the bento (receive only), clock loop, Setup file, install.sh.
- **M2:** FX Loop with the bento (send and return), Measure, Mix.
- **M3:** one Overbridge box both ways (Syntakt or Analog Four MKII).
- **M4:** all boxes, per-device on/off, Heat +FX and Digitone II destinations, Tonverk, OP-XY. Usually at most two
  boxes are connected (user); the pass test is still the worst case: Syntakt, Digitone II, Tonverk and Heat +FX at
  once under a heavy project, within the CPU budget, with the sources in use limited if needed.
- **Nice to have:** automatic reinstall after updates; multi-out Receiver if M0 shows it works.

## 9. Open points and how they are settled

1. Does a custom VST3's extra output appear as a Sound input source? (BusProbe, M0) Decides one multi-out Receiver vs
   one Receiver per source; per-source works either way.
2. Does Maschine call process() for muted or idle Sounds, and supply continuousTimeSamples? (BusProbe, M0)
3. Do USB endpoint reservations let several boxes share a port? (descriptors, M0)
4. MIDI in Overbridge mode: Elektron's manual tells Ableton users not to enable the box's "USB MIDI" port while the
   Overbridge plug-in is used, so the port exists [documented, Overbridge manual App. A step 7]; confirm on Linux.
   Fallback: DIN MIDI.
5. Latency compensation in Maschine (M0).
6. Class-compliant playback to Elektron boxes may need `implicit_fb`; only relevant if a box is used in that mode.

## 10. Left to the builder

Process and file layout, shared-memory format, how much of Overwitch is reused vs rewritten, the resampler choice
(within the CPU budget), plug-in names and knob order, log format, test structure.
