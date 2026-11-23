#include "itch/book.hpp"
#include "itch/order_index.hpp"
#include "itch/types.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace {

using namespace itch;
using itch::book::Order;
using itch::book::OrderIndex;
using Insert = itch::book::OrderIndex::Insert;
using itch::book::Side;

Order order(std::uint32_t shares, std::uint16_t locate = 13, Side side = Side::buy) {
    return Order{Shares{shares}, Price{1'895'000}, Locate{locate}, side};
}

bool same(Order const& a, Order const& b) {
    return a.shares == b.shares && a.price == b.price && a.locate == b.locate &&
           a.side == b.side;
}

TEST(OrderIndex, EmptyFindsNothing) {
    OrderIndex const index({.capacity = 1024, .max_orders = 512});
    EXPECT_EQ(index.find(OrderReference{1}), OrderIndex::not_found);
    EXPECT_EQ(index.size(), 0U);
}

TEST(OrderIndex, InsertThenFind) {
    OrderIndex index({.capacity = 1024, .max_orders = 512});
    EXPECT_EQ(index.insert(OrderReference{42}, order(100, 7, Side::sell)), Insert::inserted);
    std::size_t const pos = index.find(OrderReference{42});
    ASSERT_NE(pos, OrderIndex::not_found);
    EXPECT_TRUE(same(index.order(pos), order(100, 7, Side::sell)));
    EXPECT_EQ(index.size(), 1U);
}

TEST(OrderIndex, DuplicateInsertChangesNothing) {
    OrderIndex index({.capacity = 1024, .max_orders = 512});
    EXPECT_EQ(index.insert(OrderReference{42}, order(100)), Insert::inserted);
    EXPECT_EQ(index.insert(OrderReference{42}, order(50)), Insert::duplicate);
    EXPECT_TRUE(same(index.order(index.find(OrderReference{42})), order(100)));
    EXPECT_EQ(index.size(), 1U);
}

// No ref value is reserved: 0 and the largest u64 are ordinary keys.
TEST(OrderIndex, ZeroAndMaxAreValidRefs) {
    OrderIndex index({.capacity = 1024, .max_orders = 512});
    EXPECT_EQ(index.insert(OrderReference{0}, order(1)), Insert::inserted);
    EXPECT_EQ(index.insert(OrderReference{UINT64_MAX}, order(2)), Insert::inserted);
    EXPECT_TRUE(same(index.order(index.find(OrderReference{0})), order(1)));
    EXPECT_TRUE(same(index.order(index.find(OrderReference{UINT64_MAX})), order(2)));
}

TEST(OrderIndex, EraseRemovesOnlyThatRef) {
    OrderIndex index({.capacity = 1024, .max_orders = 512});
    EXPECT_EQ(index.insert(OrderReference{1}, order(10)), Insert::inserted);
    EXPECT_EQ(index.insert(OrderReference{2}, order(20)), Insert::inserted);
    index.erase(index.find(OrderReference{1}));
    EXPECT_EQ(index.find(OrderReference{1}), OrderIndex::not_found);
    EXPECT_TRUE(same(index.order(index.find(OrderReference{2})), order(20)));
    EXPECT_EQ(index.size(), 1U);
}

TEST(OrderIndex, ReduceKeepsTheOrderUntilItsLastShare) {
    OrderIndex index({.capacity = 1024, .max_orders = 512});
    EXPECT_EQ(index.insert(OrderReference{5}, order(100)), Insert::inserted);
    auto const partial = index.reduce(index.find(OrderReference{5}), Shares{30});
    EXPECT_EQ(partial.removed, 30U);
    EXPECT_FALSE(partial.gone);
    EXPECT_EQ(index.order(index.find(OrderReference{5})).shares, Shares{70});
    auto const last = index.reduce(index.find(OrderReference{5}), Shares{70});
    EXPECT_EQ(last.removed, 70U);
    EXPECT_TRUE(last.gone);
    EXPECT_EQ(index.find(OrderReference{5}), OrderIndex::not_found);
    EXPECT_EQ(index.size(), 0U);
}

// More than the order has: only what it has is removed, and the order is gone.
TEST(OrderIndex, ReduceClampsAtTheOrdersShares) {
    OrderIndex index({.capacity = 1024, .max_orders = 512});
    EXPECT_EQ(index.insert(OrderReference{5}, order(40)), Insert::inserted);
    auto const r = index.reduce(index.find(OrderReference{5}), Shares{0xFFFF'FFFF});
    EXPECT_EQ(r.removed, 40U);
    EXPECT_TRUE(r.gone);
    EXPECT_EQ(index.size(), 0U);
}

// The capacity is rounded up to a power of two and never changes; past max_orders an insert is
// refused, and an erase makes room again.
TEST(OrderIndex, RefusesPastItsLimit) {
    EXPECT_EQ(OrderIndex({.capacity = 1000, .max_orders = 10}).capacity(), 1024U);
    EXPECT_EQ(OrderIndex({.capacity = 0, .max_orders = 3}).capacity(), 4U);
    OrderIndex index({.capacity = 4096, .max_orders = 1024});
    for (std::uint32_t i = 1; i <= 1024; ++i) {
        ASSERT_EQ(index.insert(OrderReference{i}, order(i)), Insert::inserted);
    }
    EXPECT_EQ(index.insert(OrderReference{1025}, order(1)), Insert::full);
    EXPECT_EQ(index.insert(OrderReference{3}, order(1)), Insert::duplicate); // found by the probe
    EXPECT_EQ(index.size(), 1024U);
    EXPECT_EQ(index.find(OrderReference{1025}), OrderIndex::not_found);
    EXPECT_EQ(index.capacity(), 4096U);
    index.erase(index.find(OrderReference{7}));
    EXPECT_EQ(index.insert(OrderReference{1025}, order(1)), Insert::inserted);
}

// A wrong configuration (it comes from outside) throws, in Release too.
TEST(OrderIndex, WrongSizeThrows) {
    EXPECT_THROW(OrderIndex({.capacity = 1024, .max_orders = 1024}), std::invalid_argument);
    EXPECT_THROW(OrderIndex({.capacity = 1000, .max_orders = 1024}), std::invalid_argument);
    EXPECT_THROW(OrderIndex({.capacity = (std::size_t{1} << 62) + 1, .max_orders = 1}),
                 std::invalid_argument);
}

// Many refs, up to the limit: all found afterwards.
TEST(OrderIndex, KeepsEverythingUpToItsLimit) {
    constexpr std::uint32_t n = 100'000;
    OrderIndex index({.capacity = std::size_t{4} * n, .max_orders = n});
    for (std::uint32_t i = 1; i <= n; ++i) {
        ASSERT_EQ(index.insert(OrderReference{i * 7919ULL}, order(i)), Insert::inserted);
    }
    EXPECT_EQ(index.size(), n);
    for (std::uint32_t i = 1; i <= n; ++i) {
        std::size_t const pos = index.find(OrderReference{i * 7919ULL});
        ASSERT_NE(pos, OrderIndex::not_found);
        EXPECT_EQ(index.order(pos).shares, Shares{i});
    }
}

// The same random operations on OrderIndex and std::unordered_map must agree. 1,200 keys (600
// small, 600 anywhere in u64), about half of them live at any time, in 1,024 slots with a limit
// of 512: the table is crowded (long probe runs, runs that wrap past the end, erases in the
// middle of a run: the backward shift) and often at its limit.
TEST(OrderIndex, MatchesUnorderedMapOnRandomOperations) {
    std::mt19937_64 rng(20261117);
    constexpr std::size_t limit = 512;
    OrderIndex index({.capacity = 1024, .max_orders = limit});
    std::unordered_map<std::uint64_t, Order> model;
    std::vector<std::uint64_t> wide(600);
    for (std::uint64_t& w : wide) {
        w = rng();
    }
    auto key = [&] {
        return rng() % 2 == 0 ? wide[rng() % wide.size()] : rng() % 600;
    };
    for (int step = 0; step < 2'000'000; ++step) {
        std::uint64_t const k = key();
        OrderReference const ref{k};
        std::size_t const pos = index.find(ref);
        auto const it = model.find(k);
        ASSERT_EQ(pos == OrderIndex::not_found, it == model.end()) << "step " << step;
        switch (rng() % 3) {
            case 0: { // insert
                Order const o = order(static_cast<std::uint32_t>(rng() % 1000) + 1);
                Insert expected = Insert::duplicate;
                if (!model.contains(k)) {
                    expected = model.size() < limit ? Insert::inserted : Insert::full;
                }
                if (expected == Insert::inserted) {
                    model.emplace(k, o);
                }
                ASSERT_EQ(index.insert(ref, o), expected) << "step " << step;
                break;
            }
            case 1: // erase
                if (pos != OrderIndex::not_found) {
                    index.erase(pos);
                    model.erase(it);
                }
                break;
            default: // read
                if (pos != OrderIndex::not_found) {
                    ASSERT_TRUE(same(index.order(pos), it->second)) << "step " << step;
                }
                break;
        }
        ASSERT_EQ(index.size(), model.size());
        if (step % 100'000 == 0) { // every key of the model is found with its order
            for (auto const& [mk, mo] : model) {
                std::size_t const p = index.find(OrderReference{mk});
                ASSERT_NE(p, OrderIndex::not_found);
                ASSERT_TRUE(same(index.order(p), mo));
            }
        }
    }
}

TEST(OrderIndex, PrefetchChangesNothing) {
    OrderIndex index({.capacity = 1024, .max_orders = 512});
    EXPECT_EQ(index.insert(OrderReference{3}, order(30)), Insert::inserted);
    index.prefetch(OrderReference{3});
    index.prefetch(OrderReference{999}); // absent: still fine
    EXPECT_EQ(index.size(), 1U);
    EXPECT_TRUE(same(index.order(index.find(OrderReference{3})), order(30)));
}

} // namespace
