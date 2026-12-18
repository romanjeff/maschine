// Explains the notes in the log: which pad each one got, and why one was not recognised. For checks on the device.
#pragma once

#include "core/Events.h"
#include "core/PadMatcher.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace touchingpads {

class Log;

/// Hub thread only. Looks at everything that the Engine gets, and changes nothing.
class NoteLog {
public:
    static constexpr int kMaxExplained = 50;     // notes with their nearest press
    static constexpr int kMaxUnmatched = 20;     // of either side
    static constexpr int64_t kSearchNs = 250'000'000;  // how far a nearest note may be away: 12 times what still matches

    explicit NoteLog(Log &log) : log_(log) {}

    void onPad(const PadEvent &event);
    void onHostNote(const HostNote &note);
    void onOutNote(const OutNote &note);
    /// Notes without a partner, none yet or some new ones. Each is written once it is kSearchNs old: a partner that is
    /// only late has been seen by then.
    void unmatched(const std::vector<HostNote> &hosts, const std::vector<OutNote> &outs, int64_t now, bool last);

    /// Which pad each note got: at most 4 lines a second. expected: the velocity that a press of this value should give.
    void decided(const std::vector<PadMatcher::Decided> &decided, const std::function<double(int)> &expected, int64_t now,
                 bool last);

private:
    void write(const HostNote &note);
    void write(const OutNote &note);
    void explain(const PadMatcher::Decided &decided, const std::function<double(int)> &expected);
    void add(const PadMatcher::Decided &decided);

    Log &log_;
    std::deque<PadEvent> presses_;  // the latest ones; oldest first, as are the next
    std::deque<HostNote> hosts_;
    std::deque<OutNote> outs_;
    std::deque<HostNote> hostsAlone_;  // to be written
    std::deque<OutNote> outsAlone_;
    int explained_ = 0, hostsTold_ = 0, outsTold_ = 0;
    std::string text_;  // of the next line "notes to pads"
    int left_ = 0;      // notes that did not fit in it
    int64_t nextNs_ = 0;
};

} // namespace touchingpads
