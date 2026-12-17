#include "core/DestinationLearner.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <set>

namespace touchingpads {

namespace {
constexpr size_t kMaxOpen = 32;  // bounds the work per note, however dense the notes are

bool samePlace(const OutNote &a, const OutNote &b) { return a.port == b.port && a.channel == b.channel; }
} // namespace

void DestinationLearner::onHostNote(const HostNote &note)
{
    advance(note.ns);
    if (hosts_.size() >= kMaxOpen)
        hosts_.erase(hosts_.begin());
    hosts_.push_back({note, nextId_++, false, false});
    resolve();
}

void DestinationLearner::onOutNote(const OutNote &note)
{
    advance(note.ns);
    if (outs_.size() >= kMaxOpen)
        settleOldest();
    Out out;
    out.note = note;
    outs_.push_back(out);
    resolve();
}

Destination DestinationLearner::destination(int instance) const
{
    const auto i = current_.find(instance);
    return i == current_.end() ? Destination{} : i->second.destination;
}

int DestinationLearner::transpose(int instance) const
{
    const auto i = current_.find(instance);
    return i == current_.end() ? 0 : i->second.transpose;
}

int64_t DestinationLearner::delayNs(int instance) const
{
    const auto i = current_.find(instance);
    return i == current_.end() ? 0 : i->second.delayNs;
}

void DestinationLearner::restore(int instance, Destination destination)
{
    settleAll();
    State state;
    state.destination = destination;
    settled_[instance] = current_[instance] = state;
}

void DestinationLearner::remove(int instance)
{
    settleAll();
    settled_.erase(instance);
    current_.erase(instance);
}

/// Makes the matches final whose window has passed, and forgets notes nothing can match any more.
void DestinationLearner::advance(int64_t ns)
{
    now_ = std::max(now_, ns);
    while (!outs_.empty() && now_ - outs_.front().note.ns > kWindowNs)
        settleOldest();
    // An open out note may itself be one window old, and its host note one window older than that.
    std::erase_if(hosts_, [this](const Host &h) { return now_ - h.note.ns > 2 * kWindowNs; });
}

void DestinationLearner::settleOldest()
{
    const Out &out = outs_.front();
    if (out.instance >= 0) {
        settled_[out.instance] = out.after;
        for (Host &h : hosts_)
            if (h.id == out.host)
                h.used = true;
    }
    outs_.erase(outs_.begin());
}

void DestinationLearner::settleAll()
{
    while (!outs_.empty())
        settleOldest();
    hosts_.clear();
}

bool DestinationLearner::same(const Host &host, const Out &out)
{
    return !host.taken && host.note.on == out.note.on && host.note.velocity == out.note.velocity
           && std::llabs(out.note.ns - host.note.ns) <= kWindowNs;
}

bool DestinationLearner::fits(const Host &host, const Out &out) const
{
    return out.note.pitch - host.note.pitch == transpose(host.note.instance);
}

void DestinationLearner::assign(Out &out, Host &host)
{
    host.taken = true;
    out.instance = host.note.instance;
    out.host = host.id;
    out.after.destination = {out.note.port, out.note.channel};
    out.after.transpose = out.note.pitch - host.note.pitch;
    out.after.delayNs = out.note.ns - host.note.ns;
    out.after.matched = true;
    current_[out.instance] = out.after;
}

/// Works out all open matches again, so that the result does not depend on the order of arrival.
void DestinationLearner::resolve()
{
    current_ = settled_;
    for (Host &h : hosts_)
        h.taken = h.used;
    // Notes that go where they went before come first: they take no part in anything unclear.
    for (Out &o : outs_) {
        o.instance = -1;
        const auto host = std::find_if(hosts_.begin(), hosts_.end(), [&](const Host &h) {
            const Destination d = destination(h.note.instance);
            return same(h, o) && fits(h, o) && d.port == o.note.port && d.channel == o.note.channel;
        });
        o.exact = host != hosts_.end();
        if (o.exact)
            assign(o, *host);
    }
    for (Out &o : outs_)
        if (!o.exact)
            resolveUnclear(o);
}

void DestinationLearner::resolveUnclear(Out &out)
{
    std::set<int> instances, fitting;
    for (const Host &h : hosts_)
        if (same(h, out)) {
            instances.insert(h.note.instance);
            if (fits(h, out))
                fitting.insert(h.note.instance);
        }
    if (instances.empty())
        return;
    // A transpose that was never learned can make a match doubtful, but cannot decide one.
    const bool decided = fitting.size() == 1 && current_[*fitting.begin()].matched;
    if (instances.size() > 1 && !decided)
        return;
    const int instance = decided ? *fitting.begin() : *instances.begin();

    Host *first = nullptr, *fit = nullptr;
    for (Host &h : hosts_) {
        if (h.note.instance != instance || !same(h, out))
            continue;
        if (!first)
            first = &h;
        if (!fit && fits(h, out))
            fit = &h;
    }
    // The same host note may also explain a note to another place, such as a Sound without this plug-in.
    for (const Out &other : outs_) {
        if (other.exact || samePlace(other.note, out.note))
            continue;
        for (const Host &h : hosts_)
            if (h.note.instance == instance && same(h, other) && !(decided && !fits(h, other)))
                return;
    }
    assign(out, fit ? *fit : *first);
}

} // namespace touchingpads
