#include "itch/book.hpp"
#include "itch/types.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>

namespace {

using namespace itch;
using namespace itch::book;
using baseline::Books;
using baseline::Level;
using baseline::PriceLevel;

constexpr Locate stock{13};
constexpr Locate other_stock{14};

// One Change per message type, written as the translator will build them.
Change add_order(std::uint64_t ref, Side side, std::uint32_t shares, std::uint32_t price,
                 Locate locate = stock) {
    return {.locate = locate,
            .add_ref = OrderReference{ref},
            .side = side,
            .price = Price{price},
            .add_shares = Shares{shares}};
}

Change reduce(std::uint64_t ref, std::uint32_t shares, Locate locate = stock) { // E, C, X
    return {.locate = locate, .remove_ref = OrderReference{ref}, .remove_shares = Shares{shares}};
}

Change delete_order(std::uint64_t ref) {
    return {.locate = stock, .remove_ref = OrderReference{ref}, .remove_shares = all_shares};
}

Change replace(std::uint64_t old_ref, std::uint64_t new_ref, std::uint32_t shares,
               std::uint32_t price) {
    return {.locate = stock,
            .remove_ref = OrderReference{old_ref},
            .remove_shares = all_shares,
            .add_ref = OrderReference{new_ref},
            .price = Price{price},
            .add_shares = Shares{shares}};
}

std::optional<PriceLevel> level(std::uint32_t price, std::uint64_t total, std::uint32_t orders) {
    return PriceLevel{Price{price}, Level{total, orders}};
}

// The example drawn on 2026-11-17, stock 13, one Change at a time:
//   A ref 1, B, 100 @ 189.50    bids 189.50 -> {100, 1}
//   A ref 2, B,  50 @ 189.50    bids 189.50 -> {150, 2}
//   A ref 3, S, 200 @ 189.60    asks 189.60 -> {200, 1}
//   E ref 1,  30 executed       bids 189.50 -> {120, 2}
//   X ref 3,  50 cancelled      asks 189.60 -> {150, 1}
//   D ref 2                     bids 189.50 -> {70, 1}
//   U ref 1 -> ref 4, 80 @ 189.55
//                               bids 189.55 -> {80, 1}; 189.50 empty: level erased
//   E ref 3, 150 executed       order 3 at 0: erased; asks empty
TEST(BookBaseline, DrawnExample) {
    Books books;

    books.apply(add_order(1, Side::buy, 100, 1'895'000));
    EXPECT_EQ(books.best_bid(stock), level(1'895'000, 100, 1));

    books.apply(add_order(2, Side::buy, 50, 1'895'000));
    EXPECT_EQ(books.best_bid(stock), level(1'895'000, 150, 2));

    books.apply(add_order(3, Side::sell, 200, 1'896'000));
    EXPECT_EQ(books.best_ask(stock), level(1'896'000, 200, 1));

    books.apply(reduce(1, 30));
    EXPECT_EQ(books.best_bid(stock), level(1'895'000, 120, 2));

    books.apply(reduce(3, 50));
    EXPECT_EQ(books.best_ask(stock), level(1'896'000, 150, 1));

    books.apply(delete_order(2));
    EXPECT_EQ(books.best_bid(stock), level(1'895'000, 70, 1));

    books.apply(replace(1, 4, 80, 1'895'500));
    EXPECT_EQ(books.best_bid(stock), level(1'895'500, 80, 1));
    EXPECT_EQ(books.book(stock).bids.size(), 1U); // 189.50 erased

    books.apply(reduce(3, 150));
    EXPECT_EQ(books.best_ask(stock), std::nullopt);
    EXPECT_EQ(books.live_orders(), 1U); // only ref 4

    EXPECT_TRUE(books.book(stock).trusted);
    EXPECT_TRUE(books.feed_trusted());
}

TEST(BookBaseline, BestIsHighestBidAndLowestAsk) {
    Books books;
    books.apply(add_order(1, Side::buy, 10, 1'000'000));
    books.apply(add_order(2, Side::buy, 10, 1'000'100));
    books.apply(add_order(3, Side::sell, 10, 1'000'300));
    books.apply(add_order(4, Side::sell, 10, 1'000'200));
    EXPECT_EQ(books.best_bid(stock), level(1'000'100, 10, 1));
    EXPECT_EQ(books.best_ask(stock), level(1'000'200, 10, 1));
}

TEST(BookBaseline, UnknownReferenceMakesOnlyThatStockUntrusted) {
    Books books;
    books.apply(add_order(1, Side::buy, 100, 1'895'000, other_stock));
    books.apply(reduce(99, 10));
    EXPECT_FALSE(books.book(stock).trusted);
    EXPECT_TRUE(books.book(other_stock).trusted);
    EXPECT_TRUE(books.feed_trusted());
}

TEST(BookBaseline, OrderOnAnotherStockIsUntrusted) {
    Books books;
    books.apply(add_order(1, Side::buy, 100, 1'895'000, other_stock));
    books.apply(reduce(1, 10, stock)); // ref 1 lives on stock 14
    EXPECT_FALSE(books.book(stock).trusted);
    EXPECT_EQ(books.best_bid(other_stock), level(1'895'000, 100, 1)); // untouched
}

TEST(BookBaseline, RemovingMoreThanTheOrderHasClampsAndIsUntrusted) {
    Books books;
    books.apply(add_order(1, Side::buy, 100, 1'895'000));
    books.apply(reduce(1, 150));
    EXPECT_FALSE(books.book(stock).trusted);
    EXPECT_EQ(books.best_bid(stock), std::nullopt);
    EXPECT_EQ(books.live_orders(), 0U);
}

TEST(BookBaseline, DeleteAndReplaceRemoveTheWholeOrderAndStayTrusted) {
    Books books;
    books.apply(add_order(1, Side::sell, 100, 1'895'000));
    books.apply(add_order(2, Side::sell, 100, 1'895'000));
    books.apply(delete_order(1));
    books.apply(replace(2, 3, 40, 1'896'000));
    EXPECT_TRUE(books.book(stock).trusted);
    EXPECT_EQ(books.best_ask(stock), level(1'896'000, 40, 1)); // replace keeps the side
    EXPECT_EQ(books.live_orders(), 1U);
}

TEST(BookBaseline, ReusedReferenceIsUntrustedAndAddsNothing) {
    Books books;
    books.apply(add_order(1, Side::buy, 100, 1'895'000));
    books.apply(add_order(1, Side::buy, 50, 1'895'000));
    EXPECT_FALSE(books.book(stock).trusted);
    EXPECT_EQ(books.best_bid(stock), level(1'895'000, 100, 1));
}

TEST(BookBaseline, ReplaceOfUnknownOrderAddsNothing) {
    Books books;
    books.apply(replace(1, 2, 80, 1'895'500)); // the side of ref 1 is unknown
    EXPECT_FALSE(books.book(stock).trusted);
    EXPECT_EQ(books.live_orders(), 0U);
}

TEST(BookBaseline, MarkUntrustedTouchesOnlyThatStock) {
    Books books;
    books.mark_untrusted(stock);
    EXPECT_FALSE(books.book(stock).trusted);
    EXPECT_TRUE(books.book(other_stock).trusted);
    EXPECT_TRUE(books.feed_trusted());
    books.mark_untrusted(unbound_locate); // no stock to blame
    EXPECT_FALSE(books.feed_trusted());
}

TEST(BookBaseline, LocateZeroMakesTheFeedUntrusted) {
    Books books;
    books.apply(add_order(1, Side::buy, 100, 1'895'000, unbound_locate));
    EXPECT_FALSE(books.feed_trusted());
    EXPECT_EQ(books.live_orders(), 0U);
}

TEST(BookBaseline, MarkFeedUntrustedLeavesTheStocksAlone) {
    Books books;
    books.mark_feed_untrusted();
    EXPECT_FALSE(books.feed_trusted());
    EXPECT_TRUE(books.book(stock).trusted);
}

TEST(BookBaseline, UntrustedStockKeepsBeingUpdated) {
    Books books;
    books.apply(reduce(99, 10)); // untrusted
    books.apply(add_order(1, Side::buy, 100, 1'895'000));
    EXPECT_FALSE(books.book(stock).trusted);
    EXPECT_EQ(books.best_bid(stock), level(1'895'000, 100, 1));
}

// Still to write: the translator (each message type gives the right Change); malformed -> feed
// untrusted.

} // namespace
