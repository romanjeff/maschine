#include "io/Stats.h"

#include "io/Log.h"

#include <algorithm>
#include <utility>

namespace touchingpads {

namespace {

constexpr size_t kMaxList = 70;  // characters; a log line holds 199

/// "0:12, 1:3 and 4 more". Empty: "none".
class List {
public:
    void add(const std::string &item)
    {
        if (text_.size() + item.size() > kMaxList)
            ++left_;
        else
            text_ += (text_.empty() ? "" : ", ") + item;
    }
    std::string text() const
    {
        return text_.empty() ? "none" : left_ ? text_ + " and " + std::to_string(left_) + " more" : text_;
    }

private:
    std::string text_;
    int left_ = 0;
};

std::string textOf(const char *name, const Stats::Sent &s)
{
    return std::string(name) + " " + std::to_string(s.sent) + "/" + std::to_string(s.failed);
}

} // namespace

void Stats::turn(int64_t workNs, int64_t lateNs)
{
    longestNs_ = std::max(longestNs_, workNs);
    latestNs_ = std::max(latestNs_, lateNs);
}

void Stats::write(Log &log, int64_t now, const DestinationLearner::Counts &notes, const std::vector<MidiLink::NoteOns> &out,
                  bool last)
{
    const bool first = nextNs_ == 0;
    if (now < nextNs_ && !last)
        return;
    nextNs_ = now + kEveryNs;
    List in, from;
    for (size_t i = 0; i < hostNotes.size(); ++i)
        if (hostNotes[i])
            in.add(std::to_string(i) + ":" + std::to_string(hostNotes[i]));
    for (const MidiLink::NoteOns &n : out)
        from.add(std::to_string(n.from.client) + ":" + std::to_string(n.from.port) + " " + std::to_string(n.count));
    const std::string pads = "pad reports " + std::to_string(padReports) + ", presses " + std::to_string(presses)
                             + "; notes matched " + std::to_string(notes.matched) + ", unmatched "
                             + std::to_string(notes.hostAlone) + " in and " + std::to_string(notes.outAlone) + " out";
    const std::string notesText = "note-ons in, by instance: " + in.text() + "; out, by Maschine's port: " + from.text();
    const std::string sentText = "sent/failed: " + textOf("pressure", pressure) + ", " + textOf("setup", setup) + ", "
                                 + textOf("program", program) + ", " + textOf("knobs", knobs);
    std::string all = pads + notesText + sentText;
    const bool moved = all != written_;
    written_ = std::move(all);
    if (first || !moved)
        return;
    log.chatter("stats: %s", pads.c_str());
    log.chatter("stats: %s", notesText.c_str());
    log.chatter("stats: %s; since the last stats: longest turn %.2f ms, latest wake %.2f ms late", sentText.c_str(),
                static_cast<double>(longestNs_) / 1e6, static_cast<double>(latestNs_) / 1e6);
    longestNs_ = latestNs_ = 0;
}

} // namespace touchingpads
