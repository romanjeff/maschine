#include "core/PadMatcher.h"

#include <algorithm>
#include <utility>

namespace touchingpads {

namespace {

constexpr size_t kMaxRecent = 1024;  // far more than anyone plays in kLateNs
constexpr size_t kMaxDecided = 1024;  // the latest ones, if nobody takes them

template <class Event>
int64_t nsOf(const Event &event)
{
    return std::visit([](const auto &e) { return e.ns; }, event);
}

/// At equal times the pad comes first: it caused the note.
template <class Event>
bool before(const Event &a, const Event &b)
{
    return std::pair(nsOf(a), a.index()) < std::pair(nsOf(b), b.index());
}

} // namespace

void PadMatcher::add(const Event &event)
{
    const auto place = std::upper_bound(recent_.begin(), recent_.end(), event, before<Event>);
    const auto at = static_cast<size_t>(place - recent_.begin());
    // A note can also belong to the block applied last.
    const auto sameBlock = [&] {
        const auto *last = std::get_if<HostNote>(&recent_[at - 1]), *note = std::get_if<HostNote>(&event);
        return last && note && last->ns == note->ns;
    };
    if (at < applied_ || (at > 0 && at == applied_ && sameBlock()))
        replay_ = true;
    recent_.insert(place, event);
    while (!recent_.empty() && (recent_.size() > kMaxRecent || nsOf(recent_.front()) < nsOf(recent_.back()) - kLateNs))
        settleFirst();
}

/// Moves the first event, or block, from recent_ into settled_.
void PadMatcher::settleFirst()
{
    const size_t count = applyNext(settled_, recent_, 0, &decided_);
    if (count > applied_)  // now_ has not seen them yet
        replay_ = true;
    applied_ -= std::min(count, applied_);
    recent_.erase(recent_.begin(), recent_.begin() + static_cast<std::ptrdiff_t>(count));
    if (decided_.size() > 2 * kMaxDecided)
        decided_.erase(decided_.begin(), decided_.end() - kMaxDecided);
}

std::vector<PadMatcher::Decided> PadMatcher::takeDecided(int64_t ns)
{
    while (!recent_.empty() && nsOf(recent_.front()) < ns - kLateNs)
        settleFirst();
    return std::exchange(decided_, {});
}

void PadMatcher::releaseAll(int64_t ns)
{
    for (uint8_t pad = 0; pad < kPads; ++pad)
        add(PadEvent{ns, pad, 3, 0});
}

/// Applies the event at from, or the whole block if it is a note. Returns how many events that were.
size_t PadMatcher::applyNext(PadRules &state, const std::deque<Event> &events, size_t from,
                             std::vector<Decided> *decided)
{
    if (const auto *pad = std::get_if<PadEvent>(&events[from])) {
        state.apply(*pad);
        return 1;
    }
    std::vector<HostNote> block;
    for (size_t i = from; i < events.size(); ++i) {
        const auto *note = std::get_if<HostNote>(&events[i]);
        if (!note || (!block.empty() && note->ns != block[0].ns))
            break;
        block.push_back(*note);
    }
    state.apply(block, decided);
    return block.size();
}

const PadRules &PadMatcher::now() const
{
    if (replay_) {
        now_ = settled_;
        applied_ = 0;
        replay_ = false;
    }
    while (applied_ < recent_.size())
        applied_ += applyNext(now_, recent_, applied_);
    return now_;
}

void PadMatcher::remove(int instance)
{
    std::erase_if(recent_, [&](const Event &e) {
        const auto *note = std::get_if<HostNote>(&e);
        return note && note->instance == instance;
    });
    settled_.forget(instance);
    replay_ = true;
}

int PadMatcher::padFor(int instance, int pitch) const
{
    const PadRules &state = now();
    uint16_t pads = 0;
    bool hardest = false;
    for (const PadRules::Sounding &s : state.sounding)
        if (s.instance == instance && s.pitch == pitch) {
            pads |= s.pads;
            hardest |= s.hardest;
        }
    if (pads)
        return state.hardestOf(pads);
    return hardest && state.owns(instance) ? kHardest : kNoPad;
}

} // namespace touchingpads
