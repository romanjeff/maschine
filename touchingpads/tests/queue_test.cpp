// The lock-free queue: order, full, and several producers at once.
#include "io/Queue.h"
#include "tests/Check.h"

#include <array>
#include <thread>
#include <vector>

using touchingpads::Queue;

int main()
{
    static Queue<int, 8> small;
    int v = 0;
    CHECK(!small.pop(v));
    for (int round = 0; round < 5; ++round) {  // past the wrap-around
        for (int i = 0; i < 8; ++i)
            CHECK(small.push(round * 10 + i));
        CHECK(!small.push(99));  // full: refused, nothing overwritten
        for (int i = 0; i < 8; ++i)
            CHECK(small.pop(v) && v == round * 10 + i);
        CHECK(!small.pop(v));
    }

    struct Item { int producer, number; std::array<int, 6> copies; };
    constexpr int kProducers = 2, kItems = 200'000;
    static Queue<Item, 64> shared;
    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p)
        producers.emplace_back([p] {
            for (int i = 0; i < kItems; ++i) {
                Item item{p, i, {}};
                item.copies.fill(i);
                while (!shared.push(item))
                    std::this_thread::yield();
            }
        });
    std::array<int, kProducers> next{};
    int wrong = 0;
    for (int received = 0; received < kProducers * kItems;) {
        Item item;
        if (!shared.pop(item)) {
            std::this_thread::yield();
            continue;
        }
        ++received;
        if (item.number != next[item.producer]++)
            ++wrong;
        for (const int c : item.copies)
            if (c != item.number)
                ++wrong;
    }
    for (std::thread &t : producers)
        t.join();
    CHECK(wrong == 0);
    printf("queue_test: %d failed\n", checkFailures);
    return checkExit();
}
