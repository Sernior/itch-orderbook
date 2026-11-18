// Constants that never change: mathematics and the wire format. Settings that may change from one
// day or deployment to the next live in book_config.hpp instead.
#pragma once

#include "itch/types.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace itch {

// 2^64 / phi, phi the golden ratio: the multiplier of Fibonacci hashing.
inline constexpr std::uint64_t GOLDEN_RATIO_64 = 0x9E37'79B9'7F4A'7C15;

// Every value of the 16-bit Stock Locate field: arrays indexed by locate need no range check.
inline constexpr std::size_t LOCATE_COUNT =
    std::size_t{std::numeric_limits<std::underlying_type_t<Locate>>::max()} + 1;
static_assert(LOCATE_COUNT == 65536);

} // namespace itch
