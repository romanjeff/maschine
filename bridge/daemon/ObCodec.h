// Overbridge's wire formats: USB transfers <-> interleaved float frames. Pure code (no libusb), so the tests can feed
// it hand-made transfers.
//
// Derived from Overwitch (https://github.com/dagargo/overwitch, commit 2412fe69497d0ded49c1536dc434df18d21be65d),
// src/engine.{h,c}: Copyright (C) 2019 Stefan Rehm, (C) 2021 David García Goñi, (C) 2026 Ladislav Rauch,
// (C) 2026 Zach Denton. engine.{h,c} are MIT-licensed: their permission notice is in LICENSE-Overwitch-engine-MIT
// (this directory) and applies to the portions taken from them. This file as a whole is GPLv3 as all of bridge/daemon/.
//
// Overbridge 2 and 2.1 (interrupt transfers, EP 0x83 in and 0x03 out). A transfer is `blocks` blocks of:
//     u16 header (big-endian; the host writes 0x07ff, the device sends 0x0700), u16 frame counter (big-endian; the
//     host's advances by 7 per block), 28 bytes nobody knows, then 7 frames of every track in table order,
//     each sample big-endian in its track's size:
//       size 4, version 2:   a 32-bit sample;
//       size 4, version 2.1: one byte the device does not use, then a 24-bit sample (Overwitch: shift right by 8);
//       size 3:              a 24-bit sample.
//     Decoding keeps Overwitch's arithmetic exactly, including the 2.1 4-byte quirk (the lowest of the 32 bits is
//     the sign of the 24-bit sample); a sample is int32 / INT32_MAX.
// Overbridge 3 (Tonverk, isochronous, EP 0x83 in and 0x03 out):
//     IN: packets of up to 1012 bytes: u16 frames (little-endian, 1..7) and u16 device clock, then that many frames
//         of 36 little-endian int32 channels, of which the table's first `outputs` are used.
//     OUT: 396-byte packets: u16 0xff00 | frames (48 or 49, little-endian), u16 counter (the running sum of frames,
//          little-endian), then 49 stereo frames of little-endian int32 (unused slots zero). A transfer's frames are
//          spread evenly over its packets, the larger packets first (144 -> 48,48,48; 145 -> 49,48,48).
//     The OUT frame count reflects the IN one six transfers later (ObV3Clock): three transfers of software delay
//     plus three OUT transfers in flight, as in Overwitch, from captures of Elektron's own driver.
// Encoding clamps to [-1, 1] (NaN -> 0) and truncates toward zero, as Overwitch, but in double precision: Overwitch's
// float (1.0f * INT32_MAX) overflows int32 at full scale.
#pragma once

#include "daemon/ObDevices.h"

#include <cstdint>

namespace bridge {
namespace ob {

constexpr int kV2HeaderLen = 32;               // sizeof (struct ow_engine_usb_blk_v2)
constexpr int kV2FramesPerBlock = 7;
constexpr uint16_t kV2HostHeader = 0x07ff;
constexpr unsigned kV2TimeoutMs = 10;          // OW_DEFAULT_XFR_TIMEOUT, for the transfer being served
// Interrupt transfers in flight per direction (ruling 59; Overwitch keeps 1 and 1). While the callback works, the
// next requests stay queued at the host controller, so the device's small FIFO is always drained: with one, every
// cycle left the endpoint without a request for the callback's time and the Syntakt lost whole blocks (0.7 % in
// safe, 4.8 % in low on the Maschine+). IN: 3, which covers about 2.9 ms (low) / 7 ms (safe) of the USB thread
// being held off (Maschine's FIFO 84/85 threads preempt it) and costs no latency (a transfer completes as soon as
// its blocks arrive). OUT: 2 (each queued OUT transfer is one transfer of playback latency; Part 1 sends silence).
constexpr int kV2InTransfers = 3, kV2OutTransfers = 2;

constexpr int kV3InFrames = 6, kV3InMaxFrames = 7, kV3InWireChannels = 36, kV3InHeaderLen = 4;
constexpr int kV3InPacketLen = kV3InHeaderLen + kV3InMaxFrames * kV3InWireChannels * 4;     // 1012
constexpr int kV3OutFrames = 48, kV3OutMaxFrames = 49, kV3OutWireChannels = 2, kV3OutHeaderLen = 4;
constexpr int kV3OutPacketLen = kV3OutHeaderLen + kV3OutMaxFrames * kV3OutWireChannels * 4;  // 396
constexpr uint16_t kV3OutHeaderBase = 0xff00;
constexpr int kV3Transfers = 3;                // OB3_TRANSFERS: in flight per direction
constexpr unsigned kV3ClockDelayTransfers = 3; // OB3_CLOCK_DELAY_TRANSFERS

// Bytes of one frame (all tracks) and of one v2 block.
int frameBytes(const ObTrack* tracks, int count);
inline int v2BlockLen(const ObTrack* tracks, int count) {
    return kV2HeaderLen + kV2FramesPerBlock * frameBytes(tracks, count);
}

// Device to host: `blocks` blocks from `data`, of which the first `bytes` arrived. Writes blocks * 7 frames of
// `count` floats to `out`; frames of blocks that did not arrive whole are zero.
void v2Decode(ObVersion, const ObTrack* tracks, int count, const uint8_t* data, int bytes, int blocks, float* out);
// Host to device: blocks * 7 frames of `count` floats from `in` into `blocks` blocks at `data`: header, counter
// (advanced by 7 per block), samples. The 28 unknown bytes are left as they are (zero).
void v2Encode(ObVersion, const ObTrack* tracks, int count, const float* in, int blocks, uint8_t* data,
              uint16_t& counter);

// One IN transfer of `packets` packets, packet i at data + i * kV3InPacketLen with packet_length[i] bytes received
// (< 0: the packet failed). Packets that failed, are short or claim 0 or more than 7 frames are skipped. Writes the
// first `channels` channels of every valid frame to `out` (room for packets * 7 frames) and returns how many frames.
int v3Decode(int channels, const uint8_t* data, const int* packet_length, int packets, float* out);
// One OUT transfer: `frames` frames of `channels` floats (channels beyond 2 ignored, missing ones zero) spread over
// `packets` packets at data + i * kV3OutPacketLen; `counter` runs on. frames is clamped to [packets, packets * 49].
void v3Encode(int channels, const float* in, int frames, uint8_t* data, int packets, uint16_t& counter);

// The v3 clock reflection (Overwitch's v3_clock_fifo, here one per stream, not a global): each IN transfer pushes
// the frames it carried (or the nominal count if it carried none or too many); each OUT transfer takes the count of
// three transfers before. Until the stream is synchronized, OUT uses the nominal count.
class ObV3Clock {
public:
    explicit ObV3Clock(int nominal_frames = 0) { reset(nominal_frames); }
    void reset(int nominal_frames);
    void push(int frames);
    // The frames of the next OUT transfer of `packets` packets.
    int next(bool synchronized, int packets);

private:
    uint16_t fifo_[256];
    uint8_t head_ = 0, tail_ = 0;
    int nominal_ = 0;
};

} // namespace ob
} // namespace bridge
