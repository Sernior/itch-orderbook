#include "itch/wire.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include <gtest/gtest.h>

namespace {

// The four std::uintN_t are WireUnsigned; bool, char, int and unsigned long long are not.
static_assert(itch::WireUnsigned<std::uint8_t>);
static_assert(itch::WireUnsigned<std::uint16_t>);
static_assert(itch::WireUnsigned<std::uint32_t>);
static_assert(itch::WireUnsigned<std::uint64_t>);
static_assert(!itch::WireUnsigned<bool>);
static_assert(!itch::WireUnsigned<char>);
static_assert(!itch::WireUnsigned<int>);
static_assert(!itch::WireUnsigned<unsigned long long>);

// Strong types for the tests: a scoped enum over a wire integer is a WireValue; an unscoped
// enum or a scoped enum over a signed integer is not.
enum class Locate : std::uint16_t {};
enum class Signed : std::int32_t {};
enum Unscoped : std::uint16_t {};
static_assert(itch::WireValue<std::uint16_t>);
static_assert(itch::WireValue<Locate>);
static_assert(!itch::WireValue<Signed>);
static_assert(!itch::WireValue<Unscoped>);
static_assert(!itch::WireValue<bool>);

// The span overload takes exactly sizeof(T) bytes: a span of another size, or a dynamic one,
// does not compile. (An out-of-range subspan<Offset, Count>() on a fixed-size span is a
// compile error too, but a static_assert inside std::span, so it cannot be checked here.)
template <typename T, std::size_t N>
concept ReadableFromSpan = requires(std::span<std::byte const, N> s) { itch::read_be<T>(s); };
static_assert(ReadableFromSpan<std::uint32_t, 4>);
static_assert(!ReadableFromSpan<std::uint32_t, 2>);
static_assert(!ReadableFromSpan<std::uint32_t, std::dynamic_extent>);

// --- read_be: known values -------------------------------------------------------
// Fields of an Add Order decoded by hand from the spec (300 shares of AAPL): locate 13,
// price 1,895,000 ($189.50), order reference 4242.

TEST(WireReadBe, ReadsUint8) {
    std::array<std::byte, 1> const bytes{std::byte{0x0d}};
    EXPECT_EQ(itch::read_be<std::uint8_t>(bytes.data()), 0x0du);
}

TEST(WireReadBe, ReadsUint16) {
    std::array<std::byte, 2> const locate{std::byte{0x00}, std::byte{0x0d}};
    EXPECT_EQ(itch::read_be<std::uint16_t>(locate.data()), 0x000du);
}

TEST(WireReadBe, ReadsUint32) {
    std::array<std::byte, 4> const price{std::byte{0x00}, std::byte{0x1c}, std::byte{0xea},
                                         std::byte{0x58}};
    EXPECT_EQ(itch::read_be<std::uint32_t>(price.data()), 0x001cea58u);
}

TEST(WireReadBe, ReadsUint64) {
    std::array<std::byte, 8> const order_ref{std::byte{0x00}, std::byte{0x00}, std::byte{0x00},
                                             std::byte{0x00}, std::byte{0x00}, std::byte{0x00},
                                             std::byte{0x10}, std::byte{0x92}};
    EXPECT_EQ(itch::read_be<std::uint64_t>(order_ref.data()), 0x0000000000001092u);
}

// --- read_be: edge cases ---------------------------------------------------------

// All bytes 0xff: the result is the type's maximum, with no sign extension.
TEST(WireReadBe, AllOnesIsMaximum) {
    std::array<std::byte, 8> const ones{std::byte{0xff}, std::byte{0xff}, std::byte{0xff},
                                        std::byte{0xff}, std::byte{0xff}, std::byte{0xff},
                                        std::byte{0xff}, std::byte{0xff}};
    EXPECT_EQ(itch::read_be<std::uint8_t>(ones.data()), std::numeric_limits<std::uint8_t>::max());
    EXPECT_EQ(itch::read_be<std::uint16_t>(ones.data()), std::numeric_limits<std::uint16_t>::max());
    EXPECT_EQ(itch::read_be<std::uint32_t>(ones.data()), std::numeric_limits<std::uint32_t>::max());
    EXPECT_EQ(itch::read_be<std::uint64_t>(ones.data()), std::numeric_limits<std::uint64_t>::max());
}

// Reading at buffer + 1 (an odd address: the buffer starts at a multiple of 8) gives the
// right value. ITCH fields sit at any offset, so read_be must accept unaligned pointers.
// On x86 a version that reads through a cast pointer would also return the right value;
// this test catches it under UBSan ("load of misaligned address"). The first byte is
// padding; the other bytes all differ, so every byte position is checked.
TEST(WireReadBe, ReadsAtUnalignedAddress) {
    alignas(8) std::array<std::byte, 3> const buf16{std::byte{0x03}, std::byte{0x02},
                                                    std::byte{0x01}};
    EXPECT_EQ(itch::read_be<std::uint16_t>(buf16.data() + 1), 0x0201u);

    alignas(8) std::array<std::byte, 5> const buf32{std::byte{0x05}, std::byte{0x04},
                                                    std::byte{0x03}, std::byte{0x02},
                                                    std::byte{0x01}};
    EXPECT_EQ(itch::read_be<std::uint32_t>(buf32.data() + 1), 0x04030201u);

    alignas(8) std::array<std::byte, 9> const buf64{std::byte{0x09}, std::byte{0x08},
                                                    std::byte{0x07}, std::byte{0x06},
                                                    std::byte{0x05}, std::byte{0x04},
                                                    std::byte{0x03}, std::byte{0x02},
                                                    std::byte{0x01}};
    EXPECT_EQ(itch::read_be<std::uint64_t>(buf64.data() + 1), 0x0807060504030201u);
}

// --- read_be: fixed-size span ----------------------------------------------------

// Same value as the pointer version, for a field in the middle of a buffer.
TEST(WireReadBeSpan, MatchesPointerVersion) {
    std::array<std::byte, 6> const buf{std::byte{0xaa}, std::byte{0x00}, std::byte{0x1c},
                                       std::byte{0xea}, std::byte{0x58}, std::byte{0xbb}};
    std::span<std::byte const, 6> const all{buf};
    EXPECT_EQ(itch::read_be<std::uint32_t>(all.subspan<1, 4>()), 0x001cea58u);
    EXPECT_EQ(itch::read_be<std::uint32_t>(all.subspan<1, 4>()),
              itch::read_be<std::uint32_t>(buf.data() + 1));
}

// A strong type gets the integer, wrapped.
TEST(WireReadBeSpan, WrapsStrongType) {
    std::array<std::byte, 2> const locate{std::byte{0x00}, std::byte{0x0d}};
    EXPECT_EQ(itch::read_be<Locate>(std::span<std::byte const, 2>{locate}), Locate{0x000d});
}

} // namespace
