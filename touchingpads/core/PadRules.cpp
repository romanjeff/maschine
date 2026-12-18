#include "core/PadRules.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace touchingpads {

namespace {

constexpr size_t kMaxSounding = 256;  // only reached if note-offs get lost

uint16_t bit(int pad) { return static_cast<uint16_t>(1u << pad); }

} // namespace

void PadRules::apply(const PadEvent &event)
{
    presses.advance(event.ns);
    Pad &pad = pads[event.pad];
    switch (event.type) {
    case 0:
    case 1:
        presses.press(event);
        pad.held = true;
        pad.noted = pad.sounded = false;
        pad.arpNs = kNever;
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
        if (!held()) {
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

/// Those of one instance and velocity are matched together.
void PadRules::apply(const std::vector<HostNote> &block, std::vector<Decided> *decided)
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
        if (decided)
            decided->push_back({note, sounding.back().hardest ? kHardest : hardestOf(sounding.back().pads)});
    }
}

void PadRules::forget(int instance)
{
    std::erase(owners, instance);
    std::erase_if(sounding, [&](const Sounding &s) { return s.instance == instance; });
    std::erase_if(unmatched, [&](const Unmatched &u) { return u.instance == instance; });
    std::erase_if(matches, [&](const Match &m) { return m.instance == instance; });
    for (Pad &p : pads)
        if (p.instance == instance) {
            p.instance = -1;
            p.pitches.reset();
        }
}

bool PadRules::owns(int instance) const
{
    return std::find(owners.begin(), owners.end(), instance) != owners.end();
}

uint16_t PadRules::held() const
{
    uint16_t result = 0;
    for (int p = 0; p < kPads; ++p)
        if (pads[p].held)
            result |= bit(p);
    return result;
}

int PadRules::hardestOf(uint16_t some) const
{
    int best = kNoPad;
    for (int p = 0; p < kPads; ++p)
        if (some & bit(p)
            && (best == kNoPad || std::pair(pads[p].held, pads[p].value) > std::pair(pads[best].held, pads[best].value)))
            best = p;
    return best;
}

/// Rule 1, for the notes of one block, instance and velocity. One pad for each, or none at all.
std::vector<int> PadRules::matchPresses(const std::vector<uint8_t> &pitches, const HostNote &first)
{
    const std::vector<int> its = presses.match(pitches, first.velocity);
    for (size_t i = 0; i < its.size(); ++i)
        play(its[i], first.instance, pitches[i], i == 0 || its[i] != its[0]);  // all one pad, or all different
    if (!its.empty())
        return its;
    // Does the note speak against the velocity map? Not if it explains itself: a pitch of another held pad
    // (arp), or an instance that is not the one being played (pattern). An unexplained pitch of the instance
    // being played cannot be told apart.
    const int waiting = presses.onlyWaiting();
    if (waiting != -1 && !(rememberedBy(first) & ~bit(waiting)) && (owners.empty() || owns(first.instance)))
        presses.misfit(waiting, first.velocity);
    return its;
}

/// The pad's press made this note; first: of one or more.
void PadRules::play(int number, int instance, uint8_t pitch, bool first)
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
    if (held() && !owns(instance))
        owners.push_back(instance);
}

void PadRules::Pad::remember(int anInstance, uint8_t pitch)
{
    instance = anInstance;
    root = pitch;
    pitches.reset();
    pitches.set(pitch);
    sounded = true;
}

/// Rules 2 to 4.
PadRules::Sounding PadRules::follow(const HostNote &note)
{
    Sounding s{note.instance, note.pitch, 0, false};
    if (!owns(note.instance))
        return s;
    if (const uint16_t its = rememberedBy(note)) {
        bool allOff = true;
        for (int p = 0; p < kPads; ++p)
            if (its & bit(p) && !clearlyOff(p, note.velocity)) {
                pads[p].sounded = true;
                pads[p].arpNs = note.ns;
                allOff = false;
            }
        if (!allOff)
            s.pads = its;
        else if (const int pad = onlyMatch(note); pad != kNoPad && arpRuns(pad, note.ns))
            s.pads = bit(pad);
        return s;
    }
    const int matching = repeatedMatch(note);
    const bool paired = pairUnknown(note);  // in any case: it makes pads remember
    if (matching != kNoPad && arpRuns(matching, note.ns))
        s.pads = bit(matching);
    else if (paired)
        s.pads = rememberedBy(note);
    else
        s.hardest = !note.playing;
    return s;
}

uint16_t PadRules::rememberedBy(const HostNote &note) const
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
bool PadRules::elsewhere(int pad, int instance) const { return pads[pad].noted && pads[pad].instance != instance; }

/// Without two pressures yet, a pad cannot be ruled out.
bool PadRules::clearlyOff(int pad, int velocity) const
{
    for (const int value : {presses.pressValue(pad), int{pads[pad].value}, int{pads[pad].valueBefore}})
        if (value == 0 || presses.fits(value, velocity))
            return false;
    return true;
}

/// The held pad that matches the note, if all others are clearly off. Says nothing about an arp.
int PadRules::onlyMatch(const HostNote &note) const
{
    if (presses.allAlike())
        return kNoPad;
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

/// Rule 2b, but for the arp. Keeps the match for the next time.
int PadRules::repeatedMatch(const HostNote &note)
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
bool PadRules::pairUnknown(const HostNote &note)
{
    std::vector<int> unknown;
    for (int p = 0; p < kPads; ++p) {
        const Pad &pad = pads[p];
        if (pad.held && !elsewhere(p, note.instance) && !(pad.remembers(note.instance) && pad.sounded))
            unknown.push_back(p);
    }
    uint16_t off = 0;
    for (int p = 0; p < kPads; ++p)
        if (pads[p].held && clearlyOff(p, note.velocity))
            off |= bit(p);
    const auto seen = std::find_if(unmatched.begin(), unmatched.end(),
                                   [&](const Unmatched &u) { return u.instance == note.instance && u.pitch == note.pitch; });
    if (seen == unmatched.end()) {
        unmatched.push_back({note.instance, note.pitch, off});
        return false;
    }
    seen->off = off;
    std::vector<Unmatched> its;
    for (const Unmatched &u : unmatched)
        if (u.instance == note.instance)
            its.push_back(u);
    if (its.size() != unknown.size())
        return false;
    std::sort(its.begin(), its.end(), [](const Unmatched &a, const Unmatched &b) { return a.pitch < b.pitch; });
    std::sort(unknown.begin(), unknown.end(), lower);
    for (size_t i = 0; i < unknown.size(); ++i) {
        if (its[i].off & bit(unknown[i]))
            return false;
        for (const Match &m : matches)
            if (m.repeated && m.instance == note.instance && m.pitch == its[i].pitch && m.pad != unknown[i])
                return false;
    }
    for (size_t i = 0; i < unknown.size(); ++i)
        pads[unknown[i]].remember(note.instance, its[i].pitch);
    std::erase_if(unmatched, [&](const Unmatched &u) { return u.instance == note.instance; });
    return true;
}

void PadRules::end(const HostNote &note)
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
