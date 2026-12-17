# TouchingPads: first session on the Maschine+

Who: **C** is Claude over SSH, **U** is the user at the device. C asks before every step that changes anything.

**Rules.** Only in an empty project that is never saved, except in step 10, under a new name. Other projects are
saved and closed before. The synths stand at low volume. The device's busybox has no `timeout`, `nice` or `curl`; if a
command is missing, go on without it. Never write to the card while U takes it out, and never take it out while a plug-in
is loaded.

**Stop the session** at a crash or restart of Maschine, a hanging note, pads or sound that misbehave, or `no pad
pressure:` with a reason that is not expected. Then: U removes the plug-in if that still works, C copies the log and
the journal to the PC, and nothing is tried twice before the cause is known. If Maschine does not start: README, "Maschine
does not start, or crashes with the plug-in". Do not switch off within three minutes of switching on.

Throughout, C keeps these open on the PC, because the journal is lost at a restart:
`ssh root@maschine-plus.local 'journalctl -u maschine -f' | tee journal.txt`, and from step 2 on
`tail -f` of the newest file in `/run/media/mmcblk0p1/TouchingPads/Logs/`.

| | Who | Do | Should be seen | Stop or note if |
|---|---|---|---|---|
| 0 | U, C | The recordings with PadTap that are still wanted (plan, Task 4, step 4). Then remove PadTap: switch off, delete `PadTap.vst3` from the card, copy `TouchingPads.vst3` there, switch on, RESCAN | Only TouchingPads in the list | PadTap is still there: never load both |
| 1a | C | `P=$(pidof maschine-headless)`; `systemctl show maschine -p NRestarts`; `aconnect -l`; `grep libusb /proc/$P/maps` | One process; restarts noted; Maschine's client with its ports and what they connect to; one libusb file, its last pages `r--p` (read-only pointers) or `rw-p` | Two libusb files, or none: the pad hook will refuse. Note it and go on with the file of step 2 |
| 1b | C | Thread priorities: `for t in /proc/$P/task/*; do echo "$(cat $t/comm): $(sed 's/.*) //' $t/stat \| cut -d' ' -f38,39)"; done` (priority, policy; 1 is FIFO) | Audio and USB threads well above 5 | One of them below 5: our MIDI thread would come before it |
| 1c | C, U | Copy the probe: `ssh root@maschine-plus.local 'cat > /tmp/midilink_probe; chmod +x /tmp/midilink_probe' < midilink_probe` (from `~/maschine-build/touchingpads/bin/Release` in WSL). Run `/tmp/midilink_probe 30` while U plays one pad of a Sound that goes to Peak, then Artemis, and replugs nothing. If `/tmp` does not let it run, copy it to `/root` | Maschine found by its name, with client number; each port "goes to" the right output; `note on` with the channel of each synth (Artemis 8, Peak 10) | No client found, or wrong targets: stop, the plug-in would see the same |
| 1d | C, U | If `which aseqdump` finds one (the release system may have none): `aseqdump -p <client>:<port>` while U plays one pad | The same notes as in 1c, no aftertouch | Aftertouch is there already: stop. Maschine sends pressure itself |
| 2 | C, U | C: `mkdir -p /run/media/mmcblk0p1/TouchingPads; : > /run/media/mmcblk0p1/TouchingPads/pads-off.txt; sync`. U: new project, TouchingPads on a Sound that goes to Peak | Log: version and commit, `MIDI thread: SCHED_FIFO priority 5`, `no pad pressure: switched off by pads-off.txt`, `found by its process id`. Output on page 5: "play two notes". The client number is that of step 1c | Another client number: stop, the plug-in listens to the wrong one. No log file at all: Maschine may not be allowed to write into the folder C made; look at its owner. Maschine crashes: it is not the pad hook. `by its name`: note it, go on |
| 3 | U | One pad alone. Wait. Then the same pad again, or another key in Keyboard mode. Outside Keyboard mode another pad plays another Sound and does not count. CHANNEL must not transpose the MIDI output here | After one: Output unchanged. After two: Peak's port and ch 10, and in the log `instance 0: '...' ch 10` with the delay in ms. Then the line about the synth's setup, only if the preset has any | Another place, or nothing after four notes: read the `unmatched:` lines |
| 4 | U | Turn one knob of page 2, slowly, then fast | Peak follows; how finely it turns is noted | Another synth reacts: stop |
| 5 | U | Turn Preset by one, slowly. Wait two seconds. Turn it back | Names change; do Pressure mode and Program send move visibly? Sound goes on | Maschine hangs: stop. C notes which thread the log names for `setParamNormalized` |
| 6 | U | CHANNEL > Output: channel from 10 to 8 and play two notes as in step 3. Then back, and two notes | Output follows after the second note each time; in between it keeps the old one | It never follows |
| 7 | U, C | Take the plug-in out of the Sound. Play a pad | `TouchingPads stopped` in the log; the notes go on; NRestarts as before | Crash here: stop, this is the unload. Only the log line missing, with NRestarts unchanged: note it, go on (a slow card can lose the last lines) |
| 8 | C, U | C: `rm /run/media/mmcblk0p1/TouchingPads/pads-off.txt; sync`. U: load the plug-in again, two notes as in step 3, then hold one pad and press harder | `looking for the pads in libusb`, then `pad pressure: on`. `nearest press:` lines where expected and real velocity agree. Pressure on Peak. Every 10 s `stats:` with growing pad reports | A crash here that step 2 did not have is the pad hook, whatever the last line of the log is (the line before the crash may be missing; the journal on the PC names the fault). Put pads-off.txt back |
| 9 | U, C | Remove the plug-in. Play pads. Then unplug a USB MIDI device and plug it in again, once | `pad events:` with a number above 0, `TouchingPads stopped`, and no line about a hook that stays; pads and the USB device work | Crash or dead pads: stop |
| 10 | U | Load it again. Chords with changing pressure on Peak, then on Artemis (another Sound, its own TouchingPads). Save under a new name, close, open again | The pressed note alone opens up; after opening, Output shows both places without a note, and only setup messages are sent | Pressure on the wrong note: C saves the log, and U says which pads |

Afterwards C copies the logs and the journal to the PC, deletes `/tmp/midilink_probe`, and writes down for each step what
was seen. `midilink_probe --send PORT CHANNEL CC VALUE` sends one CC. It is only for the case that step 4 fails: it shows
whether the fault is the connection or the plug-in, and only after asking U.
