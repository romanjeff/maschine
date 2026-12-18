#include "core/Engine.h"

#include <algorithm>

namespace touchingpads {

void Engine::add(int instance) { instances_.try_emplace(instance, instance); }

void Engine::set(int instance, const Settings &settings)
{
    if (const auto it = instances_.find(instance); it != instances_.end())
        it->second.set(settings);
}

void Engine::setPlaying(int instance, bool playing)
{
    if (const auto it = instances_.find(instance); it != instances_.end())
        it->second.setPlaying(playing);
}

void Engine::restore(int instance, Destination destination)
{
    if (instances_.count(instance))
        learner_.restore(instance, destination);
}

void Engine::onHostNote(const HostNote &note)
{
    const auto it = instances_.find(note.instance);
    if (it == instances_.end())
        return;
    matcher_.onNote(note);
    learner_.onHostNote(note);
    it->second.onHostNote(note);
}

void Engine::onOutNote(const OutNote &note)
{
    learner_.onOutNote(note);
    if (note.on) {
        if (started_.size() >= kMaxStarted)
            started_.erase(started_.begin());
        started_.push_back({note});
        return;
    }
    // Which note does it end? Best one whose end the host has told already; two Sounds may play the same note.
    for (const bool hostEnded : {true, false})
        for (auto &[number, instance] : instances_)
            if (instance.onOutNoteOff(note, hostEnded))
                return;
    const auto it = std::find_if(started_.begin(), started_.end(), [&](const Started &s) {
        return !s.ended && s.note.port == note.port && s.note.channel == note.channel && s.note.pitch == note.pitch;
    });
    if (it != started_.end()) {
        it->ended = true;
        it->endNs = note.ns;
    }
}

void Engine::onHostPressure(int instance, int pitch, int value)
{
    if (const auto it = instances_.find(instance); it != instances_.end())
        it->second.onHostPressure(pitch, value);
}

size_t Engine::tick(int64_t now, std::vector<MidiMsg> &out)
{
    now_ = now;
    std::vector<Wanted> wanted;
    for (auto &[number, instance] : instances_) {
        const Destination destination = learner_.destination(number);
        instance.findStarted(destination, learner_.transpose(number), started_, lastNote_);
        instance.ask(matcher_, destination, wanted);
        instance.forgetEnded(now);
    }
    // One that still sounds is kept: its instance's destination may only become clear later.
    std::erase_if(started_, [now](const Started &s) { return s.ended && now - s.endNs > PressureEngine::kPairNs; });
    return out_.update(now, wanted, out);
}

void Engine::remove(int instance, std::vector<MidiMsg> &out)
{
    if (instances_.erase(instance) == 0)
        return;
    learner_.remove(instance);
    matcher_.remove(instance);
    tick(now_, out);
}

} // namespace touchingpads
