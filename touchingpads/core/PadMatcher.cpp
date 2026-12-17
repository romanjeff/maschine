#include "core/PadMatcher.h"

#include <algorithm>
#include <utility>

namespace touchingpads {

namespace {

constexpr size_t kMaxRecent = 1024;   // far more than anyone plays in kLateNs
constexpr size_t kMaxSounding = 256;  // only reached if note-offs get lost

template <class T>
bool contains(const std::vector<T> &all, const T &one)
{
    return std::find(all.begin(), all.end(), one) != all.end();
}

uint16_t bit(int pad) { return static_cast<uint16_t>(1u << pad); }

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
    while (recent_.size() > kMaxRecent || nsOf(recent_.front()) < nsOf(recent_.back()) - kLateNs) {
        const size_t count = applyNext(settled_, recent_, 0);
        if (count > applied_)  // now_ has not seen them yet
            replay_ = true;
        applied_ -= std::min(count, applied_);
        recent_.erase(recent_.begin(), recent_.begin() + static_cast<std::ptrdiff_t>(count));
        if (recent_.empty())
            break;
    }
}

/// Applies the event at from, or the whole block if it is a note. Returns how many events that were.
size_t PadMatcher::applyNext(State &state, const std::deque<Event> &events, size_t from)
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
    state.apply(block);
    return block.size();
}

const PadMatcher::State &PadMatcher::now() const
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
    const State &state = now();
    uint16_t pads = 0;
    bool hardest = false;
    for (const Sounding &s : state.sounding)
        if (s.instance == instance && s.pitch == pitch) {
            pads |= s.pads;
            hardest |= s.hardest;
        }
    int best = kNoPad;
    for (int p = 0; p < kPads; ++p)
        if (pads & bit(p)
            && (best == kNoPad
                || std::pair(state.pads[p].held, state.pads[p].value) > std::pair(state.pads[best].held, state.pads[best].value)))
            best = p;
    return best == kNoPad && hardest && state.owns(instance) ? kHardest : best;
}

int PadMatcher::hardestHeld() const
{
    const State &state = now();
    int best = kNoPad;
    for (int p = 0; p < kPads; ++p)
        if (state.pads[p].held && (best == kNoPad || state.pads[p].value > state.pads[best].value))
            best = p;
    return best;
}

// ----------------------------------------------------------------------- one event after the other

void PadMatcher::State::apply(const PadEvent &event)
{
    presses.advance(event.ns);
    Pad &pad = pads[event.pad];
    switch (event.type) {
    case 0:
    case 1:
        presses.press(event);
        pad.held = true;
        pad.noted = pad.sounded = false;
        unmatched.clear();
        std::erase_if(matches, [&](const Match &m) { return m.pad == event.pad; });
        for (Sounding &s : sounding)  // what still sounds from the press before does not follow this one
            s.pads &= static_cast<uint16_t>(~bit(event.pad));
        break;
    case 2:
    case 3:
        pad.held = false;
        pad.value = pad.valueBefore = 0;
        unmatched.clear();
        if (!anyHeld()) {
            owners.clear();
            matches.clear();
        }
        break;
    case 4:
        pad.valueBefore = pad.value;
        pad.value = event.value;
        break;
    default:
        break;
    }
}

/// The notes of one block, in their order. Those of one instance and velocity are matched together.
void PadMatcher::State::apply(const std::vector<HostNote> &block)
{
    presses.advance(block[0].ns);
    std::vector<int> pressed(block.size(), kNoPad);
    std::vector<bool> seen(block.size(), false);
    for (size_t i = 0; i < block.size(); ++i) {
        const HostNote &note = block[i];
        if (!note.on) {
            end(note);
            continue;
        }
        if (!seen[i]) {
            std::vector<size_t> members;
            std::vector<uint8_t> pitches;
            for (size_t j = i; j < block.size(); ++j)
                if (block[j].on && block[j].instance == note.instance && block[j].velocity == note.velocity) {
                    members.push_back(j);
                    pitches.push_back(block[j].pitch);
                    seen[j] = true;
                }
            const std::vector<int> its = matchPresses(pitches, note);
            for (size_t k = 0; k < its.size(); ++k)
                pressed[members[k]] = its[k];
        }
        if (sounding.size() >= kMaxSounding)
            sounding.erase(sounding.begin());
        sounding.push_back(pressed[i] == kNoPad ? follow(note) : Sounding{note.instance, note.pitch, bit(pressed[i]), false});
    }
}

void PadMatcher::State::forget(int instance)
{
    std::erase(owners, instance);
    std::erase(played, instance);
    std::erase_if(sounding, [&](const Sounding &s) { return s.instance == instance; });
    std::erase_if(unmatched, [&](const auto &u) { return u.first == instance; });
    std::erase_if(matches, [&](const Match &m) { return m.instance == instance; });
    for (Pad &p : pads)
        if (p.instance == instance) {
            p.instance = -1;
            p.pitches.reset();
        }
}

bool PadMatcher::State::owns(int instance) const { return contains(owners, instance); }

bool PadMatcher::State::anyHeld() const
{
    return std::any_of(pads.begin(), pads.end(), [](const Pad &p) { return p.held; });
}

/// Rule 1, for the notes of one block, instance and velocity. One pad for each, or none at all.
std::vector<int> PadMatcher::State::matchPresses(const std::vector<uint8_t> &pitches, const HostNote &first)
{
    const std::vector<int> its = presses.match(pitches, first.velocity);
    for (size_t i = 0; i < its.size(); ++i)
        play(its[i], first.instance, pitches[i], i == 0 || its[i] != its[0]);  // all one pad, or all different
    if (!its.empty())
        return its;
    // Does the note speak against the velocity map? Not if it explains itself: a pitch of another held pad
    // (arp), or an instance that never got a press's notes although others did (pattern). An unexplained pitch
    // of an instance that is played cannot be told apart.
    const int waiting = presses.onlyWaiting();
    if (waiting != -1 && !(rememberedBy(first) & ~bit(waiting)) && (played.empty() || contains(played, first.instance)))
        presses.misfit(waiting, first.velocity);
    return its;
}

/// The pad's press made this note; first: of one or more.
void PadMatcher::State::play(int number, int instance, uint8_t pitch, bool first)
{
    Pad &pad = pads[number];
    if (first) {
        if (pad.remembers(instance) && pad.root != pitch) {
            // Keyboard mode has changed. Whole octaves move every pad; another root or scale, nobody knows.
            const int shift = pitch - pad.root;
            for (Pad &other : pads)
                if (&other != &pad && other.remembers(instance)) {
                    const int root = other.root + shift;
                    if (shift % 12 != 0 || root < 0 || root > 127) {
                        other.pitches.reset();
                        continue;
                    }
                    other.root = static_cast<uint8_t>(root);
                    if (shift > 0)
                        other.pitches <<= static_cast<size_t>(shift);
                    else
                        other.pitches >>= static_cast<size_t>(-shift);
                }
        }
        pad.noted = true;
        pad.remember(instance, pitch);
    }
    pad.pitches.set(pitch);
    if (anyHeld() && !owns(instance))
        owners.push_back(instance);
    if (!contains(played, instance))
        played.push_back(instance);
}

void PadMatcher::Pad::remember(int anInstance, uint8_t pitch)
{
    instance = anInstance;
    root = pitch;
    pitches.reset();
    pitches.set(pitch);
    sounded = true;
}

/// Rules 2 to 4.
PadMatcher::Sounding PadMatcher::State::follow(const HostNote &note)
{
    Sounding s{note.instance, note.pitch, 0, false};
    if (!owns(note.instance))
        return s;
    if (const uint16_t its = rememberedBy(note)) {
        bool allOff = true;
        for (int p = 0; p < kPads; ++p)
            if (its & bit(p)) {
                pads[p].sounded = true;
                allOff &= clearlyOff(p, note.velocity);
            }
        if (!allOff)
            s.pads = its;
        else if (const int pad = onlyMatch(note); pad != kNoPad)
            s.pads = bit(pad);
        return s;
    }
    const int matching = repeatedMatch(note);
    const bool paired = pairUnknown(note);  // in any case: it makes pads remember
    if (matching != kNoPad)
        s.pads = bit(matching);
    else if (paired)
        s.pads = rememberedBy(note);
    else
        s.hardest = !note.playing;
    return s;
}

uint16_t PadMatcher::State::rememberedBy(const HostNote &note) const
{
    for (int pitch = note.pitch; pitch >= 0; pitch -= 12) {
        uint16_t its = 0;
        for (int p = 0; p < kPads; ++p)
            if (pads[p].held && pads[p].remembers(note.instance) && pads[p].pitches[static_cast<size_t>(pitch)])
                its |= bit(p);
        if (its)
            return its;
    }
    return 0;
}

/// The pad's press has played another instance.
bool PadMatcher::State::elsewhere(int pad, int instance) const { return pads[pad].noted && pads[pad].instance != instance; }

/// Without two pressures yet, a pad cannot be ruled out.
bool PadMatcher::State::clearlyOff(int pad, int velocity) const
{
    for (const int value : {presses.pressValue(pad), int{pads[pad].value}, int{pads[pad].valueBefore}})
        if (value == 0 || presses.fits(value, velocity))
            return false;
    return true;
}

/// The held pad that matches the note's velocity, if all others are clearly off.
int PadMatcher::State::onlyMatch(const HostNote &note) const
{
    int only = kNoPad;
    for (int p = 0; p < kPads; ++p) {
        if (!pads[p].held || elsewhere(p, note.instance) || clearlyOff(p, note.velocity))
            continue;
        bool match = false;
        for (const int value : {presses.pressValue(p), int{pads[p].value}, int{pads[p].valueBefore}})
            match |= value != 0 && presses.matches(value, note.velocity);
        if (!match || only != kNoPad)
            return kNoPad;
        only = p;
    }
    return only;
}

/// Rule 2b. Keeps the match for the next time.
int PadMatcher::State::repeatedMatch(const HostNote &note)
{
    const int pad = onlyMatch(note);
    if (pad == kNoPad)
        return kNoPad;
    const auto known = std::find_if(matches.begin(), matches.end(),
                                    [&](const Match &m) { return m.instance == note.instance && m.pitch == note.pitch; });
    if (known == matches.end())
        matches.push_back({note.instance, note.pitch, pad, false});
    else if (known->pad != pad)
        *known = {note.instance, note.pitch, pad, false};
    else {
        known->repeated = true;
        return pad;
    }
    return kNoPad;
}

/// Rule 3. True if the note now belongs to a pad.
bool PadMatcher::State::pairUnknown(const HostNote &note)
{
    std::vector<int> unknown;
    for (int p = 0; p < kPads; ++p) {
        const Pad &pad = pads[p];
        if (pad.held && !elsewhere(p, note.instance) && !(pad.remembers(note.instance) && pad.sounded))
            unknown.push_back(p);
    }
    const std::pair<int, uint8_t> seen{note.instance, note.pitch};
    if (!contains(unmatched, seen)) {
        unmatched.push_back(seen);
        return false;
    }
    std::vector<uint8_t> pitches;
    for (const auto &[instance, pitch] : unmatched)
        if (instance == note.instance)
            pitches.push_back(pitch);
    if (pitches.size() != unknown.size())
        return false;
    std::sort(pitches.begin(), pitches.end());
    std::sort(unknown.begin(), unknown.end(), lower);
    for (size_t i = 0; i < unknown.size(); ++i)
        for (const Match &m : matches)
            if (m.repeated && m.instance == note.instance && m.pitch == pitches[i] && m.pad != unknown[i])
                return false;
    for (size_t i = 0; i < unknown.size(); ++i)
        pads[unknown[i]].remember(note.instance, pitches[i]);
    std::erase_if(unmatched, [&](const auto &u) { return u.first == note.instance; });
    return true;
}

void PadMatcher::State::end(const HostNote &note)
{
    const auto same = [&](const Sounding &s) { return s.instance == note.instance && s.pitch == note.pitch; };
    const auto held = [&](const Sounding &s) {
        for (int p = 0; p < kPads; ++p)
            if (s.pads & bit(p) && pads[p].held)
                return true;
        return false;
    };
    auto it = std::find_if(sounding.begin(), sounding.end(), [&](const Sounding &s) { return same(s) && !held(s); });
    if (it == sounding.end())
        it = std::find_if(sounding.begin(), sounding.end(), same);
    if (it != sounding.end())
        sounding.erase(it);
}

} // namespace touchingpads
