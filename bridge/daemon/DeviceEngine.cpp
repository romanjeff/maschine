// See DeviceEngine.h for the threads, the order per transfer and the fixed delay.
#include "daemon/DeviceEngine.h"

#include "core/Resampler.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace bridge {

namespace {

constexpr double kMarginSeconds = 0.002;   // room for the delay error, see DeviceEngine.h
constexpr double kSettled = 8.0;           // frames: a delay error this small is the target
constexpr double kPidSilence = 0.5;        // seconds before another pid's samples are taken
constexpr double kForwardJump = 0.050;     // seconds of counter beyond the time elapsed: a restarted clock
constexpr double kMaxMaschineRate = 48000.0;
constexpr double kRatioStep = 0.005;       // a ratio change this large (relative) is a step: a rate change or restart

bool supportedRate(double r) { return r == 44100.0 || r == 48000.0; }

uint64_t nanoseconds(double t) { return t > 0.0 ? uint64_t(t * 1e9) : 0; }

} // namespace

DeviceEngine::DeviceEngine(Backend& backend, Segment& segment, int target_delay_frames,
                           std::vector<int> sources_in_use, int quality)
    : backend_(backend), seg_(segment), target_(target_delay_frames), inUse_(std::move(sources_in_use)),
      quality_(quality), loop_(48000.0, 44100.0, target_delay_frames) {}

DeviceEngine::~DeviceEngine() { stop(); }

bool DeviceEngine::start(std::string& why) {
    if (started_) { why = "already started"; return false; }
    const DeviceDescription desc = backend_.describe();
    SegmentHeader& h = seg_.header();
    if (!(desc.rate > 0.0)) { why = "device rate unknown"; return false; }
    if (h.source_count != desc.sources.size()) { why = "segment and device have different sources"; return false; }
    for (size_t i = 0; i < desc.sources.size(); ++i)
        if (h.sources[i].channels != desc.sources[i].channels) {
            why = "segment and device differ in the channels of source " + std::to_string(i);
            return false;
        }
    if (inUse_.empty()) { why = "no source in use"; return false; }

    // Device channel offsets of every source, then the resampled channels of the sources in use, in that order.
    std::vector<int> offset(desc.sources.size());
    devChannels_ = 0;
    for (size_t i = 0; i < desc.sources.size(); ++i) { offset[i] = devChannels_; devChannels_ += desc.sources[i].channels; }
    std::vector<bool> seen(desc.sources.size(), false);
    channelMap_.clear(); sourceChannels_.clear(); sourceOffset_.clear(); rings_.clear();
    for (int s : inUse_) {
        if (s < 0 || size_t(s) >= desc.sources.size()) { why = "source " + std::to_string(s) + " does not exist"; return false; }
        if (seen[size_t(s)]) { why = "source " + std::to_string(s) + " given twice"; return false; }
        seen[size_t(s)] = true;
        sourceOffset_.push_back(int(channelMap_.size()));
        sourceChannels_.push_back(desc.sources[size_t(s)].channels);
        for (int c = 0; c < desc.sources[size_t(s)].channels; ++c) channelMap_.push_back(offset[size_t(s)] + c);
        rings_.push_back(seg_.source(s));
    }
    inChannels_ = int(channelMap_.size());
    devRate_ = desc.rate;

    try {
        resampler_ = std::make_unique<Resampler>(inChannels_, quality_);
    } catch (const std::exception& e) {
        why = e.what();
        return false;
    }

    // The fixed delay, in frames of the rate the rings run at (the segment's): see DeviceEngine.h.
    const double masRate = supportedRate(double(h.rate)) ? double(h.rate) : 44100.0;
    lookahead_ = int(std::ceil(resampler_->delayFrames() * masRate / devRate_));
    margin_ = int(std::lround(kMarginSeconds * masRate));
    delay_ = target_ + lookahead_ + margin_;
    startRate_ = rate_ = masRate;
    loop_ = DriftLoop(devRate_, masRate, delay_);

    // Room for one call's output: at most kMaxBlock input frames at the largest ratio (nominal + 1000 ppm).
    outCapacity_ = int(std::ceil(kMaxBlock * kMaxMaschineRate / devRate_ * 1.001)) + 16;
    in_.assign(size_t(kMaxBlock) * size_t(inChannels_), 0.0f);
    out_.assign(size_t(outCapacity_) * size_t(inChannels_), 0.0f);
    tmp_.assign(size_t(outCapacity_) * size_t(kMaxChannels), 0.0f);
    history_.assign(size_t(kFadeFrames) * size_t(inChannels_), 0.0f);
    fadeTail_.assign(size_t(kFadeFrames) * size_t(inChannels_), 0.0f);
    tailPending_ = false;
    devFrames_ = 0;
    streaming_ = skipping_ = unsupported_ = everLocked_ = false;
    muteLeft_ = 0;
    rampPos_ = kFadeFrames;
    written_ = 0;
    head_.store(0); tail_.store(0);
    connected_.store(true);
    // Clock-thread state: onMaschineClock() is not called before start() returns (DeviceEngine.h).
    pid_ = 0;
    pidSeen_ = lastNow_ = 0.0;
    haveLast_ = restartPending_ = false;
    lastFrame_ = 0;
    lastSeq_ = 0;

    h.delay_frames.store(delay_, std::memory_order_release);
    h.state.store(1, std::memory_order_release);

    Backend::Callbacks cb;
    cb.captured = [this](const float* frames, int count, double now) { onCaptured(frames, count, now); };
    cb.connection = [this](bool connected) { onConnection(connected); };
    cb.lost = [this](int count, double now) { onLost(count, now); };
    if (!backend_.start(std::move(cb), why)) {
        h.state.store(0, std::memory_order_release);
        return false;
    }
    started_ = true;
    return true;
}

void DeviceEngine::stop() {
    if (!started_) return;
    backend_.stop();   // no callback runs after this
    started_ = false;
    seg_.header().state.store(0, std::memory_order_release);
}

// ---- clock thread ----

void DeviceEngine::onMaschineClock(ClockSample s, double rate, uint32_t pid) {
    bool restart = false;
    if (pid != 0 && pid != pid_) {
        if (pid_ != 0 && s.now - pidSeen_ <= kPidSilence) {   // another writer while ours is alive: not ours
            ignored_.fetch_add(1, std::memory_order_relaxed);
            if (!connected_.load(std::memory_order_acquire)) beat(s.now);
            return;
        }
        restart = pid_ != 0;   // ours went silent and a new one publishes: Maschine restarted
        pid_ = pid;
    }
    if (pid != 0) pidSeen_ = s.now;
    // A counter that jumped forward beyond the time elapsed, or went back: a new clock (ClockShare seeds a restarted
    // Maschine forward). The drift loop starts again, forward only.
    if (haveLast_ && !restart && rate > 0.0)
        restart = s.frame < lastFrame_ || double(s.frame - lastFrame_) > (s.now - lastNow_ + kForwardJump) * rate;
    haveLast_ = true;
    lastNow_ = s.now;
    lastFrame_ = s.frame;
    restart = restart || restartPending_;
    restartPending_ = !push({s.now, s.frame, rate, restart}) && restart;
    if (!connected_.load(std::memory_order_acquire)) beat(s.now);
}

bool DeviceEngine::pollClock(const ClockReader& reader, uint64_t now_ns) {
    ClockReading c{};
    const bool fresh = reader.read(c) && c.seq != lastSeq_;
    if (fresh) {
        lastSeq_ = c.seq;
        onMaschineClock({double(c.now_ns) * 1e-9, c.frame}, c.rate, c.pid);
    } else if (!connected_.load(std::memory_order_acquire)) {
        seg_.beat(now_ns);
    }
    return fresh;
}

bool DeviceEngine::push(const ClockItem& item) {
    const uint32_t t = tail_.load(std::memory_order_relaxed);
    if (t - head_.load(std::memory_order_acquire) >= kQueue) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    queue_[t % kQueue] = item;
    tail_.store(t + 1, std::memory_order_release);
    return true;
}

bool DeviceEngine::pop(ClockItem& item) {
    const uint32_t h = head_.load(std::memory_order_relaxed);
    if (h == tail_.load(std::memory_order_acquire)) return false;
    item = queue_[h % kQueue];
    head_.store(h + 1, std::memory_order_release);
    return true;
}

void DeviceEngine::beat(double now) { seg_.beat(nanoseconds(now)); }

// ---- the back end's processing thread ----

void DeviceEngine::onConnection(bool connected) {
    connected_.store(connected, std::memory_order_release);
    // Readers fade on NotConnected; the first transfer after a replug sets the state again (the re-sync to the same
    // delay happens there: the frames missed make the delay error far below -margin).
    if (!connected) seg_.header().state.store(3, std::memory_order_release);
}

// Frames the back end lost before they reached us (ruling 60): the device clock went on, so they count as delivered
// (the DLL's frame count stays exact and W keeps its place), and the loop re-syncs to the target. The next transfer's
// write position then differs from where the stream stopped, so place() mutes, fades in and writes the fade-out tail
// over the gap, as after any break. Without lost() the underrun test (delay error < -margin) catches the loss.
void DeviceEngine::onLost(int count, double now) {
    if (count <= 0) return;
    lostFrames_.fetch_add(uint64_t(count), std::memory_order_relaxed);
    applyClockSamples();
    devFrames_ += count;
    const bool anchoredBefore = loop_.anchored();
    loop_.onDevice({now, devFrames_});
    if (anchoredBefore && loop_.anchored() && !unsupported_) {
        loop_.resyncToTarget();
        skipping_ = false;
        resyncs_.fetch_add(1, std::memory_order_relaxed);
    }
}

void DeviceEngine::restartLoop(double rate) {
    loop_ = DriftLoop(devRate_, rate, delay_);   // no allocation: DriftLoop is a plain value
    skipping_ = false;
    restarts_.fetch_add(1, std::memory_order_relaxed);
}

void DeviceEngine::applyClockSamples() {
    ClockItem it;
    while (pop(it)) {
        if (!supportedRate(it.rate)) { unsupported_ = true; continue; }
        bool restart = it.restart;
        if (unsupported_) { unsupported_ = false; restart = true; }   // back from an unsupported rate: a new stream
        if (restart) restartLoop(it.rate);
        if (it.rate != rate_) {
            rate_ = it.rate;
            std::atomic_ref<uint32_t>(seg_.header().rate).store(uint32_t(it.rate), std::memory_order_relaxed);
            // The fixed delay keeps its frames; what the readers and the resampler need is time and scales with the
            // rate. The margin is what is left of the delay at the new rate, so that an underrun is still caught
            // (e < -margin) before a reader can find a block incomplete.
            lookahead_ = int(std::ceil(resampler_->delayFrames() * rate_ / devRate_));
            // The target is a block plus a transfer: the transfer's share is time and grows at a higher rate, the
            // block is Maschine's frames and does not shrink at a lower one, so the need never drops below the
            // frames the target was set to.
            const int need = std::max(target_, int(std::ceil(target_ * rate_ / startRate_))) + lookahead_;
            margin_ = std::max(0, delay_ - need);
        }
        loop_.setMaschineRate(it.rate);
        loop_.onMaschine({it.now, it.frame});
    }
}

void DeviceEngine::onCaptured(const float* frames, int count, double now) {
    if (count <= 0) return;
    transfers_.fetch_add(1, std::memory_order_relaxed);
    const FrameIndex first = devFrames_;
    devFrames_ += count;
    applyClockSamples();
    const bool anchoredBefore = loop_.anchored();
    loop_.onDevice({now, devFrames_});
    uint32_t state;
    if (unsupported_) {
        state = 4;   // nothing written at a rate the readers cannot follow
    } else if (!anchoredBefore || !loop_.anchored()) {
        // Not placed yet. If the loop anchored in this onDevice(), it did so at the end of this transfer (the first
        // report only seeds the device clock): the next transfer is the first one placed. After a restart (a fresh
        // loop) this is one transfer of silence, not a new start: ruling 20 keeps the header running, since a
        // reader would fade out for a whole transfer (5.3 ms at 256 frames) on a state of 1.
        state = everLocked_ ? 2 : 1;
    } else {
        place(frames, count, first);
        // Ruling 20: only the stream's first start waits for the lock; a restart later (rate change, Maschine
        // restart, unsupported rate gone) keeps writing audio while the loop tunes again.
        everLocked_ = everLocked_ || loop_.locked();
        state = everLocked_ ? 2 : 1;
    }
    delayError_.store(loop_.delayError(), std::memory_order_relaxed);
    locked_.store(loop_.locked(), std::memory_order_relaxed);
    // A transfer that arrives after connection(false) (another thread may deliver it) must not hide "not connected":
    // the state is ours again only after connection(true). connection(false) clears connected_ before it stores 3,
    // so if it comes between the check and the store, the compare-exchange fails and the check is made again.
    std::atomic<uint32_t>& st = seg_.header().state;
    uint32_t cur = st.load(std::memory_order_acquire);
    while (connected_.load(std::memory_order_acquire) &&
           !st.compare_exchange_weak(cur, state, std::memory_order_acq_rel, std::memory_order_acquire)) {
    }
    // ABA: connection(false) can clear connected_ and store 3 between our load and a compare-exchange that then
    // succeeds because the state went back to `cur` meanwhile. If connected_ is false now, give "not connected" back
    // (only if nobody has changed the state since our store).
    if (!connected_.load(std::memory_order_acquire)) {
        uint32_t mine = state;
        st.compare_exchange_strong(mine, 3u, std::memory_order_acq_rel, std::memory_order_acquire);
    }
    beat(now);
}

void DeviceEngine::place(const float* frames, int count, FrameIndex first) {
    // Recovery (ruling 18).
    FrameIndex skip = 0;
    const double e = loop_.delayError();
    if (e < -margin_) {
        loop_.resyncToTarget();   // underrun: forward to the target; the ring zero-fills the gap
        skipping_ = false;
        resyncs_.fetch_add(1, std::memory_order_relaxed);
    } else if (loop_.locked() && (skipping_ || e > kMarginSeconds * rate_)) {
        skipping_ = true;   // too much delay (Maschine stalled): drop device frames until it is the target again
        skip = std::clamp<FrameIndex>(std::llround(e / loop_.ratio()), 0, count);
        if (skip > 0) {
            loop_.skipDeviceFrames(skip);
            skips_.fetch_add(1, std::memory_order_relaxed);
            skippedFrames_.fetch_add(uint64_t(skip), std::memory_order_relaxed);
        }
        if (loop_.delayError() <= kSettled) skipping_ = false;
    }

    const double ratio = loop_.ratio();
    const double start = loop_.writePosition(first + skip);
    bool discontinuity = skip > 0;
    if (streaming_ && std::fabs(ratio - lastRatio_) > kRatioStep * lastRatio_) {
        // A step of the ratio (Maschine's rate changed, or a fresh loop): the input still inside the resampler
        // (owed / lastRatio_ input frames, about its lookahead) comes out at the new ratio, not at the one the loop
        // counted it at. Uncorrected, that would leave lookahead * step for good (+2 frames at 44.1 -> 48 kHz).
        // Corrected at steps only, where the output is muted anyway: drift moves the ratio by ppm, which telescopes
        // to far below a frame, and shifting the output there would move the write index by a frame now and then.
        const double owed = nextStart_ - outExact_;
        outExact_ -= owed / lastRatio_ * (ratio - lastRatio_);
        discontinuity = true;
    }
    lastRatio_ = ratio;
    if (!streaming_) {
        outExact_ = start;   // the resampler is fresh: its first output frame is this input frame
        streaming_ = true;
    } else if (start != nextStart_) {
        // The loop's write position moved (re-sync, restart, rate change, frames not fed): the output stream moves
        // with it, exactly; exactly 0 otherwise (same arithmetic as the loop's). Whole frames except after a fresh
        // loop; outExact_ keeps the fraction, so that restarts never add up rounding (frames go to the nearest
        // whole index of the exact position).
        const FrameIndex before = std::llround(outExact_);
        outExact_ += start - nextStart_;
        discontinuity = discontinuity || std::llround(outExact_) != before;
    }
    nextStart_ = start + double(count - skip) * ratio;
    if (discontinuity) {
        // The resampler still holds input from before: mute what mixes old and new, then fade in. What was written
        // before goes out with a fade-out tail.
        muteLeft_ = 2 * lookahead_;
        rampPos_ = 0;
        startTail();
    }

    for (FrameIndex pos = skip; pos < count;) {
        const int n = int(std::min<FrameIndex>(count - pos, kMaxBlock));
        const float* src = frames + size_t(pos) * size_t(devChannels_);
        for (int i = 0; i < n; ++i)
            for (int c = 0; c < inChannels_; ++c)
                in_[size_t(i) * size_t(inChannels_) + size_t(c)] =
                    src[size_t(i) * size_t(devChannels_) + size_t(channelMap_[size_t(c)])];
        // Resampler::process() converts the whole call at `ratio` (no ramp from the last call's ratio), so the
        // output follows the loop's n * ratio exactly, whatever the room (resampler_bench_test).
        int fed = 0;
        for (;;) {   // one call: room for all of it; more only if libsamplerate held output back
            int used = 0;
            const int got = resampler_->process(in_.data() + size_t(fed) * size_t(inChannels_), n - fed, out_.data(),
                                                outCapacity_, ratio, &used);
            if (got < 0) break;   // invalid ratio: cannot happen, the loop clamps it
            if (got > 0) emit(out_.data(), got);
            fed += used;
            if (fed >= n && got < outCapacity_) break;
            if (used == 0 && got == 0) break;
        }
        pos += n;
    }
}

void DeviceEngine::emit(float* out, int frames) {
    const size_t ch = size_t(inChannels_);
    for (int i = 0; i < frames && (muteLeft_ > 0 || rampPos_ < kFadeFrames); ++i) {
        float gain;
        if (muteLeft_ > 0) { --muteLeft_; gain = 0.0f; }
        else gain = float(rampPos_++) * (1.0f / kFadeFrames);
        for (size_t c = 0; c < ch; ++c) out[size_t(i) * ch + c] *= gain;
    }
    // Forward only: frames below what is written are dropped, never rewritten (readers are not safe against it).
    const FrameIndex outPos = std::llround(outExact_);
    int from = 0;
    if (outPos < written_) {
        from = int(std::min<FrameIndex>(written_ - outPos, frames));
        overlapFrames_.fetch_add(uint64_t(from), std::memory_order_relaxed);
    }
    const FrameIndex at = outPos + from;
    const int n = frames - from;
    outExact_ += frames;
    if (n <= 0) return;
    float* data = out + size_t(from) * ch;
    if (tailPending_) {
        const FrameIndex tailEnd = tailFrom_ + kFadeFrames;
        // A gap before these frames (a re-sync or restart moved forward): the tail first; the ring fills the rest
        // of the gap with zeros.
        if (at > written_ && written_ < tailEnd)
            writeFrames(fadeTail_.data() + size_t(written_ - tailFrom_) * ch, int(std::min(at, tailEnd) - written_),
                        written_);
        // The tail under the frames that overlap it (muted, then fading in).
        for (FrameIndex f = std::max(at, tailFrom_); f < std::min(at + n, tailEnd); ++f)
            for (size_t c = 0; c < ch; ++c)
                data[size_t(f - at) * ch + c] += fadeTail_[size_t(f - tailFrom_) * ch + c];
        tailPending_ = at + n < tailEnd;
    }
    writeFrames(data, n, at);
}

void DeviceEngine::writeFrames(const float* frames, int count, FrameIndex at) {
    const size_t ch = size_t(inChannels_);
    auto slot = [](FrameIndex f) { return size_t(((f % kFadeFrames) + kFadeFrames) % kFadeFrames); };
    // Every source in use at the same Maschine frame index.
    for (size_t s = 0; s < rings_.size(); ++s) {
        const int sc = sourceChannels_[s], so = sourceOffset_[s];
        for (int i = 0; i < count; ++i)
            for (int c = 0; c < sc; ++c)
                tmp_[size_t(i) * size_t(sc) + size_t(c)] = frames[size_t(i) * ch + size_t(so + c)];
        rings_[s].write(at, tmp_.data(), count);
    }
    // The history the next tail mirrors: zeros for a gap the ring filled, then these frames (the last 64 of them).
    for (FrameIndex f = std::max(written_, at - kFadeFrames); f < at; ++f)
        std::fill_n(history_.data() + slot(f) * ch, ch, 0.0f);
    for (int i = std::max(0, count - kFadeFrames); i < count; ++i)
        std::copy_n(frames + size_t(i) * ch, ch, history_.data() + slot(at + i) * ch);
    written_ = at + count;
    writtenTo_.store(written_, std::memory_order_relaxed);
}

void DeviceEngine::startTail() {
    // Frame written_ + k gets frame written_ - 1 - k at gain (63 - k) / 64: continuous with the last frame written,
    // silent after 64 frames. A tail still running is replaced: the history already holds what of it was written.
    const size_t ch = size_t(inChannels_);
    for (int k = 0; k < kFadeFrames; ++k) {
        const FrameIndex f = written_ - 1 - k;
        const size_t slot = size_t(((f % kFadeFrames) + kFadeFrames) % kFadeFrames);
        const float gain = float(kFadeFrames - 1 - k) * (1.0f / kFadeFrames);
        for (size_t c = 0; c < ch; ++c) fadeTail_[size_t(k) * ch + c] = history_[slot * ch + c] * gain;
    }
    tailFrom_ = written_;
    tailPending_ = true;
}

DeviceEngine::Stats DeviceEngine::stats() const {
    Stats s{};
    s.transfers = transfers_.load(std::memory_order_relaxed);
    s.resyncs = resyncs_.load(std::memory_order_relaxed);
    s.skips = skips_.load(std::memory_order_relaxed);
    s.skippedFrames = skippedFrames_.load(std::memory_order_relaxed);
    s.restarts = restarts_.load(std::memory_order_relaxed);
    s.overlapFrames = overlapFrames_.load(std::memory_order_relaxed);
    s.ignoredSamples = ignored_.load(std::memory_order_relaxed);
    s.droppedSamples = dropped_.load(std::memory_order_relaxed);
    s.lostFrames = lostFrames_.load(std::memory_order_relaxed);
    s.writtenTo = writtenTo_.load(std::memory_order_relaxed);
    s.delayError = delayError_.load(std::memory_order_relaxed);
    s.locked = locked_.load(std::memory_order_relaxed);
    return s;
}

} // namespace bridge
