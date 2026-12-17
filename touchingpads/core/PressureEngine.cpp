#include "core/PressureEngine.h"

#include "core/Curve.h"
#include "core/DestinationLearner.h"
#include "core/PadMatcher.h"

#include <algorithm>
#include <cstdlib>

namespace touchingpads {

void PressureEngine::onHostNote(const HostNote &note)
{
    playing_ = note.playing;
    const auto itsPitch = [&](const Note &n) { return n.host.pitch == note.pitch; };
    if (note.on) {
        if (std::none_of(notes_.begin(), notes_.end(), [&](const Note &n) { return itsPitch(n) && !n.ended(); }))
            hostPressure_[note.pitch] = 0;
        if (notes_.size() >= kMaxNotes)
            notes_.erase(notes_.begin());
        Note added;
        added.host = note;
        notes_.push_back(added);
        return;
    }
    // The oldest, as in onOutNoteOff: if Maschine has ended it already, this is the same end, not another note's.
    const auto it = std::find_if(notes_.begin(), notes_.end(), [&](const Note &n) { return itsPitch(n) && !n.hostEnded; });
    if (it == notes_.end())
        return;
    it->hostEnded = true;
    it->endNs = note.ns;
}

void PressureEngine::onHostPressure(int pitch, int value)
{
    if (pitch >= 0 && pitch < 128)
        hostPressure_[static_cast<size_t>(pitch)] = static_cast<uint8_t>(std::clamp(value, 0, 127));
}

bool PressureEngine::onOutNoteOff(const OutNote &note, bool hostEnded)
{
    const auto it = std::find_if(notes_.begin(), notes_.end(), [&](const Note &n) {
        return n.at({note.port, note.channel}) && n.outPitch == note.pitch && !n.outEnded && n.hostEnded == hostEnded;
    });
    if (it == notes_.end())
        return false;
    it->outEnded = true;
    it->endNs = note.ns;
    return true;
}

void PressureEngine::findStarted(const Destination &destination, int transpose, std::vector<Started> &started, uint64_t &lastNote)
{
    if (!destination.known())
        return;
    for (Note &n : notes_) {
        if (n.at(destination))
            continue;
        const auto it = std::find_if(started.begin(), started.end(), [&](const Started &s) {
            return s.note.port == destination.port && s.note.channel == destination.channel
                   && s.note.pitch == n.host.pitch + transpose && s.note.velocity == n.host.velocity
                   && std::llabs(s.note.ns - n.host.ns) <= DestinationLearner::kWindowNs;
        });
        if (it == started.end())
            continue;
        n.place = destination;
        n.outPitch = it->note.pitch;
        n.number = ++lastNote;
        n.outEnded = it->ended;
        if (it->ended)
            n.endNs = it->endNs;
        started.erase(it);
    }
}

Wanted PressureEngine::pressureOf(const Note &note, const PadMatcher &matcher) const
{
    int pad = matcher.padFor(instance_, note.host.pitch);
    int smoothingMs = settings_.smoothingMs;
    if (pad == PadMatcher::kHardest) {
        pad = playing_ ? PadMatcher::kNoPad : matcher.hardestHeld();
        if (playing_)  // the note now counts as a pattern's: its pressure ends like that of an ended one
            smoothingMs = 0;
    }
    const int byPad = pad >= 0 && matcher.held(pad) ? applyCurve(settings_.curve, settings_.start, matcher.value(pad)) : 0;
    const uint8_t channel = note.place.channel;
    Wanted w{note.place.port, 0, 0, std::max(byPad, int{hostPressure_[note.host.pitch]}), smoothingMs, note.number};
    switch (settings_.mode) {
    case Mode::Poly:
        w.status = 0xA0 | channel;
        w.number = note.outPitch;
        break;
    case Mode::Channel:
        w.status = 0xD0 | channel;
        break;
    case Mode::Cc:
        w.status = 0xB0 | channel;
        w.number = static_cast<uint8_t>(settings_.cc);
        break;
    }
    return w;
}

void PressureEngine::ask(const PadMatcher &matcher, const Destination &destination, std::vector<Wanted> &wanted) const
{
    for (const Note &n : notes_)
        if (!n.ended() && n.at(destination))
            wanted.push_back(pressureOf(n, matcher));
}

void PressureEngine::forgetEnded(int64_t now)
{
    std::erase_if(notes_, [now](const Note &n) {
        return (n.hostEnded && n.outEnded) || (n.ended() && now - n.endNs > kPairNs);
    });
}

} // namespace touchingpads
