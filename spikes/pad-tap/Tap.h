// THROWAWAY SPIKE. Watches the panel's USB input reports from inside Maschine's process.
//
// Maschine reads the panel through libusb, and libusb collects every finished transfer with
// ioctl(fd, USBDEVFS_REAPURB...). libusb finds ioctl through one pointer in its own table (its GOT).
// While the tap is on, that pointer leads to a function here, which calls the real ioctl and then
// copies pad reports into a queue. Nothing is changed, held back or sent.
//
//   Maschine's USB thread --+
//                           +--(lock-free queue)--> tap thread --> SD card
//   audio threads (notes) --+
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

namespace tap {

int64_t nowNs();

struct Record
{
    enum Kind : uint8_t { Report, NoteOn, NoteOff, PolyPressure };
    int64_t ns = 0;
    Kind kind = Report;
    uint8_t length = 0;       // Report: bytes in data
    int16_t pitch = 0;        // notes
    int32_t offset = 0;
    float value = 0.f;
    std::array<uint8_t, 64> data{};
};

/// Bounded queue for several producers and one consumer (D. Vyukov's design). push never blocks.
class Queue
{
public:
    Queue()
    {
        for (size_t i = 0; i < kSize; ++i)
            cells_[i].seq.store(i, std::memory_order_relaxed);
    }
    bool push(const Record &r)
    {
        size_t pos = tail_.load(std::memory_order_relaxed);
        for (;;) {
            Cell &c = cells_[pos % kSize];
            const intptr_t diff = static_cast<intptr_t>(c.seq.load(std::memory_order_acquire)) - static_cast<intptr_t>(pos);
            if (diff < 0)
                return false;  // full
            if (diff > 0) {
                pos = tail_.load(std::memory_order_relaxed);
                continue;
            }
            if (tail_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                c.record = r;
                c.seq.store(pos + 1, std::memory_order_release);
                return true;
            }
        }
    }
    bool pop(Record &r)
    {
        Cell &c = cells_[head_ % kSize];
        if (c.seq.load(std::memory_order_acquire) != head_ + 1)
            return false;
        r = c.record;
        c.seq.store(head_ + kSize, std::memory_order_release);
        ++head_;
        return true;
    }

private:
    static constexpr size_t kSize = 8192;
    struct Cell { std::atomic<size_t> seq; Record record; };
    std::array<Cell, kSize> cells_;
    std::atomic<size_t> tail_{0};
    size_t head_ = 0;
};

class Tap
{
public:
    /// One per process and never destroyed: a USB thread may still be inside the hook at exit.
    static Tap &get();

    // Not from the audio thread. Counted: the first retain starts the thread, the last release ends it.
    void retain();
    void release();
    void setWanted(bool on) { wanted_.store(on, std::memory_order_relaxed); }

    /// Any thread; never blocks.
    void push(const Record &r)
    {
        if (running_.load(std::memory_order_relaxed) && !queue_.push(r))
            dropped_.fetch_add(1, std::memory_order_relaxed);
    }
    bool hooked() const { return hooked_.load(); }

    std::atomic<uint32_t> inputReports{0};   // all finished transfers of the panel's input endpoint

private:
    void main();
    void openLog();
    void note(const std::string &line);
    void write(const Record &r);
    void flush();
    bool install();
    void uninstall();

    Queue queue_;
    std::atomic<bool> running_{false}, wanted_{true}, hooked_{false};
    std::atomic<uint32_t> dropped_{0};
    std::mutex control_;
    int users_ = 0;
    std::thread thread_;

    // Tap thread only
    FILE *file_ = nullptr;
    std::string buffer_;
    size_t written_ = 0;
    int64_t startNs_ = 0;
    bool failed_ = false;
    void **slot_ = nullptr;
    void *original_ = nullptr;
    int slotProtection_ = 0;
};

} // namespace tap
