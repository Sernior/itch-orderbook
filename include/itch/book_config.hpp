// Configuration of the fast book: what to take before the open, so no message pays an
// allocation, and how far ahead to prefetch. The sizes come from the two days we have (a real
// deployment would take them from recent history, for example the last two or three months);
// the prefetch distance depends on the machine. Past order_capacity the order index grows; past
// level_growth a stock that needs a new level is marked untrusted.
#pragma once

#include <cstddef>

namespace itch::book {

struct BookConfig {
    // OrderIndex slots: mean peak of live orders (12302019: 1,924,078; 01302019: 1,742,866)
    // times 4 for the quarter load, rounded up to a power of two.
    std::size_t order_capacity = std::size_t{1} << 23;

    // The fixed block of levels of each side of every possible stock (LOCATE_COUNT): 256 levels
    // of 16 bytes, 512 MiB. The mean side had ~159 levels when an order was added (both days);
    // 200-285 sides a day grew past 256, the largest to 4,227.
    std::size_t levels_per_side = 256;

    // The growth arena, for sides past their fixed block: 2^22 levels, 64 MiB.
    std::size_t level_growth = std::size_t{1} << 22;

    // How many messages ahead of the one being applied the replay loop prefetches order slots
    // (bench/replay.hpp, run_ahead). A slot must arrive from memory before its message is
    // applied, so the best distance is about memory latency / time per message, a property of the
    // machine. bench_book sweeps 4, 8, 16, 24: on the Ryzen 5 7600X, 8 was the best (12302019 with
    // GCC and Clang, 01302019 with GCC; 2026-11-18), 4 to 24 within 10%.
    std::size_t prefetch_distance = 8;
};

} // namespace itch::book
