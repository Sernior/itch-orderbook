#include "itch/framer.hpp"

#include <cstddef>
#include <initializer_list>
#include <ranges>
#include <span>
#include <vector>

#include <gtest/gtest.h>

namespace {

using itch::framer::messages;
using itch::framer::MessageSentinel;
using Bytes = std::vector<std::byte>;

// Exact-size buffer (capacity == size), so ASan flags any read past the end.
Bytes bytes(std::initializer_list<int> values) {
    Bytes out(values.size());
    std::size_t i = 0;
    for (int const v : values) {
        out[i++] = static_cast<std::byte>(v);
    }
    return out;
}

// Copies every message out of `input`, for easy comparison.
std::vector<Bytes> collect(std::span<std::byte const> input) {
    std::vector<Bytes> out;
    for (auto msg : messages(input)) {
        out.emplace_back(msg.begin(), msg.end());
    }
    return out;
}

// Bytes consumed by a full pass over `input`.
std::size_t consumed(std::span<std::byte const> input) {
    auto it = messages(input).begin();
    while (it != MessageSentinel{}) {
        ++it;
    }
    return it.position();
}

// --- A. Splitting ------------------------------------------------------------

TEST(FramerMessages, EmptyInputHasNoMessages) {
    Bytes const in;
    EXPECT_TRUE(collect(in).empty());
    EXPECT_EQ(consumed(in), 0u);
}

TEST(FramerMessages, SingleMessage) {
    Bytes const in = bytes({0x00, 0x03, 'A', 'B', 'C'});
    EXPECT_EQ(collect(in), std::vector<Bytes>{bytes({'A', 'B', 'C'})});
    EXPECT_EQ(consumed(in), 5u);
}

TEST(FramerMessages, TwoMessagesInOrder) {
    Bytes const in = bytes({0x00, 0x01, 'S', 0x00, 0x02, 'D', 'E'});
    EXPECT_EQ(collect(in), (std::vector<Bytes>{bytes({'S'}), bytes({'D', 'E'})}));
    EXPECT_EQ(consumed(in), 7u);
}

// 01 02 is 258 big-endian; read little-endian it would be 513 and look truncated.
TEST(FramerMessages, LengthIsBigEndian) {
    Bytes in(2 + 258, std::byte{'x'});
    in[0] = std::byte{0x01};
    in[1] = std::byte{0x02};
    auto const msgs = collect(in);
    ASSERT_EQ(msgs.size(), 1u);
    EXPECT_EQ(msgs[0].size(), 258u);
    EXPECT_EQ(consumed(in), in.size());
}

// First Add Order of 12302019.NASDAQ_ITCH50 (file offset 6,822,020):
// ref 8881, buy 2000 ARGX @ 160.5800.
TEST(FramerMessages, RealAddOrder) {
    Bytes const in = bytes({0x00, 0x24, 0x41, 0x01, 0xf0, 0x00, 0x00, 0x0d, 0x18, 0xc2,
                            0xed, 0x8d, 0xa2, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x22,
                            0xb1, 0x42, 0x00, 0x00, 0x07, 0xd0, 0x41, 0x52, 0x47, 0x58,
                            0x20, 0x20, 0x20, 0x20, 0x00, 0x18, 0x80, 0xa8});
    auto const msgs = collect(in);
    ASSERT_EQ(msgs.size(), 1u);
    EXPECT_EQ(msgs[0].size(), 36u);
    EXPECT_EQ(msgs[0][0], std::byte{'A'});
    EXPECT_EQ(consumed(in), 38u);
}

// --- B. Stopping without reading past the end ----------------------------------

TEST(FramerMessages, TruncatedLengthPrefixStops) {
    Bytes const in = bytes({0x00, 0x01, 'S', 0x00});
    EXPECT_EQ(collect(in), std::vector<Bytes>{bytes({'S'})});
    EXPECT_EQ(consumed(in), 3u);
}

TEST(FramerMessages, TruncatedBodyStops) {
    Bytes const in = bytes({0x00, 0x05, 'A', 'B'});
    EXPECT_TRUE(collect(in).empty());
    EXPECT_EQ(consumed(in), 0u);
}

// The exact boundary: the body is one byte short. An off-by-one in the bounds check
// accepts this message and reads one byte past the end of the input.
TEST(FramerMessages, BodyOneByteShortStops) {
    Bytes const in = bytes({0x00, 0x03, 'A', 'B'});
    EXPECT_TRUE(collect(in).empty());
    EXPECT_EQ(consumed(in), 0u);
}

TEST(FramerMessages, TruncatedAfterValidMessage) {
    Bytes const in = bytes({0x00, 0x01, 'S', 0x00, 0x05, 'A'});
    EXPECT_EQ(collect(in), std::vector<Bytes>{bytes({'S'})});
    EXPECT_EQ(consumed(in), 3u);
}

// No ITCH message is empty: a zero length is treated as corrupt data.
TEST(FramerMessages, ZeroLengthStops) {
    Bytes const in = bytes({0x00, 0x00, 0x00, 0x01, 'S'});
    EXPECT_TRUE(collect(in).empty());
    EXPECT_EQ(consumed(in), 0u);
}

// --- C. Iterator and view properties -------------------------------------------

TEST(FramerMessages, MessageSpanPointsIntoInput) {
    Bytes const in = bytes({0x00, 0x03, 'A', 'B', 'C'});
    auto const msg = *messages(in).begin();
    EXPECT_EQ(msg.data(), in.data() + 2);
    EXPECT_EQ(msg.size(), 3u);
}

TEST(FramerMessages, PositionDuringIteration) {
    Bytes const in = bytes({0x00, 0x01, 'S', 0x00, 0x02, 'D', 'E'});
    auto it = messages(in).begin();
    EXPECT_EQ(it.position(), 0u);
    ++it;
    EXPECT_EQ(it.position(), 3u);
    ++it;
    EXPECT_TRUE(it == MessageSentinel{});
    EXPECT_EQ(it.position(), 7u);
}

TEST(FramerMessages, IteratorIsMultipass) {
    Bytes const in = bytes({0x00, 0x01, 'S', 0x00, 0x02, 'D', 'E'});
    auto it = messages(in).begin();
    auto copy = it;
    ++it;
    EXPECT_EQ((*copy)[0], std::byte{'S'});
    EXPECT_EQ((*it)[0], std::byte{'D'});
    ++copy;
    EXPECT_TRUE(copy == it);
}

TEST(FramerMessages, ComposesWithTake) {
    Bytes const in = bytes({0x00, 0x01, 'S', 0x00, 0x02, 'D', 'E'});
    std::size_t n = 0;
    for (auto msg : messages(in) | std::views::take(1)) {
        EXPECT_EQ(msg[0], std::byte{'S'});
        ++n;
    }
    EXPECT_EQ(n, 1u);
}

// --- D. baseline::frame() stays consistent with messages() ----------------------
// frame() is the benchmark baseline, so it must agree.

TEST(FramerMessages, FrameMatchesMessages) {
    Bytes big_endian(2 + 258, std::byte{'x'});
    big_endian[0] = std::byte{0x01};
    big_endian[1] = std::byte{0x02};

    std::vector<Bytes> const inputs = {
        Bytes{},
        bytes({0x00, 0x03, 'A', 'B', 'C'}),
        bytes({0x00, 0x01, 'S', 0x00, 0x02, 'D', 'E'}),
        big_endian,
        bytes({0x00, 0x01, 'S', 0x00}),
        bytes({0x00, 0x05, 'A', 'B'}),
        bytes({0x00, 0x03, 'A', 'B'}),
        bytes({0x00, 0x01, 'S', 0x00, 0x05, 'A'}),
        bytes({0x00, 0x00, 0x00, 0x01, 'S'}),
    };
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        SCOPED_TRACE(i);
        std::size_t n = 0;
        std::size_t const used =
            itch::framer::baseline::frame(inputs[i], [&](std::span<std::byte const>) { ++n; });
        EXPECT_EQ(n, collect(inputs[i]).size());
        EXPECT_EQ(used, consumed(inputs[i]));
    }
}

TEST(FramerMessagesDeathTest, IncrementingEndAsserts){
#ifdef NDEBUG
    GTEST_SKIP() << "This test is only valid in debug builds";
#endif
    Bytes const in = bytes({0x00, 0x01, 'S', 0x00, 0x02, 'D', 'E'});
    auto it = messages(in).begin();
    while (it != MessageSentinel{}) {
        ++it;
    }
    ASSERT_EQ(it.position(), in.size());
    EXPECT_DEATH(++it, "incrementing the end iterator");
}

} // namespace
