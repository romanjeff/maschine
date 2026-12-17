// THROWAWAY SPIKE. Everything that may block (ALSA, files) happens here, never in process().
//
//   audio thread --(lock-free ring)--> MIDI thread --(mutex, strings)--> log thread --> SD card
//
// The log has its own thread because the SD card is mounted "sync": a write can take many
// milliseconds, and that must not delay a MIDI note either.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace probe {

enum class Kind : uint8_t {
    NoteOn, NoteOff, PolyPressure, Bend, Mod, ChannelPressure, Cc, Other,
    Transport,    // value = tempo, pitch = playing 0/1, noteId = raw state flags, ppq / bar = positions, cc = reason
    Cycle,        // ppq = start, bar = end
    NoTransport,  // the host passes no ProcessContext
    Condition,    // value of the Condition knob, with its sample offset
    BackOn, BackOff, BackFailed,  // a note sent back into Maschine; cc = route (1 plug-in output, 2 MIDI port)
    CameBack,     // a note we sent back arrived at this plug-in again
};

struct Record
{
    int64_t ns;          // steady clock at the start of the audio block
    Kind kind;
    uint8_t cc;          // Kind::Cc: controller number
    int16_t channel;     // as the host sent it
    int16_t pitch;
    int32_t noteId;
    int32_t offset;      // sample offset in the block
    float value;         // 0..1
    double ppq = 0.0;    // song position in quarter notes at this event (nan: not delivered)
    double bar = 0.0;
    int32_t flags = -1;  // the host's event flags; bit 0 (kIsLive) = played live, not from a pattern
    int8_t condition = -1;  // note-ons: the Condition knob as it stood at the note's own sample offset
};

/// Single producer (audio thread), single consumer (MIDI thread).
class Ring
{
public:
    bool push(const Record &r)
    {
        const uint32_t w = write_.load(std::memory_order_relaxed);
        if (w - read_.load(std::memory_order_acquire) >= kSize)
            return false;
        data_[w % kSize] = r;
        write_.store(w + 1, std::memory_order_release);
        return true;
    }
    bool pop(Record &r)
    {
        const uint32_t i = read_.load(std::memory_order_relaxed);
        if (i == write_.load(std::memory_order_acquire))
            return false;
        r = data_[i % kSize];
        read_.store(i + 1, std::memory_order_release);
        return true;
    }

private:
    static constexpr uint32_t kSize = 8192;
    std::array<Record, kSize> data_{};
    std::atomic<uint32_t> write_{0}, read_{0};
};

class Worker
{
public:
    ~Worker() { stop(); }

    void start(const std::string &header);  // not from the audio thread
    void stop();                             // not from the audio thread
    bool running() const { return running_.load(std::memory_order_acquire); }

    /// Audio thread. Never blocks; a full ring drops the record and counts it.
    void push(const Record &r)
    {
        if (running() && !ring_.push(r))
            dropped_.fetch_add(1, std::memory_order_relaxed);
    }
    void setPort(int index) { wantedPort_.store(index, std::memory_order_relaxed); }  // 0 = off
    void setChannel(int channel) { channel_.store(channel, std::memory_order_relaxed); }

    /// Any thread but the audio thread.
    void note(const std::string &line);
    std::string portName(int index);

private:
    struct Port { int client, port; std::string name; };

    void midiMain();
    void logMain();
    void logSystem();
    void openSeq();
    void listPorts();
    void connect(int index);
    void disconnect();
    void send(int type, int a, int b, int channel, bool back = false);
    void releaseHeld();
    void handle(const Record &r);
    void flushPressure();

    Ring ring_;
    std::atomic<bool> running_{false}, logRunning_{false};
    std::atomic<int> wantedPort_{0}, channel_{0};
    std::atomic<uint32_t> dropped_{0};
    std::thread midiThread_, logThread_;

    std::mutex logMutex_;
    std::string logBuffer_;
    std::string header_;

    std::mutex portMutex_;
    std::vector<Port> ports_;

    // MIDI thread only
    void *seq_ = nullptr;
    int ownPort_ = -1;
    int backPort_ = -1;                   // the virtual port Maschine may list as a MIDI input
    std::array<bool, 128> backHeld_{};
    int connected_ = 0;
    Port target_{};
    std::array<int, 128> heldChannel_{};  // -1: not held
    std::array<int, 128> pendingPressure_{}, sentPressure_{};
    int64_t startNs_ = 0;
    uint32_t sendErrors_ = 0;
};

int64_t nowNs();

} // namespace probe
