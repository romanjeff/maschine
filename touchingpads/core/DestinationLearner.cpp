#include "core/DestinationLearner.h"

#include <algorithm>
#include <cstdlib>

namespace touchingpads {

namespace {
bool samePlace(const OutNote &a, const OutNote &b) { return a.port == b.port && a.channel == b.channel; }
} // namespace

void DestinationLearner::Places::add(const OutNote &note)
{
    if (!first)
        first = &note;
    else if (!samePlace(*first, note))
        several = true;
}

bool DestinationLearner::Places::otherThan(const OutNote &note) const
{
    return several || (first && !samePlace(*first, note));
}

void DestinationLearner::onHostNote(const HostNote &note)
{
    if (note.instance < 0 || !note.on)
        return;
    advance(note.ns);
    if (hosts_.size() >= kMaxOpen) {  // half at once, so that a flood does not cost a resolve per note
        const auto half = hosts_.begin() + kMaxOpen / 2;
        const int64_t until = half->note.ns;
        size_t count = 0;
        while (count < outs_.size() && outs_[count].note.ns <= until)
            ++count;
        settle(count);
        hosts_.erase(hosts_.begin(), half);
    }
    state(settled_, note.instance);
    hosts_.push_back({note, nextId_++, false, false});
    changed_ = true;
}

void DestinationLearner::onOutNote(const OutNote &note)
{
    if (!note.on)
        return;
    advance(note.ns);
    if (outs_.size() >= kMaxOpen)
        settle(kMaxOpen / 2);
    Out out;
    out.note = note;
    outs_.push_back(out);
    changed_ = true;
}

Destination DestinationLearner::destination(int instance) const { return current(instance).destination; }
int DestinationLearner::transpose(int instance) const { return current(instance).transpose; }
int64_t DestinationLearner::delayNs(int instance) const { return current(instance).delayNs; }

bool DestinationLearner::settled(int instance, int64_t now) const
{
    current(instance);  // brings the matches up to date
    return std::none_of(outs_.begin(), outs_.end(),
                        [&](const Out &o) { return o.instance == instance && now - o.note.ns <= kWindowNs; });
}

void DestinationLearner::restore(int instance, Destination destination)
{
    if (instance < 0)
        return;
    settleAll();
    State restored;
    restored.destination = destination;
    state(settled_, instance) = restored;
    resolve();
}

void DestinationLearner::remove(int instance)
{
    if (instance < 0)
        return;
    settleAll();
    state(settled_, instance) = State{};
    resolve();
}

DestinationLearner::State &DestinationLearner::state(std::vector<State> &states, int instance)
{
    const auto i = static_cast<size_t>(instance);
    if (i >= states.size())
        states.resize(i + 1);
    return states[i];
}

DestinationLearner::State DestinationLearner::current(int instance) const
{
    if (changed_)  // only the moment of the work is hidden here, not its result
        const_cast<DestinationLearner *>(this)->resolve();
    const auto i = static_cast<size_t>(instance);
    return instance >= 0 && i < current_.size() ? current_[i] : State{};
}

/// Makes the matches final whose window has passed, and forgets notes nothing can match any more.
void DestinationLearner::advance(int64_t ns)
{
    now_ = std::max(now_, ns);
    size_t count = 0;
    while (count < outs_.size() && now_ - outs_[count].note.ns > kWindowNs)
        ++count;
    settle(count);
    // An open out note may itself be one window old, and its host note one window older than that.
    std::erase_if(hosts_, [this](const Host &h) { return now_ - h.note.ns > 2 * kWindowNs; });
}

/// Makes the matches of the oldest out notes final.
void DestinationLearner::settle(size_t count)
{
    if (count == 0)
        return;
    if (changed_)
        resolve();
    for (size_t i = 0; i < count; ++i) {
        const Out &out = outs_[i];
        if (out.instance < 0)
            continue;
        state(settled_, out.instance) = out.after;
        for (Host &h : hosts_)
            if (h.id == out.host)
                h.used = true;
    }
    outs_.erase(outs_.begin(), outs_.begin() + static_cast<std::ptrdiff_t>(count));
    changed_ = true;
}

void DestinationLearner::settleAll()
{
    settle(outs_.size());
    hosts_.clear();
}

bool DestinationLearner::same(const Host &host, const Out &out)
{
    return !host.taken && host.note.velocity == out.note.velocity
           && std::llabs(out.note.ns - host.note.ns) <= kWindowNs;
}

bool DestinationLearner::fits(const Host &host, const Out &out) const
{
    return out.note.pitch - host.note.pitch == current_[static_cast<size_t>(host.note.instance)].transpose;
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
    current_[static_cast<size_t>(out.instance)] = out.after;
}

/// Works out all open matches again, so that the result does not depend on the order of arrival.
/// Each of the three passes looks at every pair of an out note and a host note at most once or twice.
void DestinationLearner::resolve()
{
    changed_ = false;
    current_ = settled_;  // as large as the highest instance seen
    for (Host &h : hosts_)
        h.taken = h.used;
    // Notes that go where they went before come first: they take no part in anything unclear.
    for (Out &o : outs_) {
        o.instance = -1;
        const auto host = std::find_if(hosts_.begin(), hosts_.end(), [&](const Host &h) {
            if (!same(h, o) || !fits(h, o))
                return false;
            const Destination &d = current_[static_cast<size_t>(h.note.instance)].destination;
            return d.port == o.note.port && d.channel == o.note.channel;
        });
        o.exact = host != hosts_.end();
        if (o.exact)
            assign(o, *host);
    }
    candidates_.assign(current_.size(), {});
    for (const Out &o : outs_) {
        if (o.exact)
            continue;
        for (const Host &h : hosts_)
            if (same(h, o)) {
                Candidate &c = candidates_[static_cast<size_t>(h.note.instance)];
                c.all.add(o.note);
                if (fits(h, o))
                    c.fitting.add(o.note);
            }
    }
    for (Out &o : outs_)
        if (!o.exact)
            resolveUnclear(o);
}

void DestinationLearner::resolveUnclear(Out &out)
{
    struct Choice {  // of instances
        Host *first = nullptr;
        bool several = false;
        void add(Host &h)
        {
            if (!first)
                first = &h;
            else if (first->note.instance != h.note.instance)
                several = true;
        }
    } any, fitting;
    for (Host &h : hosts_)
        if (same(h, out)) {
            any.add(h);
            if (fits(h, out))
                fitting.add(h);
        }
    if (!any.first)
        return;
    // A transpose that was never learned can make a match doubtful, but cannot decide one.
    const bool decided = fitting.first && !fitting.several
                         && current_[static_cast<size_t>(fitting.first->note.instance)].matched;
    if (any.several && !decided)
        return;
    // If it is one instance only, fitting.first is its best note, where there is one.
    Host &host = fitting.first ? *fitting.first : *any.first;
    // The instance's notes may also explain notes to another place, such as a Sound without this plug-in.
    const Candidate &c = candidates_[static_cast<size_t>(host.note.instance)];
    if ((decided ? c.fitting : c.all).otherThan(out.note))
        return;
    assign(out, host);
}

} // namespace touchingpads
