// Configuration of the fast book: what to reserve before the open, so no message pays an
// allocation, and how far ahead to prefetch. These are performance settings, not limits: past
// them the structures grow and stay correct. The sizes come from the two days we have (a real
// deployment would take them from recent history, for example the last two or three months);
// the prefetch distance depends on the machine.
#pragma once

#include <cstddef>

namespace itch::book {

struct BookConfig {
    // OrderIndex slots: mean peak of live orders (12302019: 1,924,078; 01302019: 1,742,866)
    // times 4 for the quarter load, rounded up to a power of two.
    std::size_t order_capacity = std::size_t{1} << 23;

    // Levels reserved per side of each stock, at its R message: the mean side had ~159 levels
    // when an order was added (both days; the largest 4,227). To be measured with the full book.
    std::size_t levels_per_side = 256;

    // How many messages ahead of the one being applied the replay loop prefetches order slots
    // (bench/replay.hpp, run_ahead). A slot must arrive from memory before its message is
    // applied, so the best distance is about memory latency / time per message, a property of the
    // machine. bench_book sweeps 4, 8, 16, 24: on the Ryzen 5 7600X, 8 was the best (12302019 with
    // GCC and Clang, 01302019 with GCC; 2026-11-18), 4 to 24 within 10%.
    std::size_t prefetch_distance = 8;
};

} // namespace itch::book
