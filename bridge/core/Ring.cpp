#include "core/Ring.h"

#include <algorithm>
#include <atomic>

// ThreadSanitizer does not model fences and warns; the fences are still compiled in. Samples are relaxed atomics, so
// TSan has no race to report; it cannot check the ordering argument (see Ring.h), which the stress test exercises.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wtsan"
#endif

namespace bridge {

namespace {
// Samples are shared between a writing and reading thread; relaxed atomics make that race-free (and cost a plain mov).
static_assert(std::atomic_ref<float>::is_always_lock_free, "sample access must be lock-free");
inline float load(float* p) { return std::atomic_ref<float>(*p).load(std::memory_order_relaxed); }
inline void store(float* p, float v) { std::atomic_ref<float>(*p).store(v, std::memory_order_relaxed); }
} // namespace

void RingView::storeChunk(FrameIndex at, const float* frames, int count) {
    const uint32_t ch = h_->channels, cap = h_->capacity;
    // Order the earlier publish of written_to before these stores: a reader that sees one of them also sees
    // a written_to of at least `at` after its acquire fence (fence-to-fence synchronisation).
    std::atomic_thread_fence(std::memory_order_release);
    for (int i = 0; i < count; ++i) {
        float* dst = samples_ + size_t((at + i) % cap) * ch;
        for (uint32_t c = 0; c < ch; ++c) store(dst + c, frames ? frames[size_t(i) * ch + c] : 0.0f);
    }
    const FrameIndex end = at + count;
    if (end > h_->written_to.load(std::memory_order_relaxed)) h_->written_to.store(end, std::memory_order_release);
}

void RingView::write(FrameIndex at, const float* frames, int count) {
    const int guard = int(guardFrames(h_->capacity));
    const FrameIndex written = h_->written_to.load(std::memory_order_relaxed);
    for (FrameIndex gap = at - written; gap > 0;) {  // silence for the frames skipped
        // Only the last capacity frames of a long gap matter, but zeroing a whole ring is cheap enough and simple.
        const int n = int(std::min<FrameIndex>(gap, guard));
        storeChunk(at - gap, nullptr, n);
        gap -= n;
    }
    for (int done = 0; done < count;) {
        const int n = std::min(count - done, guard);
        storeChunk(at + done, frames + size_t(done) * h_->channels, n);
        done += n;
    }
}

void RingView::read(FrameIndex at, float* out, int count, bool* complete) const {
    const uint32_t ch = h_->channels, cap = h_->capacity;
    const FrameIndex w1 = h_->written_to.load(std::memory_order_acquire);
    // Copy what may be valid: frames below w1 and not already overwritten as of w1.
    const FrameIndex first = std::max<FrameIndex>({at, 0, w1 - cap});
    const FrameIndex last = std::min<FrameIndex>(at + count, w1);
    for (FrameIndex f = first; f < last; ++f) {
        const float* src = samples_ + size_t(f % cap) * ch;
        float* dst = out + size_t(f - at) * ch;
        for (uint32_t c = 0; c < ch; ++c) dst[c] = load(const_cast<float*>(src) + c);
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    const FrameIndex w2 = h_->written_to.load(std::memory_order_relaxed);
    // A chunk that was in flight when the writer last published w2 may have overwritten frames below this.
    const FrameIndex safeFrom = w2 + guardFrames(cap) - cap;
    const FrameIndex end = at + count;
    const FrameIndex good0 = std::clamp(std::max(first, safeFrom), at, end);
    const FrameIndex good1 = std::clamp(last, good0, end);
    const auto zero = [&](FrameIndex from, FrameIndex to) {
        for (FrameIndex f = from; f < to; ++f)
            for (uint32_t c = 0; c < ch; ++c) out[size_t(f - at) * ch + c] = 0.0f;
    };
    zero(at, good0);
    zero(good1, end);
    const bool ok = (good0 == at && good1 == end);
    *complete = ok;
}

} // namespace bridge
