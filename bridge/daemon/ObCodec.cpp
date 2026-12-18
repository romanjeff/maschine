// See ObCodec.h. Derived from Overwitch (commit 2412fe69497d0ded49c1536dc434df18d21be65d), src/engine.c:
// ow_engine_read_usb_input_blocks_v2, ow_engine_write_usb_output_blocks_v2, read_usb_input_xfr_v3,
// write_usb_output_xfr_v3, get_usb_output_frames_v3. Copyright (C) 2019 Stefan Rehm, (C) 2021 David García Goñi,
// (C) 2026 Ladislav Rauch, (C) 2026 Zach Denton, under the MIT licence whose permission notice is in
// LICENSE-Overwitch-engine-MIT (it applies to the portions from engine.c); this file as a whole is GPLv3 as all of
// bridge/daemon/.
//
// Byte order is spelled out byte by byte instead of Overwitch's memcpy + be32toh, which only works on a
// little-endian host; the result is the same there.
#include "daemon/ObCodec.h"

#include <climits>
#include <cstring>

namespace bridge {
namespace ob {

namespace {

// A sample as Overwitch's float conversion, in double precision (int32 / INT32_MAX).
inline float toFloat(int32_t v) { return float(double(v) / double(INT32_MAX)); }

// Clamped, NaN -> 0, truncated toward zero.
inline int32_t toInt(float f) {
    double x = double(f);
    if (!(x == x)) x = 0.0;
    if (x > 1.0) x = 1.0;
    if (x < -1.0) x = -1.0;
    return int32_t(x * double(INT32_MAX));
}

} // namespace

int frameBytes(const ObTrack* tracks, int count) {
    int n = 0;
    for (int i = 0; i < count; ++i) n += tracks[i].size;
    return n;
}

void v2Decode(ObVersion version, const ObTrack* tracks, int count, const uint8_t* data, int bytes, int blocks,
              float* out) {
    const int blockLen = v2BlockLen(tracks, count);
    const int whole = bytes < 0 ? 0 : bytes / blockLen;
    float* f = out;
    for (int b = 0; b < blocks; ++b) {
        if (b >= whole) {   // did not arrive whole: silence
            memset(f, 0, sizeof(float) * size_t(kV2FramesPerBlock) * size_t(count));
            f += kV2FramesPerBlock * count;
            continue;
        }
        const uint8_t* s = data + size_t(b) * size_t(blockLen) + kV2HeaderLen;
        for (int j = 0; j < kV2FramesPerBlock; ++j)
            for (int k = 0; k < count; ++k) {
                const int size = tracks[k].size;
                uint32_t v;
                if (size == 4 && version == ObVersion::V2_1) {
                    // Overwitch: memcpy 4 bytes, hv >>= 8 (arithmetic, on the little-endian value), be32toh: the
                    // first byte drops out, the 24-bit sample moves up, and its lowest byte becomes the sign of s[3].
                    v = uint32_t(s[1]) << 24 | uint32_t(s[2]) << 16 | uint32_t(s[3]) << 8 | ((s[3] & 0x80) ? 0xffu : 0u);
                } else if (size == 4) {
                    v = uint32_t(s[0]) << 24 | uint32_t(s[1]) << 16 | uint32_t(s[2]) << 8 | s[3];
                } else if (size == 3) {
                    v = uint32_t(s[0]) << 24 | uint32_t(s[1]) << 16 | uint32_t(s[2]) << 8;
                } else {   // 2 (version 1 only, never here): as Overwitch's memcpy of `size` bytes
                    v = uint32_t(s[0]) << 24 | uint32_t(s[1]) << 16;
                }
                *f++ = toFloat(int32_t(v));
                s += size;
            }
    }
}

void v2Encode(ObVersion version, const ObTrack* tracks, int count, const float* in, int blocks, uint8_t* data,
              uint16_t& counter) {
    const int blockLen = v2BlockLen(tracks, count);
    const float* f = in;
    for (int b = 0; b < blocks; ++b) {
        uint8_t* blk = data + size_t(b) * size_t(blockLen);
        blk[0] = uint8_t(kV2HostHeader >> 8);
        blk[1] = uint8_t(kV2HostHeader);
        blk[2] = uint8_t(counter >> 8);
        blk[3] = uint8_t(counter);
        counter = uint16_t(counter + kV2FramesPerBlock);
        uint8_t* s = blk + kV2HeaderLen;
        for (int j = 0; j < kV2FramesPerBlock; ++j)
            for (int k = 0; k < count; ++k) {
                const int size = tracks[k].size;
                int32_t v = toInt(*f++);
                if (version == ObVersion::V2_1 && size == 4) v >>= 8;   // sign byte, then the 24-bit sample
                const uint32_t u = uint32_t(v);
                // Overwitch: htobe32, then the first `size` bytes.
                for (int i = 0; i < size; ++i) s[i] = uint8_t(u >> (24 - 8 * i));
                s += size;
            }
    }
}

int v3Decode(int channels, const uint8_t* data, const int* packet_length, int packets, float* out) {
    int valid = 0;
    for (int p = 0; p < packets; ++p) {
        const int len = packet_length[p];
        if (len < kV3InHeaderLen) continue;   // failed (< 0) or too short
        const uint8_t* packet = data + size_t(p) * size_t(kV3InPacketLen);
        const int frames = packet[0] | packet[1] << 8;
        if (frames == 0 || frames > kV3InMaxFrames) continue;
        if (len < kV3InHeaderLen + frames * kV3InWireChannels * 4) continue;
        float* dst = out + size_t(valid) * size_t(channels);
        for (int f = 0; f < frames; ++f) {
            const uint8_t* w = packet + kV3InHeaderLen + size_t(f) * kV3InWireChannels * 4;
            for (int c = 0; c < channels; ++c, w += 4)
                *dst++ = toFloat(int32_t(uint32_t(w[0]) | uint32_t(w[1]) << 8 | uint32_t(w[2]) << 16 |
                                         uint32_t(w[3]) << 24));
        }
        valid += frames;
    }
    return valid;
}

void v3Encode(int channels, const float* in, int frames, uint8_t* data, int packets, uint16_t& counter) {
    if (frames < packets) frames = packets;
    if (frames > packets * kV3OutMaxFrames) frames = packets * kV3OutMaxFrames;
    int remaining = frames, first = 0;
    for (int p = 0; p < packets; ++p) {
        uint8_t* packet = data + size_t(p) * size_t(kV3OutPacketLen);
        const int left = packets - p;
        int n = (remaining + left - 1) / left;   // spread evenly, larger packets first
        if (n > kV3OutMaxFrames) n = kV3OutMaxFrames;
        memset(packet, 0, size_t(kV3OutPacketLen));
        counter = uint16_t(counter + n);
        const uint16_t header = uint16_t(kV3OutHeaderBase | n);
        packet[0] = uint8_t(header);
        packet[1] = uint8_t(header >> 8);
        packet[2] = uint8_t(counter);
        packet[3] = uint8_t(counter >> 8);
        for (int f = 0; f < n; ++f) {
            uint8_t* w = packet + kV3OutHeaderLen + size_t(f) * kV3OutWireChannels * 4;
            const float* src = in + size_t(first + f) * size_t(channels);
            for (int c = 0; c < kV3OutWireChannels; ++c, w += 4) {
                const uint32_t u = uint32_t(toInt(c < channels ? src[c] : 0.0f));
                w[0] = uint8_t(u);
                w[1] = uint8_t(u >> 8);
                w[2] = uint8_t(u >> 16);
                w[3] = uint8_t(u >> 24);
            }
        }
        first += n;
        remaining -= n;
    }
}

void ObV3Clock::reset(int nominal_frames) {
    nominal_ = nominal_frames;
    head_ = uint8_t(kV3ClockDelayTransfers);
    tail_ = 0;
    for (uint16_t& f : fifo_) f = uint16_t(nominal_frames);
}

void ObV3Clock::push(int frames) { fifo_[head_++] = uint16_t(frames); }

int ObV3Clock::next(bool synchronized, int packets) {
    int frames = nominal_;
    if (synchronized) {
        const int depth = uint8_t(head_ - tail_);
        if (depth == 0 || depth > 12) tail_ = uint8_t(head_ - kV3ClockDelayTransfers);
        frames = fifo_[tail_++];
    }
    if (frames < packets) frames = packets;
    if (frames > packets * kV3OutMaxFrames) frames = packets * kV3OutMaxFrames;
    return frames;
}

} // namespace ob
} // namespace bridge
