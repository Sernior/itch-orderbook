// Configuration of the fast book: what to take before the open, so no message pays an
// allocation, and how far ahead to prefetch. The sizes come from the two days we have (a real
// deployment would take them from recent history, for example the last two or three months);
// the prefetch distance depends on the machine. Nothing grows after construction: an order past
// order_limit marks the feed untrusted (the capacity is exhausted for every stock), a new level
// past level_growth marks its stock untrusted (see fast_book.hpp).
#pragma once

#include <cstddef>

namespace itch::book {

struct BookConfig {
    // OrderIndex slots (24 bytes each: 768 MiB), and the most live orders it takes: a quarter of
    // the slots, about 4.4 times the peak live orders (1,924,078 on 12302019, 1,742,866 on
    // 01302019). More slots than the quarter load needs make the probe runs shorter: 2^24 and
    // 2^25 slots were 2.0-2.3 and 2.6-3.0 ns per message faster than 2^23; 2^26 at most 0.3 more
    // (both days, GCC and Clang, 2026-11-22).
    std::size_t order_capacity = std::size_t{1} << 25;
    std::size_t order_limit = std::size_t{1} << 23;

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
