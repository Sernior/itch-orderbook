// Reading big-endian integers from a byte buffer.
//
// ITCH 5.0 (and its length prefix) stores every integer field in network byte order (big
// endian). read_be<T> reads one such field at any address, aligned or not, on a host of
// either endianness. Used by the framer for the length prefix and by the parser for fields.
// The WireUnsigned concept constrains the template parameter to the types that ITCH uses.
//
// Design, measurements and dropped ideas: docs/wire.md.
#pragma once

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>

namespace itch {

// As per ITCH 5.0, the wire format uses only unsigned integers. This concept is used to constrain
// the template parameter of read_be<T>(std::byte const*)
// to the four unsigned integer types that ITCH uses.
// Not std::unsigned_integral: it also accepts bool and char8_t.
template <typename T>
concept WireUnsigned =     std::same_as<T, std::uint8_t>
                        || std::same_as<T, std::uint16_t>
                        || std::same_as<T, std::uint32_t>
                        || std::same_as<T, std::uint64_t>;

// A WireUnsigned, or a scoped enum over one (a strong type).
template <typename T>
concept WireValue = WireUnsigned<T>
                    || (std::is_scoped_enum_v<T> && WireUnsigned<std::underlying_type_t<T>>);

// Reads sizeof(T) bytes starting at `p` as a big-endian integer.
template <typename T>
requires WireUnsigned<T>
[[nodiscard]] T read_be(std::byte const* p) {
    T value;
    std::memcpy(&value, p, sizeof value);
    if constexpr (std::endian::native == std::endian::little) {
        return std::byteswap(value);
    }
    else if constexpr (std::endian::native == std::endian::big) {
        return value;
    }
    else {
        // static_assert(false) in a discarded branch is valid only since C++23 (P2593).
        static_assert(false, "Mixed-endian hosts are not supported");
    }
}

// Same, from a span of exactly sizeof(T) bytes. With a fixed-size message span,
// msg.subspan<Offset, sizeof(T)>() makes an out-of-range field a compile error.
// T may also be a strong type: the integer is read, then wrapped in T.
template <typename T>
requires WireValue<T>
[[nodiscard]] T read_be(std::span<std::byte const, sizeof(T)> bytes) noexcept {
    if constexpr (std::is_scoped_enum_v<T>) {
        return static_cast<T>(read_be<std::underlying_type_t<T>>(bytes.data()));
    }
    else {
        return read_be<T>(bytes.data());
    }
}

} // namespace itch
