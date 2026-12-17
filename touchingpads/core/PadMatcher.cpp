#include "core/PadMatcher.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace touchingpads {

namespace {

constexpr double kTie = 1;            // expected velocities this close are as good as equal
constexpr size_t kMaxRecent = 1024;   // far more than anyone plays in kLateNs
constexpr size_t kMaxSounding = 256;  // only reached if note-offs get lost

/// From the bottom row up, as Keyboard mode lays out rising notes.
int orderOf(int pad) { return (3 - pad / 4) * 4 + pad % 4; }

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
    const bool late = place != recent_.end();
    recent_.insert(place, event);
    const auto applyTo = [](State &state) { return [&state](const auto &e) { state.apply(e); }; };
    if (late) {
        now_ = settled_;
        for (const Event &e : recent_)
            std::visit(applyTo(now_), e);
    } else
        std::visit(applyTo(now_), event);
    while (recent_.size() > kMaxRecent || nsOf(recent_.front()) < nsOf(recent_.back()) - kLateNs) {
        std::visit(applyTo(settled_), recent_.front());
        recent_.pop_front();
    }
}

void PadMatcher::remove(int instance)
{
    std::erase_if(recent_, [&](const Event &e) {
        const auto *note = std::get_if<HostNote>(&e);
        return note && note->instance == instance;
    });
    settled_.forget(instance);
    now_ = settled_;
    for (const Event &e : recent_)
        std::visit([&](const auto &x) { now_.apply(x); }, e);
}

int PadMatcher::padFor(int instance, int pitch) const
{
    uint16_t pads = 0;
    bool hardest = false;
    for (const Sounding &s : now_.sounding)
        if (s.instance == instance && s.pitch == pitch) {
            pads |= s.pads;
            hardest |= s.hardest;
        }
    int best = kNoPad;
    for (int p = 0; p < kPads; ++p)
        if (pads & bit(p)
            && (best == kNoPad
                || std::pair(now_.pads[p].held, now_.pads[p].value) > std::pair(now_.pads[best].held, now_.pads[best].value)))
            best = p;
    return best == kNoPad && hardest && owns(instance) ? kHardest : best;
}

int PadMatcher::hardestHeld() const
{
    int best = kNoPad;
    for (int p = 0; p < kPads; ++p)
        if (now_.pads[p].held && (best == kNoPad || now_.pads[p].value > now_.pads[best].value))
            best = p;
    return best;
}

// ----------------------------------------------------------------------- one event after the other

void PadMatcher::State::apply(const PadEvent &event)
{
    Pad &pad = pads[event.pad];
    switch (event.type) {
    case 0:
    case 1:
        pad.held = true;
        pad.pressNs = event.ns;
        pad.pressValue = event.value;
        pad.noted = false;
        unmatched.clear();
        for (Sounding &s : sounding)  // what still sounds from the press before does not follow this one
            s.pads &= static_cast<uint16_t>(~bit(event.pad));
        break;
    case 2:
    case 3:
        pad.held = false;
        pad.value = 0;
        unmatched.clear();
        if (!anyHeld())
            owners.clear();
        break;
    case 4:
        pad.value = event.value;
        break;
    default:
        break;
    }
}

void PadMatcher::State::apply(const HostNote &note)
{
    if (!note.on) {
        end(note);
        return;
    }
    const uint16_t its = padsFor(note);
    if (sounding.size() >= kMaxSounding)
        sounding.erase(sounding.begin());
    sounding.push_back({note.instance, note.pitch, its, !its && !note.playing && owns(note.instance)});
}

void PadMatcher::State::forget(int instance)
{
    std::erase(owners, instance);
    std::erase_if(sounding, [&](const Sounding &s) { return s.instance == instance; });
    std::erase_if(unmatched, [&](const auto &u) { return u.first == instance; });
    for (Pad &p : pads)
        if (p.instance == instance) {
            p.instance = -1;
            p.pitches.reset();
        }
}

bool PadMatcher::State::owns(int instance) const
{
    return std::find(owners.begin(), owners.end(), instance) != owners.end();
}

bool PadMatcher::State::anyHeld() const
{
    return std::any_of(pads.begin(), pads.end(), [](const Pad &p) { return p.held; });
}

/// The pads a new note follows. Several only if they all remember it.
uint16_t PadMatcher::State::padsFor(const HostNote &note)
{
    if (const int pad = pressFor(note); pad != kNoPad) {
        play(pad, note);
        return bit(pad);
    }
    if (!owns(note.instance))
        return 0;
    uint16_t its = rememberedBy(note);
    if (!its && pairUnknown(note))
        its = rememberedBy(note);
    return its;
}

/// The pad whose press just now made this note. Notes of one block and one velocity belong together.
int PadMatcher::State::pressFor(const HostNote &note)
{
    std::array<int, kPads> candidates{};
    int count = 0;
    for (int p = 0; p < kPads; ++p) {
        const Pad &pad = pads[p];
        if (pad.noted && pad.noteNs == note.ns && pad.velocity == note.velocity && pad.instance == note.instance)
            return p;
        if (!pad.noted && note.ns >= pad.pressNs && note.ns - pad.pressNs <= kPressWindowNs)
            candidates[count++] = p;
    }
    if (count == 0)
        return kNoPad;
    const auto distance = [&](int p) { return std::abs(velocities.expected(pads[p].pressValue) - note.velocity); };
    double nearest = distance(candidates[0]);
    for (int i = 1; i < count; ++i)
        nearest = std::min(nearest, distance(candidates[i]));
    int best = kNoPad;
    for (int i = 0; i < count; ++i) {
        const int p = candidates[i];
        if ((!velocities.trusted() || distance(p) <= nearest + kTie) && (best == kNoPad || pads[p].pressNs < pads[best].pressNs))
            best = p;
    }
    if (count == 1)
        velocities.learn(pads[best].pressValue, note.velocity);
    return best;
}

/// The pad's press made this note.
void PadMatcher::State::play(int number, const HostNote &note)
{
    Pad &pad = pads[number];
    if (!pad.noted) {  // the first one of the block
        if (pad.remembers(note.instance) && pad.root != note.pitch) {
            // Keyboard mode has changed. Whole octaves move every pad; another root or scale, nobody knows.
            const int shift = note.pitch - pad.root;
            for (Pad &other : pads)
                if (&other != &pad && other.remembers(note.instance)) {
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
        pad.noteNs = note.ns;
        pad.velocity = note.velocity;
        pad.instance = note.instance;
        pad.root = note.pitch;
        pad.pitches.reset();
    }
    pad.pitches.set(note.pitch);
    if (anyHeld() && !owns(note.instance))
        owners.push_back(note.instance);
}

/// Held pads that remember the pitch, or else the pitch some octaves lower: an arp also plays those above.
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

/// Pads that join a running arp get no note near their press. Once its cycle has shown as many new pitches
/// as there are such pads, they belong together in rising order. True if that happened now.
bool PadMatcher::State::pairUnknown(const HostNote &note)
{
    std::vector<int> unknown;
    for (int p = 0; p < kPads; ++p) {
        const Pad &pad = pads[p];
        const bool elsewhere = pad.noted && pad.instance != note.instance;  // its press played another instance
        if (pad.held && !elsewhere && !pad.remembers(note.instance))
            unknown.push_back(p);
    }
    const std::pair<int, uint8_t> seen{note.instance, note.pitch};
    if (std::find(unmatched.begin(), unmatched.end(), seen) == unmatched.end()) {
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
    std::sort(unknown.begin(), unknown.end(), [](int a, int b) { return orderOf(a) < orderOf(b); });
    for (size_t i = 0; i < unknown.size(); ++i) {
        Pad &pad = pads[unknown[i]];
        pad.instance = note.instance;
        pad.root = pitches[i];
        pad.pitches.reset();
        pad.pitches.set(pitches[i]);
    }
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
