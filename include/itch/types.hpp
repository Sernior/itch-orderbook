// Strong types for ITCH 5.0 fields shared by several components (parser, book).
//
// Each comment gives the field's type and length in the spec. Integer: unsigned, big-endian.
// Alpha: ASCII, left-aligned, padded with spaces on the right. Price (4): Integer with 4
// implied decimal places. Each type is a scoped enum over the wire integer, so read_be reads it
// directly and two fields of different types cannot be swapped.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <type_traits>
#include <utility>

namespace itch {

enum class Locate : std::uint16_t {}; // Integer (2): stock locate code
enum class Timestamp : std::uint64_t {}; // Integer (6): nanoseconds since midnight
enum class OrderReference : std::uint64_t {}; // Integer (8): order reference number
enum class BuySell : std::uint8_t { // Alpha (1): Buy/Sell indicator
    buy = 'B',
    sell = 'S',
};
enum class Shares : std::uint32_t {}; // Integer (4): number of shares
enum class StockSymbol : std::uint64_t {}; // Alpha (8): stock symbol
enum class Price : std::uint32_t {}; // Price (4), 4 bytes: price in 1/10000ths
enum class MatchNumber : std::uint64_t {}; // Integer (8): match number

inline constexpr Locate unbound_locate{0};

} // namespace itch

template <>
struct std::hash<itch::OrderReference> {
    std::size_t operator()(itch::OrderReference ref) const noexcept {
        return std::hash<std::underlying_type_t<itch::OrderReference>>{}(std::to_underlying(ref));
    }
};
