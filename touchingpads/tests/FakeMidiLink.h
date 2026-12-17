// Stands in for io/MidiLink.cpp in hub_test: no ALSA, one port 0 "Fake Synth".
#pragma once

#include "core/Events.h"

#include <atomic>
#include <mutex>
#include <vector>

namespace fake {

inline std::atomic<bool> openWorks{true}, stall{false}, sendWorks{true}, rescan{false}, portIsThere{true};
inline std::atomic<int> opened{0}, closed{0}, sendAttempts{0};
inline std::atomic<bool> spin{false};  // wait comes back at once, as with a broken ALSA handle
inline std::atomic<int> waits{0};
enum class Failure { None, Standard, Strange };
inline std::atomic<Failure> failure{Failure::None};  // poll throws, once
inline std::mutex mutex;
inline std::vector<touchingpads::OutNote> incoming;  // guarded by mutex, as is sent
inline std::vector<touchingpads::MidiMsg> sent;

} // namespace fake
