#include "itch/book.hpp"
#include "itch/book_config.hpp"
#include "itch/fast_book.hpp"
#include "itch/level_book.hpp"
#include "itch/order_index.hpp"
#include "itch/types.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <utility>
#include <vector>

namespace {

using namespace itch;
using namespace itch::book;

constexpr Locate stock{13};
constexpr BookConfig small{.order_capacity = std::size_t{1} << 20,
                           .order_limit = std::size_t{1} << 18,
                           .levels_per_side = 4,
                           .level_growth = std::size_t{1} << 20};

Change add_order(std::uint64_t ref, Side side, std::uint32_t shares, std::uint32_t price,
                 Locate locate = stock) {
    return {.locate = locate,
            .add_ref = OrderReference{ref},
            .side = side,
            .price = Price{price},
            .add_shares = Shares{shares}};
}
Change reduce(std::uint64_t ref, std::uint32_t shares, Locate locate = stock) {
    return {.locate = locate, .remove_ref = OrderReference{ref}, .remove_shares = Shares{shares}};
}
Change replace(std::uint64_t old_ref, std::uint64_t new_ref, std::uint32_t shares,
               std::uint32_t price, Locate locate = stock) {
    return {.locate = locate,
            .remove_ref = OrderReference{old_ref},
            .remove_shares = all_shares,
            .add_ref = OrderReference{new_ref},
            .price = Price{price},
            .add_shares = Shares{shares}};
}
std::optional<Quote> quote(std::uint32_t price, std::uint64_t total, std::uint32_t orders) {
    return Quote{Price{price}, total, orders};
}

// The oracle's answer in the fast book's form.
std::optional<Quote> as_quote(std::optional<baseline::PriceLevel> const& p) {
    if (!p) {
        return std::nullopt;
    }
    return Quote{p->price, p->level.total, p->level.orders};
}

// The example drawn on 2026-11-17 (book_test.cpp), on the fast book.
TEST(FastBook, DrawnExample) {
    FastBook book(small);
    book.apply(add_order(1, Side::buy, 100, 1'895'000));
    book.apply(add_order(2, Side::buy, 50, 1'895'000));
    book.apply(add_order(3, Side::sell, 200, 1'896'000));
    EXPECT_EQ(book.best_bid(stock), quote(1'895'000, 150, 2));
    book.apply(reduce(1, 30));
    book.apply(reduce(3, 50));
    EXPECT_EQ(book.best_ask(stock), quote(1'896'000, 150, 1));
    book.apply(reduce(2, 0xFFFF'FFFF)); // D
    EXPECT_EQ(book.best_bid(stock), quote(1'895'000, 70, 1));
    book.apply(replace(1, 4, 80, 1'895'500));
    EXPECT_EQ(book.best_bid(stock), quote(1'895'500, 80, 1));
    EXPECT_EQ(book.levels().levels(stock, Side::buy).size(), 1U);
    book.apply(reduce(3, 150));
    EXPECT_EQ(book.best_ask(stock), std::nullopt);
    EXPECT_EQ(book.live_orders(), 1U);
    EXPECT_TRUE(book.trusted(stock));
    EXPECT_TRUE(book.feed_trusted());
    auto const o = book.order(OrderReference{4});
    ASSERT_TRUE(o.has_value());
    Order const got = o.value_or(Order{});
    EXPECT_EQ(got.shares, Shares{80});
    EXPECT_EQ(got.price, Price{1'895'500});
    EXPECT_EQ(got.side, Side::buy);
    EXPECT_EQ(book.order(OrderReference{1}), std::nullopt); // replaced by 4
}

// No room for a new level: the stock becomes untrusted, the order is still indexed, and later
// Changes on it (whose level is missing) are safe. Other stocks are not affected.
TEST(FastBook, NoRoomForALevelMakesTheStockUntrusted) {
    FastBook book(BookConfig{
        .order_capacity = 1024, .order_limit = 512, .levels_per_side = 1, .level_growth = 0});
    book.apply(add_order(1, Side::buy, 100, 1'895'000));
    EXPECT_TRUE(book.trusted(stock));
    book.apply(add_order(2, Side::buy, 50, 1'894'000)); // a second level: no room
    EXPECT_FALSE(book.trusted(stock));
    EXPECT_TRUE(book.feed_trusted()); // a local lack of room
    EXPECT_TRUE(book.exhausted(Exhausted::levels));
    EXPECT_FALSE(book.exhausted(Exhausted::orders));
    EXPECT_EQ(book.live_orders(), 2U);
    EXPECT_EQ(book.best_bid(stock), quote(1'895'000, 100, 1));
    book.apply(reduce(2, 0xFFFF'FFFF)); // D of the order whose level was refused
    EXPECT_EQ(book.live_orders(), 1U);
    EXPECT_EQ(book.best_bid(stock), quote(1'895'000, 100, 1));
    book.apply(add_order(3, Side::buy, 10, 1'894'000, Locate{14}));
    EXPECT_TRUE(book.trusted(Locate{14}));
}

// The order index at its limit: a lack of capacity for every stock, so the feed becomes
// untrusted and the book says why; the stocks keep being updated. A later Change on the refused
// order finds nothing and changes nothing else.
TEST(FastBook, FullOrderIndexMakesTheFeedUntrusted) {
    FastBook book(BookConfig{
        .order_capacity = 4, .order_limit = 1, .levels_per_side = 4, .level_growth = 0});
    book.apply(add_order(1, Side::buy, 100, 1'895'000));
    EXPECT_FALSE(book.exhausted(Exhausted::orders));
    book.apply(add_order(2, Side::sell, 50, 1'896'000, Locate{14})); // no room
    EXPECT_FALSE(book.feed_trusted());
    EXPECT_TRUE(book.exhausted(Exhausted::orders));
    EXPECT_FALSE(book.exhausted(Exhausted::levels));
    EXPECT_FALSE(book.trusted(Locate{14}));
    EXPECT_TRUE(book.trusted(stock));
    EXPECT_EQ(book.live_orders(), 1U);
    EXPECT_EQ(book.best_ask(Locate{14}), std::nullopt);
    book.apply(reduce(2, 10, Locate{14}));
    book.apply(reduce(1, 40));
    EXPECT_EQ(book.live_orders(), 1U);
    EXPECT_EQ(book.best_bid(stock), quote(1'895'000, 60, 1));
}

// A duplicate ref is an error of the feed on its stock, also when the index is full: not a lack
// of capacity.
TEST(FastBook, DuplicateAtTheLimitIsNotExhaustion) {
    FastBook book(BookConfig{
        .order_capacity = 4, .order_limit = 1, .levels_per_side = 4, .level_growth = 0});
    book.apply(add_order(1, Side::buy, 100, 1'895'000));
    book.apply(add_order(1, Side::buy, 50, 1'894'000)); // the same ref again
    EXPECT_FALSE(book.trusted(stock));
    EXPECT_TRUE(book.feed_trusted());
    EXPECT_FALSE(book.exhausted(Exhausted::orders));
}

// Random Changes on the fast book and on the oracle: after every step the touched stock has the
// same best bid, best ask and trust, and both hold the same live orders. The test tracks the live
// orders so most Changes are valid; each kind of error is rare and spread over 64 stocks, because
// an untrusted stock stays untrusted and would hide later errors on it.
TEST(FastBook, MatchesTheOracleOnRandomChanges) {
    std::mt19937_64 rng(20261118);
    FastBook fast(small);
    baseline::Books oracle;
    struct Live { std::uint64_t ref; Locate locate; std::uint32_t shares; };
    std::vector<Live> live;
    std::uint64_t next_ref = 1;
    auto chance = [&](unsigned n) { return rng() % n == 0; }; // 1 in n
    auto any_locate = [&] { return Locate{static_cast<std::uint16_t>(1 + rng() % 64)}; };
    std::size_t errors = 0;

    for (int step = 0; step < 400'000; ++step) {
        Side const side = chance(2) ? Side::buy : Side::sell;
        auto const price = 1'000'000 + static_cast<std::uint32_t>(rng() % 60);
        auto const shares = 1 + static_cast<std::uint32_t>(rng() % 500);
        Change change;
        Locate locate = any_locate();
        if (live.empty() || chance(3)) { // A, F
            std::uint64_t ref = next_ref++;
            if (!live.empty() && chance(500)) { // error: a live ref again
                ref = live[rng() % live.size()].ref;
                ++errors;
            } else {
                live.push_back({ref, locate, shares});
            }
            change = add_order(ref, side, shares, price, locate);
        } else {
            std::size_t const i = rng() % live.size();
            Live& o = live[i];
            Live const before = o; // restored if the Change below is made an error
            locate = o.locate;
            bool gone = false;
            switch (rng() % 3) {
                case 0: { // E, C, X
                    std::uint32_t n = 1 + static_cast<std::uint32_t>(rng() % o.shares);
                    if (chance(300)) { // error: more than the order has
                        n = o.shares + 1 + static_cast<std::uint32_t>(rng() % 10);
                        ++errors;
                    }
                    change = reduce(o.ref, n, locate);
                    gone = n >= o.shares;
                    o.shares -= std::min(n, o.shares);
                    break;
                }
                case 1: // D
                    change = reduce(o.ref, 0xFFFF'FFFF, locate);
                    gone = true;
                    break;
                default: { // U
                    std::uint64_t const new_ref = next_ref++;
                    change = replace(o.ref, new_ref, shares, price, locate);
                    o = Live{new_ref, locate, shares};
                    break;
                }
            }
            if (chance(400)) { // error: the message names another stock (nothing changes)
                auto const other = static_cast<std::uint16_t>(std::to_underlying(locate) % 64 + 1);
                change.locate = Locate{other};
                o = before;
                gone = false;
                ++errors;
            } else if (chance(400)) { // error: an unknown ref (nothing changes)
                change.remove_ref = OrderReference{next_ref++};
                o = before;
                gone = false;
                ++errors;
            }
            if (gone) {
                live[i] = live.back();
                live.pop_back();
            }
        }
        if (chance(5000)) { // a translator-side error
            fast.mark_untrusted(locate);
            oracle.mark_untrusted(locate);
            ++errors;
        }
        fast.apply(change);
        oracle.apply(change);
        locate = change.locate;
        ASSERT_EQ(fast.best_bid(locate), as_quote(oracle.best_bid(locate))) << "step " << step;
        ASSERT_EQ(fast.best_ask(locate), as_quote(oracle.best_ask(locate))) << "step " << step;
        ASSERT_EQ(fast.trusted(locate), oracle.book(locate).trusted) << "step " << step;
        ASSERT_EQ(fast.live_orders(), oracle.live_orders()) << "step " << step;
    }
    // Locate 0 makes the feed untrusted, on both.
    fast.apply(add_order(next_ref, Side::buy, 1, 1, Locate{0}));
    oracle.apply(add_order(next_ref, Side::buy, 1, 1, Locate{0}));
    EXPECT_FALSE(fast.feed_trusted());
    EXPECT_EQ(fast.feed_trusted(), oracle.feed_trusted());
    EXPECT_GT(errors, 100U); // the error paths ran
}

} // namespace
