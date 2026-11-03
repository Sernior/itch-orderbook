// Toolchain checks the parser relies on. Not project logic.
#include <bit>
#include <cstdint>

#include <gtest/gtest.h>

static_assert(std::endian::native == std::endian::little,
              "field readers assume a little-endian host");

TEST(Toolchain, ByteswapFlipsBigEndianLength) {
    // 0x00 0x0C on the wire is length 12; read as little-endian it would be 0x0C00.
    EXPECT_EQ(std::byteswap(std::uint16_t{0x0C00}), std::uint16_t{12});
}
