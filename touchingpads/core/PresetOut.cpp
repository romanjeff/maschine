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

int PresetOut::bankValue() const { return preset_ ? bankAt(preset_->bankKind, bank_) : -1; }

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
    if (moved || (there && !there_))
        placeNs_ = now;
    place_ = place;
    there_ = there;
    if (moved) {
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
            knob.unsent = place_.known();
        }
        if (at.loaded)
            knob.unsent = false;
    }

    const auto stepAt = [&](Param id) { return stepOf(positions[id].value, specOf(id).steps); };
    const int bankBefore = bankValue(), programBefore = program_;
    const bool sendBefore = programSend_;
    bank_ = stepAt(kBank);
    program_ = stepAt(kProgram);
    programSend_ = stepAt(kProgramSend) == 1;
    // A preset moves Program send through the host, which hands the value back later: while presets are scrolled, an
    // old Yes can arrive after a newer No. So shortly after a change of preset, a Yes is not taken for a hand's.
    const bool switchedOn = programSend_ && !sendBefore && !positions[kProgramSend].loaded && now - presetNs_ >= kPresetNs;
    if ((bankValue() != bankBefore && !positions[kBank].loaded) || (program_ != programBefore && !positions[kProgram].loaded)
        || switchedOn) {
        programUnsent_ = place_.known();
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

bool PresetOut::sendSetup(int64_t now, const Send &send)
{
    if (!preset_ || setupDone_ || !place_.known() || !there_ || now < settledNs_ || now < placeNs_ + kPlaceNs || now < retryNs_)
        return false;
    donePreset_.reset();  // from the first message on, the synth is no longer as the last preset left it
    for (; setupNext_ < preset_->setup.size(); ++setupNext_) {
        const auto &[cc, value] = preset_->setup[setupNext_];
        if (!trySend({place_.port, static_cast<uint8_t>(0xB0 | place_.channel), cc, value}, now, send))
            return false;
    }
    setupDone_ = true;
    donePreset_ = preset_;
    donePlace_ = place_;
    return true;
}

bool PresetOut::sendProgram(int64_t now, const Send &send)
{
    if (!programUnsent_ || !setupDone_ || now < programNs_ || now < retryNs_)
        return false;
    if (const int bank = bankValue(); bank >= 0) {
        const int value = preset_->bankKind == kBankSpread8 ? bank * 16 + 8 : bank;
        if (!trySend({place_.port, static_cast<uint8_t>(0xB0 | place_.channel), 0, static_cast<uint8_t>(value)}, now, send))
            return false;
    }
    if (!trySend({place_.port, static_cast<uint8_t>(0xC0 | place_.channel), static_cast<uint8_t>(program_), 0}, now, send))
        return false;
    programUnsent_ = false;
    return true;
}

void PresetOut::sendKnobs(int64_t now, const Send &send)
{
    if (!setupDone_ || now < retryNs_)
        return;
    std::vector<MidiMsg> messages;
    for (size_t i = 0; i < knobs_.size(); ++i) {
        KnobState &knob = knobs_[i];
        if (!knob.unsent || now < knob.nextNs)
            continue;
        messages.clear();
        knobMessages(preset_->knobs[i], knob.position, place_, messages);
        for (const MidiMsg &message : messages)
            if (!trySend(message, now, send))
                return;
        knob.unsent = false;
        knob.nextNs = now + kKnobNs;
    }
}

} // namespace touchingpads
