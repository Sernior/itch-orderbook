// Configuration of the fast book: what to reserve before the open, so no message pays an
// allocation. These are performance settings, not limits: past them the structures grow and stay
// correct. The defaults come from the two days we have; a real deployment would take them from
// recent history (for example the last two or three months).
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
};

} // namespace itch::book
