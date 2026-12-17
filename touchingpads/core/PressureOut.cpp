#include "core/PressureOut.h"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace touchingpads {

namespace {

constexpr int64_t kTickNs = 2'000'000;

bool isPoly(uint8_t status) { return (status & 0xF0) == 0xA0; }
bool isChannel(uint8_t status) { return (status & 0xF0) == 0xD0; }

} // namespace

uint64_t PressureOut::keyOf(int port, uint8_t status, uint8_t number)
{
    return static_cast<uint64_t>(port) << 16 | static_cast<uint64_t>(status) << 8 | number;
}

void PressureOut::ask(const Wanted &w)
{
    const uint64_t key = keyOf(w.port, w.status, w.number);
    auto it = values_.find(key);
    if (it == values_.end()) {
        if (w.value == 0)
            return;
        it = values_.emplace(key, Value{}).first;
        it->second.port = w.port;
        it->second.status = w.status;
        it->second.number = w.number;
    }
    Value &v = it->second;
    if (!v.asked || w.value > v.askedValue) {
        v.askedValue = w.value;
        v.smoothingMs = w.smoothingMs;
    }
    v.oldestNote = v.asked ? std::min(v.oldestNote, w.note) : w.note;
    v.newestNote = v.asked ? std::max(v.newestNote, w.note) : w.note;
    v.asked = true;
}

/// Works out what should be out now.
void PressureOut::move(Value &v, int64_t now) const
{
    // Channel pressure is not one note's: it goes on from note to note, unless there is none for a moment.
    const bool otherNote = isPoly(v.status) && v.oldestNote > v.lastNote;
    if (v.sent.value != 0 && (!v.asked || otherNote))
        v.sent.zeroFirst = true;
    if (v.asked)
        v.lastNote = v.newestNote;
    if (!v.asked || v.sent.zeroFirst) {
        v.from = v.at = v.goal = v.newest = 0;
        return;
    }
    if (v.askedValue != v.goal) {
        // From the value that is out. Its fraction is kept, or steps that come quickly would never add up.
        v.from = std::lround(v.at) == v.sent.value ? v.at : v.sent.value;
        v.start = std::max(now_, now - kTickNs);  // the change came since the last update
        v.goal = v.askedValue;
    }
    const double part = static_cast<double>(now - v.start) / (v.smoothingMs * 1e6);
    v.at = v.smoothingMs <= 0 || part >= 1.0 ? v.goal : v.from + (v.goal - v.from) * std::max(0.0, part);
    v.newest = static_cast<int>(std::lround(v.at));
}

void PressureOut::update(int64_t now, const std::vector<Wanted> &wanted, std::vector<MidiMsg> &out)
{
    // Only here, not once the 0 is in out: sending it may have failed.
    std::erase_if(values_, [](const auto &entry) {
        const Value &v = entry.second;
        return !v.asked && v.sent.value == 0 && v.sent.due == kNotDue;
    });
    for (auto &[key, v] : values_)
        v.asked = false;
    for (const Wanted &w : wanted)
        ask(w);

    std::vector<Value *> due;
    for (auto &[key, v] : values_) {
        move(v, now);
        if (v.newest == v.sent.value)
            v.sent.due = kNotDue;
        else {
            v.sent.due = std::min(v.sent.due, now);
            due.push_back(&v);
        }
    }
    // At equal times the zeros of ended notes come first: before the new value after a change of place or mode.
    std::sort(due.begin(), due.end(), [](const Value *a, const Value *b) {
        return std::tuple(a->sent.due, !a->sent.zeroFirst, a->start) < std::tuple(b->sent.due, !b->sent.zeroFirst, b->start);
    });
    for (Value *v : due) {
        Port &port = ports_[v->port];
        port.credit = std::min(kBurst * kCost, port.credit + std::max<int64_t>(0, now - port.ns));
        port.ns = now;
        if (now < port.retryNs || port.credit < kCost)
            continue;
        port.credit -= kCost;
        const auto value = static_cast<uint8_t>(v->newest);
        out.push_back(isChannel(v->status) ? MidiMsg{v->port, v->status, value, 0}
                                           : MidiMsg{v->port, v->status, v->number, value});
        v->before = v->sent;
        v->sent = {v->newest, false, kNotDue};
    }
    now_ = now;
}

void PressureOut::sendFailed(const MidiMsg &m, int64_t retryNs)
{
    ports_[m.port].retryNs = retryNs;
    if (const auto it = values_.find(keyOf(m.port, m.status, isChannel(m.status) ? 0 : m.d1)); it != values_.end())
        it->second.sent = it->second.before;
}

void PressureOut::retryNow()
{
    for (auto &[number, port] : ports_)
        port.retryNs = INT64_MIN;
}

bool PressureOut::pending() const
{
    return std::any_of(values_.begin(), values_.end(), [this](const auto &entry) {
        const auto port = ports_.find(entry.second.port);
        return entry.second.sent.due != kNotDue && (port == ports_.end() || now_ >= port->second.retryNs);
    });
}

} // namespace touchingpads
