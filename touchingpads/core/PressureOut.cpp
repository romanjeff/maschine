#include "core/PressureOut.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace touchingpads {

namespace {

constexpr int64_t kTickNs = 2'000'000;
constexpr int64_t kLongestRetryNs = 1'000'000'000;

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
    } else if (w.value == v.askedValue)
        v.smoothingMs = std::min(v.smoothingMs, w.smoothingMs);
    v.oldestNote = v.asked ? std::min(v.oldestNote, w.note) : w.note;
    v.newestNote = v.asked ? std::max(v.newestNote, w.note) : w.note;
    v.asked = true;
}

/// Works out what should be out now.
void PressureOut::move(Value &v, int64_t now) const
{
    // Channel pressure is not one note's: it goes on from note to note, unless there is none for a moment.
    const bool otherNote = isPoly(v.status) && v.oldestNote > v.lastNote;
    if (!v.asked || otherNote) {
        v.sent.zeroFirst = v.sent.value != 0;
        v.from = v.at = v.goal = v.newest = 0;  // also if nothing of the glide has been sent yet
    }
    if (v.asked)
        v.lastNote = v.newestNote;
    if (!v.asked || v.sent.zeroFirst)
        return;
    if (v.askedValue != v.goal) {
        // From where the glide is now, not from the value that is out: if that waits for its turn, every change
        // would set the glide back, and the notes of one pad would drift apart.
        v.from = v.at;
        v.start = std::max(now_, now - kTickNs);  // the change came since the last update
        v.goal = v.askedValue;
    }
    const double part = static_cast<double>(now - v.start) / (v.smoothingMs * 1e6);
    v.at = v.smoothingMs <= 0 || part >= 1.0 ? v.goal : v.from + (v.goal - v.from) * std::max(0.0, part);
    v.newest = static_cast<int>(std::lround(v.at));
}

size_t PressureOut::update(int64_t now, const std::vector<Wanted> &wanted, std::vector<MidiMsg> &out)
{
    // Only here, not once the 0 is in out: sending it may have failed.
    std::erase_if(values_, [](const auto &entry) {
        const Value &v = entry.second;
        return !v.asked && v.sent.value == 0;
    });
    for (auto &[key, v] : values_)
        v.asked = false;
    for (auto &[number, port] : ports_) {
        if (port.tried && !port.failed)
            port.waitNs = kFirstRetryNs;
        port.tried = port.failed = false;
    }
    for (const Wanted &w : wanted)
        ask(w);

    std::vector<Value *> due;
    for (auto &[key, v] : values_) {
        move(v, now);
        if (v.newest != v.sent.value)
            due.push_back(&v);
    }
    // First the zeros of ended notes, then in turns: whose last message is the oldest. That keeps the notes of
    // one pad together better than asking who has waited longest for this one.
    std::sort(due.begin(), due.end(), [](const Value *a, const Value *b) {
        return std::pair(!a->sent.zeroFirst, a->sent.ns) < std::pair(!b->sent.zeroFirst, b->sent.ns);
    });
    size_t zeros = 0;
    for (Value *v : due) {
        Port &port = ports_[v->port];
        port.credit = std::min(kBurst * kCost, port.credit + std::max<int64_t>(0, now - port.ns));
        port.ns = now;
        if (now < port.retryNs || port.credit < kCost)
            continue;
        port.credit -= kCost;
        port.tried = true;
        const auto value = static_cast<uint8_t>(v->newest);
        out.push_back(isChannel(v->status) ? MidiMsg{v->port, v->status, value, 0}
                                           : MidiMsg{v->port, v->status, v->number, value});
        zeros += v->sent.zeroFirst;
        v->before = v->sent;
        v->sent = {v->newest, false, now};
    }
    now_ = now;
    return zeros;
}

void PressureOut::sendFailed(const MidiMsg &m, int64_t now)
{
    Port &port = ports_[m.port];
    if (!port.failed) {  // several messages of one update are one failure
        port.failed = true;
        port.retryNs = now + port.waitNs;
        port.waitNs = std::min(2 * port.waitNs, kLongestRetryNs);
    }
    if (const auto it = values_.find(keyOf(m.port, m.status, isChannel(m.status) ? 0 : m.d1)); it != values_.end())
        it->second.sent = it->second.before;
}

void PressureOut::retryNow()
{
    for (auto &[number, port] : ports_) {
        port.retryNs = INT64_MIN;
        port.waitNs = kFirstRetryNs;  // something changed: the doubling starts again
    }
}

std::vector<int> PressureOut::raisedPorts() const
{
    std::vector<int> result;
    for (const auto &[key, v] : values_)  // in the order of ports
        if (v.sent.value != 0 && (result.empty() || result.back() != v.port))
            result.push_back(v.port);
    return result;
}

} // namespace touchingpads
