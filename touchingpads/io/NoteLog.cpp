#include "io/NoteLog.h"

#include "io/Log.h"

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace touchingpads {

namespace {

constexpr size_t kMaxPresses = 64;
constexpr size_t kMaxNotes = 512;  // of each side; more than anyone plays while they can still be asked for

template <class T>
void keep(std::deque<T> &events, const T &event, size_t most)
{
    events.push_back(event);
    if (events.size() > most)
        events.pop_front();
}

/// The one nearest in time, and of several at that time the one with the nearest velocity. Null if there is none.
template <class T>
const T *nearest(const std::deque<T> &notes, int64_t ns, int velocity)
{
    const T *best = nullptr;
    const auto distance = [&](const T &n) { return std::pair(std::llabs(n.ns - ns), std::abs(n.velocity - velocity)); };
    for (const T &n : notes)
        if (std::llabs(n.ns - ns) <= NoteLog::kSearchNs && (!best || distance(n) < distance(*best)))
            best = &n;
    return best;
}

/// "1.20 ms before" or "0.30 ms after".
std::string distanceText(int64_t ns, int64_t from)
{
    char text[40];
    snprintf(text, sizeof(text), "%.2f ms %s", static_cast<double>(std::llabs(ns - from)) / 1e6, ns <= from ? "before" : "after");
    return text;
}

std::string nameOf(int pad)
{
    return pad == PadMatcher::kNoPad ? "none" : pad == PadMatcher::kHardest ? "hardest" : std::to_string(pad);
}

} // namespace

void NoteLog::onPad(const PadEvent &event)
{
    if (event.type <= 1)
        keep(presses_, event, kMaxPresses);
}

void NoteLog::onHostNote(const HostNote &note)
{
    if (note.on)
        keep(hosts_, note, kMaxNotes);
}

void NoteLog::onOutNote(const OutNote &note)
{
    if (note.on)
        keep(outs_, note, kMaxNotes);
}

void NoteLog::unmatched(const std::vector<HostNote> &hosts, const std::vector<OutNote> &outs, int64_t now, bool last)
{
    const auto take = [&](const auto &notes, auto &waiting, int &told) {
        for (const auto &n : notes)
            if (told < kMaxUnmatched) {
                ++told;
                waiting.push_back(n);
            }
        for (; !waiting.empty() && (last || now - waiting.front().ns >= kSearchNs); waiting.pop_front())
            write(waiting.front());
    };
    take(hosts, hostsAlone_, hostsTold_);
    take(outs, outsAlone_, outsTold_);
}

void NoteLog::write(const HostNote &n)
{
    const OutNote *o = nearest(outs_, n.ns, n.velocity);
    const std::string other = !o ? "none"
                                 : "pitch " + std::to_string(o->pitch) + " v" + std::to_string(o->velocity) + " on port "
                                       + std::to_string(o->port) + " ch " + std::to_string(o->channel + 1) + ", "
                                       + distanceText(o->ns, n.ns);
    log_.line("unmatched: instance %d got pitch %d v%d; nearest note out: %s", n.instance, n.pitch, n.velocity, other.c_str());
}

void NoteLog::write(const OutNote &n)
{
    const HostNote *h = nearest(hosts_, n.ns, n.velocity);
    const std::string other = !h ? "none"
                                 : "pitch " + std::to_string(h->pitch) + " v" + std::to_string(h->velocity) + " of instance "
                                       + std::to_string(h->instance) + ", " + distanceText(h->ns, n.ns);
    log_.line("unmatched: pitch %d v%d went out on port %d ch %d; nearest note in: %s", n.pitch, n.velocity, n.port,
              n.channel + 1, other.c_str());
}

void NoteLog::decided(const std::vector<PadMatcher::Decided> &decided, const std::function<double(int)> &expected, int64_t now,
                      bool last)
{
    for (const PadMatcher::Decided &d : decided) {
        explain(d, expected);
        add(d);
    }
    if (text_.empty() || (now < nextNs_ && !last))
        return;
    if (left_ > 0)
        log_.chatter("notes to pads:%s and %d more", text_.c_str(), left_);
    else
        log_.chatter("notes to pads:%s", text_.c_str());
    text_.clear();
    left_ = 0;
    nextNs_ = now + 250'000'000;
}

void NoteLog::explain(const PadMatcher::Decided &d, const std::function<double(int)> &expected)
{
    if (explained_ >= kMaxExplained)
        return;
    ++explained_;
    const PadEvent *press = nullptr;
    for (const PadEvent &p : presses_)
        if (!press || std::llabs(p.ns - d.note.ns) <= std::llabs(press->ns - d.note.ns))
            press = &p;
    char nearestText[100] = "none";
    if (press)
        snprintf(nearestText, sizeof(nearestText), "pad %d, %s, value %d, for which v%.0f is expected", press->pad,
                 distanceText(press->ns, d.note.ns).c_str(), press->value, expected(press->value));
    log_.line("note %d of instance %d, v%d, belongs to pad %s; nearest press: %s", d.note.pitch, d.note.instance,
              d.note.velocity, nameOf(d.pad).c_str(), nearestText);
}

/// instance:pitch velocity>pad
void NoteLog::add(const PadMatcher::Decided &d)
{
    if (text_.size() > 140) {  // a log line holds 199
        ++left_;
        return;
    }
    text_ += (text_.empty() ? " " : ", ") + std::to_string(d.note.instance) + ":" + std::to_string(d.note.pitch) + " v"
             + std::to_string(d.note.velocity) + ">" + nameOf(d.pad);
}

} // namespace touchingpads
