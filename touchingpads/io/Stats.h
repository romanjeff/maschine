// Counts what goes through the Hub, and tells the log every 10 s. If nothing arrives at a synth, the first number
// that stands still shows where it got lost.
#pragma once

#include "core/DestinationLearner.h"
#include "io/MidiLink.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace touchingpads {

class Log;

/// Hub thread only.
class Stats {
public:
    static constexpr int64_t kEveryNs = 10'000'000'000;
    static constexpr size_t kMaxInstances = 128;

    struct Sent {
        uint64_t sent = 0, failed = 0;
        /// Returns ok, so that it fits around a send. What is not even tried after a failure counts as failed.
        bool count(bool ok)
        {
            ++(ok ? sent : failed);
            return ok;
        }
    };
    uint64_t padReports = 0, presses = 0;
    std::array<uint64_t, kMaxInstances> hostNotes{};  // note-ons, by instance
    Sent pressure, setup, program, knobs;             // pressure: its zeros included

    /// The loop's times: how long a turn worked, and how long after its time a wake came.
    void turn(int64_t workNs, int64_t lateNs);

    /// Writes if the time has come, or for the last time, and if a counter has moved since the last lines. The first
    /// call only takes the time and the counters.
    void write(Log &log, int64_t now, const DestinationLearner::Counts &notes, const std::vector<MidiLink::NoteOns> &out,
               bool last);

private:
    std::string written_;  // the counters as last written
    int64_t nextNs_ = 0;   // 0 before the first call
    int64_t longestNs_ = 0, latestNs_ = 0;  // since the last lines
};

} // namespace touchingpads
