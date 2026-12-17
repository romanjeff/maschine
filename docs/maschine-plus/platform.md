Sources: `docs/sources/maschine-plus-lab.txt`, `docs/sources/the-maschine-plus-system.txt`, `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-dev/` (commit fb5ce97), plus file inspection of `downloads/maschine-plus-2.4.0/` and `vendor/maschine-plus-sdk-examples/` (commit 37877fb). Date: 2026-12-16.

# Maschine+ platform reference (system 2.4.0)

Siblings: [plugins.md](plugins.md), [ui-lua.md](ui-lua.md), [mcp.md](mcp.md).

Citation keys (paths relative to the project root; `key:N` = line N):

| key | path |
|---|---|
| `lab` | `docs/sources/maschine-plus-lab.txt` |
| `sys` | `docs/sources/the-maschine-plus-system.txt` |
| `skill` | `vendor/native-instruments-claude/plugins/maschine-plus/skills/maschine-plus-dev/SKILL.md` |
| `hw`, `audio`, `periph`, `emmc`, `svc`, `dbg`, `lang` | same skill, `references/`: `hardware-and-kernel.md`, `audio.md`, `peripherals.md`, `emmc-deploy.md`, `system-services.md`, `debugging.md`, `languages.md` |
| `ex` | `vendor/maschine-plus-sdk-examples/` |
| `dl` | `downloads/maschine-plus-2.4.0/` |

Unmarked statements come from the cited source. **Inference:** = reasoning or general knowledge, not in the sources. **Unknown:** = not settled by them. Nothing here has been tested on our device.

## 1. The five things that matter most

1. **Unlocking is permanent, and it is also what enables the rescue tool.** The Reflasher only boots on an unlocked unit (lab:501, lab:1201). So unlock, then prove the Reflasher boots, before experimenting.
2. **Two images, two jobs.** The release image (eMMC) is where Maschine, plug-ins, Lua overlays and MCP live. The developer image (USB drive) is where you own the hardware and have compilers. They never run at the same time (lab:671-712, lab:2578).
3. **On the release image two mechanisms punish a missing Maschine app:** the hardware watchdog resets the board, and the boot counter sends you to recovery (sys:1682-1684). On the developer image the watchdog is fed from boot and boots are not counted (lab:702-704, lab:735).
4. **Target ABI: x86-64, glibc 2.35 or older, no AVX, loader at `/lib/ld-linux-x86-64.so.2`** (lab:774, lab:809, lab:1157-1160).
5. **The developer image has passwordless root SSH** (lab:698-700, lab:713). Use an isolated or trusted network only.

## 2. Hardware and OS

| item | value | source |
|---|---|---|
| CPU | Intel Atom E3940 (Apollo Lake/Goldmont), 4 cores, no SMT, 1.6 GHz / 1.8 burst, SSE4.2, **no AVX** | hw:7 |
| RAM | 4 GB, 3.7 GiB usable | hw:8 |
| Storage | 32 GB eMMC `/dev/mmcblk1` (29.2 GiB); SD card `/dev/mmcblk0` | hw:9-10 |
| Panel | one internal USB device `17cc:1820`: controls, LEDs, displays, audio, MIDI | hw:12 |
| Network | Wi-Fi `wlp1s0`, Bluetooth, USB Ethernet adapters. On-module `enp2s0` has **no jack** | hw:14 |
| Board controller | CGOS, `/dev/cgos`: watchdog, BIOS settings, sensors | hw:11 |
| OS | "NativeOS": Yocto kirkstone, glibc 2.35, systemd | lab:669 |
| Kernel | `5.15.189-rt87-yocto-preempt-rt`, `HZ=1000` | hw:21-27 |
| Missing kernel options | `HIDRAW` (no `/dev/hidraw*`), `UHID` (no BLE keyboards) | hw:31, periph:169 |
| Internal name | MH1071 = Maschine+ | lab:1380 |

Real-time layout on a release image with Maschine running (hw:45-53): USB IRQ thread FIFO 85, Maschine ALSA thread FIFO 85, its three workers FIFO 84, its MIDI thread FIFO 75, other IRQs FIFO 50. RT throttling caps FIFO work at 95 % of a core (hw:56). The governor is pinned to `performance` (hw:58). `isolcpus=1,2,3` is available via `ni-isolcpus` but off; toggling it edits the boot environment (hw:68-71).

Why it matters: audio and the control surface share one USB device, so a thread that outranks the USB IRQ can starve both. NI's guidance for your audio thread is FIFO 70-84 (hw:62).

The app itself is `maschine.service`, running `/usr/bin/maschine-headless` as the unprivileged user `ni-maschine` (uid 808). It reaches privileged operations only over D-Bus (sys:487, sys:508-512, sys:828-831).

## 3. Unlock

**Procedure** (lab:465-485): update to system 2.4.0 or later, then SETTINGS > SYSTEM > Button 2 (ADVANCED) > read the warning > UNLOCK.

The on-device caution, verbatim, including its missing word (lab:483):

> "CAUTION: Modifications you make to the system are not supported by inMusic may cause hardware, software or security issues and may void warranty."

The manual's own caution (lab:512-513):

> "Changes you make to the system over SSH are your responsibility. The system partition is read-only and replaced by every update, which brings it back to a known state."

**Exact consequences:**

- "Unlocking is permanent: the device keeps a record that it was unlocked, and it can then start from a USB drive. By itself it changes nothing else" (lab:501).
- It makes the ADVANCED page available. All four features (SSH Access, Custom VSTs, MCP Server, Custom Resources) start off, and the ones you switch on persist across restarts (lab:498-501).
- The unlock survives a reflash, "unless the Reflasher could not check the RPMB", a protected area of the eMMC. In that case you unlock again (lab:1226-1227, lab:1283).
- A locked unit ignores USB boot drives (lab:1201), so it cannot use the Reflasher.
- No re-lock procedure is documented.

Inference: the unlock record is in, or verified against, the RPMB, since that would explain why the Reflasher needs to check it.
Inference: once unlocked, anyone with physical access and a USB stick can boot their own system and read or write the whole eMMC, saved Wi-Fi credentials included.
Unknown: whether the "may void warranty" wording is applied in practice, or how it interacts with statutory rights.
Unknown: whether a factory reset or a later system update affects the unlock. Only the reflash case is documented.

The skill lists `ni-system-tools-cli enhancements [status|unlock]` (svc:29), but the published man page does not (sys:1739-1785). Unlock from the UI, so that you see the caution.

## 4. Which image: release or developer

| | release image | developer image |
|---|---|---|
| boots from | eMMC | USB drive, 16 GB or larger; eMMC untouched |
| rootfs | read-only, replaced by every update | writable |
| your files | `/ni` | `/data` (rest of the USB drive) |
| owns panel and audio | Maschine | nobody, once the demo is stopped |
| Maschine, plug-ins, content | yes | **no** |
| SSH | off until enabled, password | on, root with **no password** |
| compilers, gdb | none | gcc/g++ 11.5, CMake, Ninja, Go 1.17, gdb, strace, perf, valgrind |
| watchdog | fed by Maschine, then a stand-in | fed from boot by the stand-in |
| boot counter | counts | does not count |
| display driver | blacklisted until `ni-mh1071-display on` | loaded at boot, dual layout |

(lab:671-712, skill:24-34)

**Pick by what you are building:**

| goal | run on | build with |
|---|---|---|
| VST3/VST2 plug-in | release + Custom VSTs | SDK, or developer image |
| Change Maschine's pages, buttons, LEDs or skin (Lua) | release + Custom Resources | nothing |
| Drive Maschine from an agent or app | release + MCP Server | nothing |
| Own instrument, sequencer or other full-panel app | developer image first, release later | developer image or SDK |

(lab:517-536, lab:1071-1097)

Recommendation: set up both. Use the release image with SDK-built plug-ins for anything that should coexist with Maschine. Use the developer image for low-level panel, display and ALSA work, where the watchdog and boot counter need no attention and Maschine's installation is not mounted. The close call is the toolchain: the SDK on the PC is faster and suits CI, while on-device builds remove the copy step. Both images carry the same libraries (lab:768), so switching later is cheap.

Two limits on "the eMMC is untouched":

- The developer image does not mount the eMMC, but root can still write `/dev/mmcblk1*` (lab:1043).
- It has no update path. A new version overwrites the drive, `/data` included (lab:755-765).

**Writing a USB image from Windows:** balenaEtcher, which needs no `.bmap`. Recent versions take `.wic.bz2` directly; for older ones extract the `.wic` first (lab:741). Uncompressed sizes per the `.bmap` files: developer 13.5 GiB, Reflasher 11.7 GiB (`dl/*.wic.bmap`). bmaptool is the fast route on Linux and verifies checksums (lab:742). Inference: WSL2 does not see a USB drive without extra passthrough, so use Etcher on Windows.

**Which image am I on?** `. /etc/os-release; echo $NAME` contains `maschine-image-release-x86` or `ni-maschine-plus-developer` (skill:26). The skill's `scripts/detect-image.sh` reports more.

## 5. SSH

**Release image** (lab:538-573):

1. ADVANCED > SSH Access > on. The root password is shown **once**. The PASSWORD button sets a new one (lab:523-524).
2. `ssh root@maschine-plus.local`
3. Add a key from PowerShell (lab:570):
   ```powershell
   type $env:USERPROFILE\.ssh\id_ed25519.pub | ssh root@maschine-plus.local "mkdir -p ~/.ssh && cat >> ~/.ssh/authorized_keys"
   ```

Keys live in `/home/root/.ssh/authorized_keys`. Updates keep them; a factory reset or reflash removes them (lab:573).

Switching SSH off deletes the stored password hash (sys:890). Inference: expect a new password each time you switch it on; keys should still work.

How it works (sys:890, sys:1132): root's shell is normally `/bin/nologin`. Enabling SSH bind-mounts patched `/etc/passwd` and `/etc/shadow` from `/run/ni-system-tools/`, stores the hash in `/home/rootfs-overlay/etc/ssh/root.hash`, and creates the `sshd.enabled` flag that gates `sshd.socket`. Disabling does **not** close open sessions (sys:1096). The drop-in sets `PermitRootLogin=yes` (sys:704-705). Inference: adding a key therefore does not turn password login off.

**Developer image:** `ssh root@maschine-plus.local`, no password (lab:722).

**Host keys:** each image makes its own, so the same `.local` name changes key when you swap images (lab:722, lab:2587). The documented fix is `ssh-keygen -R maschine-plus.local`. Inference: separate aliases avoid the churn without turning off host-key checking, which is what skill:106-107 suggests for a freshly flashed unit:

```
Host mplus mplus-dev
    HostName maschine-plus.local
    User root
Host mplus
    HostKeyAlias mplus-release
Host mplus-dev
    HostKeyAlias mplus-developer
```

**Copying files:** the release image has no rsync, so stream tar (lab:553, lab:1164-1166):

```bash
tar -cf - myapp | ssh root@maschine-plus.local 'mkdir -p /ni/myapp && tar -C /ni/myapp -xf -'
```

- Inference: run tar pipes and `ssh ... > file.tar` from Git Bash or WSL. Windows PowerShell 5.1 treats native output as text and corrupts binary streams.
- Inference: `maschine-plus.local` may not resolve inside WSL2, whose default NAT network does not carry mDNS. Use the IP address or call `ssh.exe`.

**Shell gotchas on the release image:** busybox tools; no `curl`, `timeout`, `ldd`, `ss`, `getent`, `nmcli`; `head -n 5`, not `head -5`; no `man` (sys:1710, sys:1718, skill:110, dbg:12-13). `python3` 3.10 is present (lang:10).

## 6. Storage and persistence

eMMC, release image (emmc:8-15, sys:900-941):

| partition | size | mount | survives update | note |
|---|---|---|---|---|
| p1 EFI | 40 MiB | `/boot` rw | yes | barebox and boot settings: do not touch |
| p2 recovery | 1 GiB | - | replaced | do not touch |
| p3 rootfs | 8 GiB | `/` **ro** | **no** | includes `/etc/systemd/system` |
| p4 swap | 512 MiB | swap | | |
| p5 home | 1 GiB | `/home` | yes | small; SSH state, saved networks |
| p6 ni | ~18.6 GiB (3.5 on 16 GB modules) | `/ni` | yes | **your programs go here** |

| location | reboot | update | factory reset | reflash |
|---|---|---|---|---|
| `/ni/<yourapp>` | kept | kept | Unknown (below) | **lost** |
| `/home` | kept | kept | cleared | **lost** |
| `/etc`, `/usr` (after remount rw) | kept | **lost** | Unknown | **lost** |
| `/var/lib`, `/var/cache`, `/var/log`, `/tmp` | **lost (RAM)** | lost | lost | lost |
| SD card | kept | kept | not mentioned | kept |

(emmc:17-18, emmc:33, sys:950-986, lab:1213-1230, sys:1956-1975)

Unknown: whether a factory reset removes a custom `/ni/<app>` directory. The man page lists products, plug-ins, content and the database (sys:1962-1975); the skill says only "the user parts of `ni`" (emmc:17-18). Assume it is lost.

**Editing the rootfs** (sys:1686): `mount -o remount,rw /`, edit, `sync`, `mount -o remount,ro /`. For a trial, use a drop-in in `/run/systemd/system/<unit>.d/` plus `systemctl daemon-reload`; a reboot erases it, which is the safest failure mode. Overwriting a binary drops its file capabilities: run `getcap` first (sys:1688).

**SD card** (periph:149-157): exFAT or FAT at `/run/media/mmcblk0p1`. No symlinks or Unix permissions, but executables do run from it. Mounted `sync`, about 1 MB/s for many files; for a big copy, `mount -o remount,async /run/media/mmcblk0p1` and then back to `sync`. Pulling the card while Maschine has a plug-in from it loaded has crashed Maschine.

**Developer USB drive** (emmc:20-22): `sda2` 9 GiB rootfs, `sda3` 4 GiB swap, `sda4` `/data`. A 16 GB stick leaves only about 1.5 GiB for `/data`, and Node plus Rust alone need about 0.9 GB (lab:825, lab:834). Inference: use 64 GB or more.

## 7. SDK toolchain on Windows 11

The SDK is a Yocto cross toolchain for x86-64 or ARM64 **Linux** hosts: gcc/g++ 11.5, gdb, sysroot, CMake, Ninja, Meson, pkg-config (lab:1048-1069). NI documents Docker as the Windows route (lab:1143-1148). Installing straight into WSL2 is **Inference**: WSL2 is a Linux VM, and lab:1084 allows "a Linux VM or container".

Local installer: `dl/NativeOS-MAS-glibc-x86_64-ni-sdk-image-silvermont-64-congatec-toolchain-2.4.0.sh` (592 MB). Read from its header and embedded environment file, without running it:

- It needs `python3` and `xz` on the host and refuses install paths with spaces. The default target is `/opt/NativeOS-MAS/2.4.0`. `-d` sets the directory; `-y` is unattended (used in `ex/docker/Dockerfile:29`).
- The filename says `silvermont-64`, but the environment sets `-march=goldmont -mtune=goldmont -mfpmath=sse -msse4.2`. That matches the CPU.
- `CC` also carries `-fstack-protector-strong -D_FORTIFY_SOURCE=2 -Werror=format-security`, so third-party code with sloppy `printf` calls can fail here and build elsewhere.
- The environment script refuses to load if `LD_LIBRARY_PATH` is set.

**State of this PC (checked 2026-12-16):** WSL2 has an Ubuntu distro with glibc 2.39, `python3`, `xz` and 625 GB free. Docker was not found. glibc 2.39 means **do not use the distro's own gcc for device binaries**: they can fail with `GLIBC_2.3x not found` (lab:774). The SDK compiler links against its own 2.35 sysroot, so the distro version does not matter for it.

### Option A: WSL2 (recommended here: nothing else to install)

```bash
# in the WSL2 shell; install to the Linux file system, not /mnt/c
sh /mnt/c/Users/rjrom/maschine/downloads/maschine-plus-2.4.0/NativeOS-MAS-glibc-x86_64-ni-sdk-image-silvermont-64-congatec-toolchain-2.4.0.sh \
   -y -d ~/maschine-plus-sdk
. ~/maschine-plus-sdk/environment-setup-*      # in every new build shell
echo $CC                                        # x86_64-poky-linux-gcc ... --sysroot=...
git clone https://github.com/NativeInstruments/maschine-plus-sdk-examples ~/maschine-plus-sdk-examples
cd ~/maschine-plus-sdk-examples
cmake --preset maschine-plus && cmake --build --preset maschine-plus
ctest --preset maschine-plus
```

Success is `Result: 47 tests passed, 0 tests failed`, once per plug-in (lab:2082-2085). The first configure downloads the VST3 SDK (lab:2072). Inference: keep the SDK and sources off `/mnt/c`, which is slow and handles symlinks and case differently.

### Option B: Docker Desktop (WSL2 backend)

```powershell
# in the examples repo, with the x86-64 installer copied into docker\
docker build -t maschine-plus-sdk docker
docker run --rm -v "${PWD}:/src" maschine-plus-sdk
```

About 5 GB. Output goes to `build/docker/VST3/Release`. Keep git's line-ending conversion as it is (lab:2090-2119). A command after the image name runs inside the SDK environment (lab:2108). NI tried this build on an Apple-silicon Mac (lab:2120); no Windows test is mentioned.

Trade-off (Inference): A is quicker to iterate and debug from; B is reproducible and suits CI. The image also solves a real Windows problem: cloning into a Windows-shared `/src` fails with "Stale file handle", so it carries its own VST3 SDK copy (`ex/docker/Dockerfile:32-39`).

### Build rules

```bash
# own CMake project
cmake -S . -B build-mplus -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=$OECORE_NATIVE_SYSROOT/usr/share/cmake/OEToolchainConfig.cmake
# plain make
make CC="$CC" CXX="$CXX"
# pre-flight, every binary
objdump -T myapp | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1     # 2.35 or older
readelf -l myapp | grep interpreter                                 # /lib/ld-linux-x86-64.so.2
objdump -p myapp | grep NEEDED                                      # all present on the device?
```

(lab:1112-1161)

- SDK-built executables name the loader at its device path, so they do not start directly on a desktop Linux. Run them through the sysroot's loader: the `run()` helper is in `ex/README.md`, section "Build".
- Pure Go needs no SDK: `GOOS=linux GOARCH=amd64 CGO_ENABLED=0 go build` (lab:1136). Rust built on a glibc newer than 2.35 may need `$CC` as its linker (lab:1140-1141).
- Prebuilt downloads that name `/lib64/ld-linux-x86-64.so.2` fail on the release image with a misleading `No such file or directory`. Start them via `/lib/ld-linux-x86-64.so.2 <binary>`, or use `patchelf` (lang:19-29).

## 8. Audio and MIDI

| item | value |
|---|---|
| device | ALSA card 0, `hw:Plus`, USB Audio Class 2 |
| channels | 4 out (two stereo pairs), 2 in |
| format | `S32_LE`, 24 significant bits, interleaved |
| rates | 44.1, 48, 88.2, 96 kHz |
| Maschine's setting | 44.1 kHz, period 128, buffer 256 (2.9 ms / 5.8 ms) |
| mixer | none; levels are set in software |
| MIDI | raw `hw:0,0` (`/dev/snd/midiC0D0`) and the ALSA sequencer. USB keyboards appear as further cards |
| USB MIDI to a computer | `ni-system-tools-cli otg set midi` (root); appears as another raw MIDI device |
| MIDI tools | `amidi`, `aconnect` on both images; `aseqdump` on the developer image only |

(audio:5-18, audio:80-94)

- Only one program can open the PCM: stop Maschine, or the demo, first (audio:20-21).
- There is no JACK, PulseAudio or PipeWire. Use `libasound` directly (audio:25-29).
- Use `hw:Plus` for a real engine. `plughw:Plus` converts other formats, at a cost (audio:27, audio:97).
- Audio thread: `SCHED_FIFO` 80, `mlockall(MCL_CURRENT|MCL_FUTURE)`; no malloc, locks or I/O. Keep the worst block well under 70 % of the period (audio:33-47).
- A non-root service needs `LimitRTPRIO=` and `LimitMEMLOCK=`; a non-root shell has `ulimit -r` 0 (hw:60-61).
- `snd_usb_audio` runs with `lowlatency=0`, adding a few ms beyond the ALSA buffer (audio:77-78). NI measured about 12 ms from pad report to output with 2 x 128 frames at 48 kHz (audio:73-74). **Do not expect 5.8 ms end to end.**
- 64-frame periods work "but leave little margin" (audio:18).

Starter code: the skill's `examples/rust-sine/src/main.rs` (explicit hw params, RT priority, xrun count).

## 9. Displays

Two 480 x 272 panels driven over USB by the kernel driver `ni_mh1071_display` (DRM plus fbdev). Pixels are XRGB8888 (`0x00RRGGBB`) in the framebuffer and RGB565 on the glass, so gradients band (sys:1359, sys:1398).

| layout | devices | stride | framebuffer name |
|---|---|---|---|
| `single` (module default) | `/dev/fb0`, 960 x 272; right display starts at x = 480 | 3840 | `ni_mh1071_displ` |
| `dual` (developer image default) | `/dev/fb0` left, `/dev/fb1` right | 1920 | `ni_mh1071_dsp_l`, `ni_mh1071_dsp_r` |

(periph:55-67)

- **Find framebuffers by name** in `/sys/class/graphics/fb*/name`, not by number (sys:1389).
- **Design for 480 x 270.** The frame hides rows 270-271 (periph:69-72).
- `write()` or `mmap` is enough; the driver sends changed regions. DRM clients can pass damage rectangles (periph:63-67, sys:1359).
- The kernel text console also draws on `/dev/fb0`; detach it first (periph:78-79).
- There is no backlight or contrast control (sys:1478).

Developer image: `systemctl stop ni-maschine-plus-demo ni-mh1071-console`, then draw.

Release image: `ni-mh1071-display on [dual]` starts the watchdog stand-in, stops Maschine, loads the driver and resets the boot counter. `off` gives the displays back and starts Maschine. It never persists across a reboot (sys:1335-1356). **Save the project first:** Maschine is stopped, and killed after 20 s if it hangs (sys:1350). Do not start Maschine while the driver is active, or it runs without displays (sys:1474). Prefer it to doing the steps by hand: it covers both hazards in section 12.

Drawing inside Maschine is a different mechanism, Lua pages and stylesheets through Custom Resources: see [ui-lua.md](ui-lua.md).

## 10. Panel: pads, knobs, buttons, LEDs

- One HID interface on USB `17cc:1820`. There is no hidraw, so use usbfs or libusb: find the device by VID:PID, detach and claim with `USBDEVFS_DISCONNECT_CLAIM`, then exchange interrupt transfers (periph:134-138).
- **Claim politely:** pass `USBDEVFS_DISCONNECT_CLAIM_EXCEPT_DRIVER` with driver `usbfs`, so that you get `EBUSY` if Maschine or the demo holds it. Then stop that program rather than taking over (periph:136-144).
- Input: one report for buttons and knobs, another for the 16 pads (velocity and continuous pressure), plus Smart Strip and pedal (periph:140-141). Because the interface has one owner, a separate program cannot read pad pressure this way while Maschine runs; for pressure inside Maschine see [plugins.md](plugins.md), section 7.
- LEDs: one byte each, `colour << 2 | state`, state 0 dim, 1 dim flashing, 2 bright, 3 bright flashing (periph:141-142).
- The displays and audio are separate interfaces of the same device (sys:1476, sys:1485, hw:12).

Unknown: the byte-level report layouts, LED index map and colour table. The sources point to the top of `/usr/bin/ni-maschine-plus-demo` **on the device** (periph:142, lab:993), and that file is in none of our local sources. Copy it off in the first session.

**Permissions**

| device | release image | developer image | source |
|---|---|---|---|
| `/dev/snd/*` | group `audio` | same | periph:7 |
| panel via usbfs | 0666, anyone | group `video` | periph:9 |
| `/dev/fb*`, `/dev/dri/*` | group `video`, after `ni-mh1071-display on` | group `video` | periph:8 |
| `/dev/cgos` | group `ni-maschine` | same | periph:10 |

The non-root pattern is a systemd service with `DynamicUser=yes` and `SupplementaryGroups=audio video` (periph:16-30).

## 11. Networking

- Wi-Fi or a USB Ethernet adapter, **not both on the same network**: the device can become unreachable (lab:1022).
- Name: `maschine-plus.local` via avahi (periph:187).
- Wi-Fi on the developer image: `nmcli --ask device wifi connect "<SSID>"` (lab:1029). On the release image use Maschine's settings; it has no `nmcli` (periph:185).
- **USB cable networking:** `ni-system-tools-cli otg set ethernet` (as root). Windows sees RNDIS with the device at `192.168.199.1`; macOS and Linux see ECM at `192.168.99.1`. The device serves DHCP; `otg off` reverts (lab:1016). Useful when Wi-Fi is untrusted, but you need a shell first to switch it on.
- OTG `mass-storage` exports the SD card and unmounts it on the device meanwhile (sys:1764).

| port | service | default |
|---|---|---|
| 22 | sshd | release: off; developer: on, no password |
| 3019 | MCP proxy to `127.0.0.1:3009`, HTTP at `/mcp`, **no authentication** | always listening, but closes connections at once unless MCP Server is on (sys:1289) |

**No firewall is configured** (lab:1020). Bind your own services to `127.0.0.1` and reach them with `ssh -L`.

Unknown: the service table says dnsmasq also serves DHCP on `wlp1s0` (sys:623-624), without saying when. Check for a rogue DHCP server before joining a network you do not control.

## 12. Running and deploying on the eMMC

### Layout

Program in `/ni/<app>/`, large data in `/ni` or on the SD card, systemd unit on the rootfs. **The unit is lost at every system update**, so keep a reinstall script next to the program in `/ni` (emmc:24-39).

### The two hazards when Maschine is not running

| hazard | effect | countermeasure |
|---|---|---|
| Watchdog | board resets "after a minute or two" (dbg:52) | `ni-system-tools-watchdog` feeds it every 10 s. `maschine.service` starts it whenever Maschine stops (sys:1015). It does **not** cover a hung Maschine, nor a boot where Maschine is disabled |
| Boot counter | recovery system starts | `ni-bootcntr-reset -m` after each boot (sys:1004, sys:1684) |

The sources differ on the count: three failed boots in a row and then recovery (sys:1002, sys:1843-1845), or "the third boot starts" recovery (sys:1684, svc:61). Plan for the third. Switching off before Maschine has been up for about 10 s also uses an attempt (sys:1001-1002), so do not power-cycle quickly and repeatedly.

### Replacing Maschine at boot

From emmc:68-86:

```ini
[Unit]
Description=My Maschine+ app
After=ni-tools.service sound.target
Conflicts=maschine.service
[Service]
DynamicUser=yes
SupplementaryGroups=audio video
LimitRTPRIO=90
LimitMEMLOCK=infinity
ExecStart=/ni/myapp/bin/myapp
ExecStartPost=+/usr/bin/ni-bootcntr-reset -m
Restart=always
[Install]
WantedBy=multi-user.target
```

Also needed: `systemctl enable ni-system-tools-watchdog`; `systemctl disable maschine` (**not** `mask`, updates need it loadable); the display driver loaded if you draw. Power-cycle twice before trusting it. To go back, with the rootfs rw: disable yours, enable `maschine`, reboot (emmc:88-97).

Design notes:

- Inference: with systemd's default `Type=simple`, `ExecStartPost` runs once the process is started, not once it is healthy. A crash-looping app would therefore still reset the counter and defeat the recovery fallback. Use `Type=notify`, or reset the counter from a check about 10 s after start, as Maschine does.
- If a hang should reboot the board, call `Watchdog.Reset` from your main loop instead of relying on the stand-in (svc:51-52). Only root and `ni-maschine` may call it (emmc:88-89), so a `DynamicUser` service cannot.
- `StateDirectory=` is RAM on the release image. Persist to a directory you create in `/ni` or `/home` (emmc:60-62).

**Lowest-risk path:** do not replace Maschine at all. Start on demand over SSH, as the fbDOOM example does (lab:2594-2603): `ni-mh1071-display on dual`, detach the text console, run `/ni/myapp/bin/myapp`, then `ni-mh1071-display off`.

**Offline copy from the developer image:** mount `/dev/mmcblk1p6` and copy into it. Never write p1 or p2, and never `mkfs` anything on the eMMC (emmc:41-59). Copying over SSH to the running release image avoids raw partitions entirely; prefer it.

## 13. Debugging

| need | release image | developer image |
|---|---|---|
| logs | `journalctl -u maschine -f`, `journalctl -u <unit>` | `journalctl -u <unit>` |
| debugger | none; copy a static `gdbserver` to `/ni` | `gdb` 11.2, `gdbserver` |
| syscalls, profile | ftrace only | `strace`, `perf`, `lttng`, `valgrind` |
| RT latency | none | `cyclictest -m -S -p 90 -i 1000 -D 60` |
| libraries | `LD_TRACE_LOADED_OBJECTS=1 ./prog` | `ldd` |

(dbg:5-24, dbg:39)

- **The journal is in RAM and lost at reboot** (dbg:19), so after an unexplained reset the evidence is gone. Stream it to the PC during risky work: `ssh root@maschine-plus.local 'journalctl -f' | tee session.log`. The SD-card system logger is no substitute: its logs are encrypted for NI support (svc:90-93).
- Remote gdb from the SDK shell (lab:1174-1181):
  ```bash
  gdbserver :2345 /data/myapp      # on the device, developer image
  $GDB -ex "set sysroot $SDKTARGETSYSROOT" -ex 'target remote maschine-plus.local:2345' myapp
  ```
  Inference: gdbserver has no authentication. Use it on a trusted network, or bind `localhost:2345` and tunnel it.
- Maschine's own log: `/home/ni-maschine/.local/share/Native Instruments/Maschine 3.log` (maschine-plus-vst `SKILL.md:201-202`). Inference: it is on persistent `/home`, so it may outlive a reset that clears the journal.
- Live audio state: `/proc/asound/card0/pcm0p/sub0/status` and `hw_params` (dbg:28-29).
- Plug-in scan failure: `ni-plugin-info -s -j /tmp <bundle>` on the device (lab:1918).

| symptom | cause | source |
|---|---|---|
| reboots after a minute or two | nothing feeds the watchdog | dbg:52 |
| comes up in recovery | boot counter not reset | dbg:53 |
| `EBUSY` on the panel or PCM | Maschine or the demo owns it | dbg:54 |
| `GLIBC_2.3x not found` | built against a newer glibc | dbg:56 |

## 14. Boot, recovery, Reflasher

**Boot order** (sys:990-1003): BIOS, then barebox on the EFI partition. If `/boot/EFI/BOOT/recovery` exists, barebox boots recovery. Otherwise the bootchooser picks main (priority 20) before recovery (priority 10), skipping a system that is marked dirty or has no attempts left. Maschine restores the counter to 3 about 10 s after it starts. Settings are in `/boot/EFI/BOOT/maschine.env`; the counters are in an EFI variable on the board.

**Escalation ladder, least destructive first:**

| step | loses | needs unlock |
|---|---|---|
| 1. Remove the custom file, or switch the feature off | nothing | - |
| 2. Recovery system: `ni-system-tools-cli boot reboot-target recovery`, or automatic after failed boots | Unknown | no (Inference) |
| 3. System update | rootfs changes | no |
| 4. Factory reset | user data, activations, SSH state (sys:1956-1975) | no (Inference) |
| 5. Reflasher | **everything on the eMMC** | **yes** |

`reboot-target recovery` is sticky: barebox keeps booting recovery while the file exists. Clear it with `boot reboot-target normal` (sys:1248, sys:1909). **`reboot-target factory-reset` is set the same way and makes the recovery system reset the device at the next reboot** (sys:1024): do not mistype it.

System updates are signed, encrypted `.nu` files that the recovery system installs (sys:1020), so a custom system cannot be packaged as an update (Inference).
Unknown: what the recovery system's UI offers, how to leave it, and whether a power-on button combination reaches it. Check the main manual before relying on step 2.

**Reflasher** (lab:1194-1283): USB drive of at least 16 GB, unlocked unit, about 15 minutes.

- It writes the version it was built for, even over a newer one; update afterwards (lab:1215).
- Lost: settings, Wi-Fi, SSH password and keys, everything in `/ni` and `/home`. Kept: SD card, logs, normally the unlock (lab:1210-1231).
- **It writes nothing until you press REFLASH (Button 7).** SHUT DOWN (Button 8) leaves the device as it was (lab:1262-1264). So booting it once is a free test of your recovery path.
- If power fails during the write, the eMMC system is incomplete and the unit starts only from the drive until a reflash finishes (lab:1281). Keep that drive, labelled.

**Do not run casually:** `ni-factory-reset` (does not ask for confirmation, sys:1977), `ni-boot-selector`, `ni-barebox-editenv` (sys:1690), `ni-system-tools-cli boot dirty ...`, or `ni-system-tools-cli boot reboot-target factory-reset`.

## 15. Security exposure

| exposure | detail | mitigation |
|---|---|---|
| Developer image | passwordless root on the network (lab:713), with raw write access to the eMMC (lab:1043) | isolated SSID or direct link; Inference: set a root password with `passwd`, untested on this image |
| MCP Server | no password; any app on the network controls Maschine (lab:506) | on only while in use |
| SSH Access | root with password (lab:504) | strong password, off when idle |
| Custom Resources | Lua runs with Maschine's permissions: files and commands (lab:510) | read scripts before installing |
| Custom VSTs | untested code that can crash Maschine or lose work (lab:508) | own or trusted builds |
| **Raw eMMC access from both** | plug-ins and Lua run as `ni-maschine`, a member of group `disk`; `/dev/mmcblk1*` is root:disk 0660, so they can overwrite any partition, boot and recovery included (sys:828-831, sys:862, periph:12) | never open `/dev/mmcblk*` in a plug-in or script |
| Any local program | may call `com.nativeinstruments.Disks` (format the SD card) and `com.nativeinstruments.Installer` (root, installs packages through dpkg) (sys:550-554, sys:660) | treat every third-party binary as trusted with the whole device |
| No firewall | your services listen everywhere by default (lab:1020) | bind to loopback |
| Physical | an unlocked unit boots from USB (lab:501) | no documented way back; keep secrets off it |

Inference: because any user can ask the root-run Installer service to install packages, `DynamicUser=yes` limits accidents but is not a security boundary here.
Inference: an agent given both MCP and SSH effectively has root on the instrument. Save the project first, and let it work on files under version control.

## 16. First-session checklist

Each stage ends at a safe stopping point. On the device, nothing before step 8 is permanent apart from a system update in step 5.

**A. On the PC, no device**

1. Verify the downloads against `dl/SHA256SUMS.local`. The hashes were computed locally, so they catch later corruption, not a bad original. When this was written the Reflasher `.wic.bz2` was still downloading and was in neither `SHA256SUMS.local` nor `verify.txt`: confirm it is complete before writing it.
2. Install the SDK in WSL2 and build the two example plug-ins (section 7). Gate: 47/47 validator tests for each.
3. Write two labelled USB drives with Etcher: **REFLASHER** (16 GB or more) and **DEV** (64 GB or more suggested). Check the target drive twice; writing erases it.

**B. Device, still locked**

4. Back up the SD card to the PC, and save any project held only on internal storage.
5. Settings > SYSTEM: confirm 2.4.0 or later, updating if needed. Confirm normal audio, pads and displays, as a baseline.
6. Put it on a trusted or isolated network.
7. **Decision point:** read section 3 and accept the permanence and the warranty wording, or stop here.

**C. Unlock and prove recovery**

8. UNLOCK. Leave every feature off.
9. Switch off, insert REFLASHER, switch on. When "Reflash this Maschine+?" appears, press **SHUT DOWN (Button 8), not REFLASH**. Remove the drive and boot normally. Gate: the rescue drive starts and the eMMC still boots. If the drive does not start, fix that before going further (lab:1275).

**D. Release image, look only**

10. SSH Access on. Record the password, log in, add your key.
11. Capture a baseline, from Git Bash or WSL:
    ```bash
    ssh root@maschine-plus.local 'cat /etc/os-release; uname -a; cat /proc/cmdline; ni-system-tools-cli status; mount; df -h; systemctl list-units --type=service,socket' > baseline.txt
    ```
12. Pull the on-device documentation and the reference program, which should close the HID unknown in section 10:
    ```bash
    ssh root@maschine-plus.local 'tar -cf - /AGENTS.md /usr/share/doc/ni-* /usr/share/man/man8 /usr/bin/ni-maschine-plus-demo' > mplus-docs.tar
    ```

**E. First code on the release image**

13. Save the project. Copy Zacken and Spur to `Native Instruments/VST` on the SD card, switch Custom VSTs on, RESCAN, then LIST. This proves the whole toolchain at low risk: no rootfs change, and the scan runs in a separate process (lab:576).
14. Optional: `ni-mh1071-display on dual`, run `ni-maschine-plus-demo`, stop it with Ctrl-C, then `ni-mh1071-display off`. Gate: Maschine comes back.

**F. Developer image**

15. Switch off, insert DEV, switch on, join the network, log in without a password. Confirm `ni-maschine-plus-developer` in `/etc/os-release`.
16. Turn the monitors down. `systemctl stop ni-maschine-plus-demo`, then `speaker-test -D hw:Plus -c 4 -r 44100 -F S32_LE -t sine` (audio:96).
17. Shut down, remove the drive, and confirm that the release image boots unchanged.

**G. Leave it tidy**

18. Switch MCP Server and SSH Access off when idle.

**Not in the first session:** remounting `/` rw, disabling `maschine.service`, the boot tools, CPU isolation, mounting eMMC partitions from the developer image.
