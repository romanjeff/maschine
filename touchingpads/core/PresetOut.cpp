#include "core/PresetOut.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace touchingpads {

/// The value that a knob sends where it stands.
int PresetOut::valueOf(size_t knob) const
{
    return preset_ && knob < preset_->knobs.size() ? knobValue(preset_->knobs[knob], knobs_[knob].position) : -1;
}

int PresetOut::bankValue() const { return preset_ ? bankAt(*preset_, bank_) : -1; }

/// Past the preset's last program the knob stays on it: the Artemis ignores 64 and above.
int PresetOut::programValue() const { return preset_ ? programAt(*preset_, program_) : program_; }

/// What was turned for another synth or preset, and has not gone out, never will.
void PresetOut::forgetTurns()
{
    for (KnobState &knob : knobs_)
        knob.unsent = false;
    programUnsent_ = false;
}

void PresetOut::checkSetup()
{
    setupNext_ = 0;
    setupDone_ = preset_ && donePreset_ && place_ == donePlace_ && preset_->text == donePreset_->text;
}

void PresetOut::setPreset(PresetPtr preset, bool turned, int64_t now)
{
    preset_ = std::move(preset);
    presetNs_ = now;
    settledNs_ = turned ? now + kPresetNs : now;
    forgetTurns();
    for (size_t i = 0; i < knobs_.size(); ++i)  // the positions mean other values now, but nobody has turned anything
        knobs_[i].value = valueOf(i);
    checkSetup();
}

void PresetOut::setPlace(Destination place, bool there, int64_t now)
{
    const bool moved = place != place_;
    const bool wentAway = !moved && there_ && !there;
    if (moved || (there && !there_))
        placeNs_ = now;
    place_ = place;
    there_ = there;
    if (wentAway)
        donePreset_.reset();
    if (moved || wentAway) {
        retryNs_ = 0;
        forgetTurns();
        checkSetup();
    }
}

void PresetOut::read(const Positions &positions, int64_t now)
{
    for (size_t i = 0; i < knobs_.size(); ++i) {
        KnobState &knob = knobs_[i];
        const KnobPosition &at = positions[kFirstCc + i];
        knob.position = at.value;
        if (const int value = valueOf(i); value != knob.value) {
            knob.value = value;
            knob.unsent = there_;
        }
        if (at.loaded)
            knob.unsent = false;
    }

    const auto stepAt = [&](Param id) { return stepOf(positions[id].value, specOf(id).steps); };
    const int bankBefore = bankValue(), programBefore = programValue();
    const bool sendBefore = programSend_;
    bank_ = stepAt(kBank);
    program_ = stepAt(kProgram);
    programSend_ = stepAt(kProgramSend) == 1;
    // A preset moves Program send through the host, which hands the value back later: while presets are scrolled, an
    // old Yes can arrive after a newer No. So shortly after a change of preset, a Yes is not taken for a hand's.
    const bool switchedOn = programSend_ && !sendBefore && !positions[kProgramSend].loaded && now - presetNs_ >= kPresetNs;
    if ((bankValue() != bankBefore && !positions[kBank].loaded) || (programValue() != programBefore && !positions[kProgram].loaded)
        || switchedOn) {
        programUnsent_ = there_;
        programNs_ = now + kProgramNs;
    }
    if (!programSend_)
        programUnsent_ = false;
}

bool PresetOut::trySend(const MidiMsg &message, int64_t now, const Send &send)
{
    if (send(message))
        return true;
    retryNs_ = now + kRetryNs;
    return false;
}

size_t PresetOut::sendSetup(int64_t now, PortLimit &limit, const Send &send)
{
    if (!preset_ || setupDone_ || !place_.known() || !there_ || now < settledNs_ || now < placeNs_ + kPlaceNs || now < retryNs_)
        return 0;
    donePreset_.reset();  // from the first message on, the synth is no longer as the last preset left it
    for (; setupNext_ < preset_->setup.size(); ++setupNext_) {
        if (!limit.take(place_.port, 1, now))
            return 0;
        const auto &[cc, value] = preset_->setup[setupNext_];
        if (!trySend({place_.port, static_cast<uint8_t>(0xB0 | place_.channel), cc, value}, now, send)) {
            setupNext_ = 0;  // who knows what became of the synth: all of them again
            return 0;
        }
    }
    setupDone_ = true;
    donePreset_ = preset_;
    donePlace_ = place_;
    return preset_->setup.size();
}

bool PresetOut::sendProgram(int64_t now, PortLimit &limit, const Send &send)
{
    if (!programUnsent_ || !setupDone_ || now < programNs_ || now < retryNs_)
        return false;
    const int bank = bankValue();
    const bool cc32 = bank >= 0 && preset_->bankKind == kBankCc32;
    if (!limit.take(place_.port, bank < 0 ? 1 : cc32 ? 3 : 2, now))
        return false;
    const uint8_t cc = static_cast<uint8_t>(0xB0 | place_.channel);
    // Direct: CC 0 = bank. CC 32: CC 0 = 0 and CC 32 = bank + 1; the Peak ignores CC 0 alone and counts A as 1.
    if (bank >= 0 && !trySend({place_.port, cc, 0, static_cast<uint8_t>(cc32 ? 0 : bank)}, now, send))
        return false;
    if (cc32 && !trySend({place_.port, cc, 32, static_cast<uint8_t>(bank + 1)}, now, send))
        return false;
    if (!trySend({place_.port, static_cast<uint8_t>(0xC0 | place_.channel), static_cast<uint8_t>(programValue()), 0}, now, send))
        return false;
    programUnsent_ = false;
    return true;
}

void PresetOut::sendKnobs(const std::vector<PresetOut *> &all, int64_t now, PortLimit &limit, const Send &send)
{
    struct Due {
        int64_t nextNs;
        PresetOut *out;
        size_t knob;
    };
    std::vector<Due> due;
    for (PresetOut *out : all)
        for (size_t i = 0; out->setupDone_ && i < out->knobs_.size(); ++i)
            if (const KnobState &knob = out->knobs_[i]; knob.unsent && now >= knob.nextNs)
                due.push_back({knob.nextNs, out, i});
    std::stable_sort(due.begin(), due.end(), [](const Due &a, const Due &b) { return a.nextNs < b.nextNs; });
    for (const Due &d : due)
        d.out->sendKnob(d.knob, now, limit, send);
}

void PresetOut::sendKnob(size_t i, int64_t now, PortLimit &limit, const Send &send)
{
    if (now < retryNs_)  // perhaps only since the knob before this one
        return;
    std::vector<MidiMsg> messages;  // a pair or an NRPN: never only a part of it
    knobMessages(preset_->knobs[i], knobs_[i].position, place_, messages);
    if (!limit.take(place_.port, static_cast<int>(messages.size()), now))
        return;
    for (const MidiMsg &message : messages)
        if (!trySend(message, now, send))
            return;
    knobs_[i].unsent = false;
    knobs_[i].nextNs = now + kKnobNs;
}

} // namespace touchingpads
