#include "itch/huge_array.hpp"

#include <gtest/gtest.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace {

using itch::HugeArray;

struct Slot {
    std::uint64_t a;
    std::uint32_t b;
};

TEST(HugeArray, EmptyHasNoData) {
    HugeArray<Slot> const array;
    EXPECT_EQ(array.size(), 0U);
    EXPECT_EQ(array.data(), nullptr);
}

// Below 2 MiB (4 KiB pages) and above (huge pages requested, 2 MiB aligned): all zero, writable.
TEST(HugeArray, SmallAndLargeStartZeroed) {
    for (std::size_t const n : {std::size_t{10}, std::size_t{300'000}}) {
        HugeArray<Slot> array(n);
        ASSERT_EQ(array.size(), n);
        for (std::size_t i = 0; i < n; ++i) {
            ASSERT_EQ(array[i].a, 0U);
            ASSERT_EQ(array[i].b, 0U);
        }
        array[n - 1].a = 7;
        EXPECT_EQ(array[n - 1].a, 7U);
    }
}

TEST(HugeArray, LargeIsAlignedToTwoMegabytes) {
    HugeArray<Slot> const array(300'000); // 4.8 MB
    EXPECT_EQ(std::bit_cast<std::uintptr_t>(array.data()) % (std::uintptr_t{1} << 21), 0U);
}

TEST(HugeArray, MoveLeavesTheSourceEmpty) {
    HugeArray<Slot> a(100);
    a[5].a = 42;
    HugeArray<Slot> b(std::move(a));
    EXPECT_EQ(b[5].a, 42U);
    EXPECT_EQ(b.size(), 100U);
    EXPECT_EQ(a.size(), 0U); // NOLINT(bugprone-use-after-move): checking the moved-from state
    a = std::move(b);
    EXPECT_EQ(a[5].a, 42U);
}

} // namespace
