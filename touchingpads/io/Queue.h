// Bounded queue for several producers and one consumer (D. Vyukov's design). Neither side ever waits.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace touchingpads {

template <class T, size_t N>
class Queue {
public:
    Queue()
    {
        for (size_t i = 0; i < N; ++i)
            cells_[i].seq.store(i, std::memory_order_relaxed);
    }

    /// Any thread. False if the queue is full; the item is then not stored.
    bool push(const T &item)
    {
        size_t pos = tail_.load(std::memory_order_relaxed);
        for (;;) {
            Cell &c = cells_[pos % N];
            const auto diff = static_cast<intptr_t>(c.seq.load(std::memory_order_acquire) - pos);
            if (diff < 0)
                return false;
            if (diff > 0) {
                pos = tail_.load(std::memory_order_relaxed);
                continue;
            }
            if (tail_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                c.item = item;
                c.seq.store(pos + 1, std::memory_order_release);
                return true;
            }
        }
    }

    /// One thread only. False if the queue is empty.
    bool pop(T &item)
    {
        Cell &c = cells_[head_ % N];
        if (c.seq.load(std::memory_order_acquire) != head_ + 1)
            return false;
        item = c.item;
        c.seq.store(head_ + N, std::memory_order_release);
        ++head_;
        return true;
    }

private:
    static_assert(N > 1 && (N & (N - 1)) == 0, "a power of two, so that positions may wrap around");
    struct Cell {
        std::atomic<size_t> seq;
        T item;
    };
    std::array<Cell, N> cells_;
    std::atomic<size_t> tail_{0};
    size_t head_ = 0;
};

} // namespace touchingpads
