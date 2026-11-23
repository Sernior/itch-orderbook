#include "itch/book.hpp"
#include "itch/messages.hpp"
#include "itch/parser.hpp"
#include "itch/types.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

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
    auto const o = books.order(OrderReference{4});
    ASSERT_TRUE(o.has_value());
    baseline::Order const got = o.value_or(baseline::Order{});
    EXPECT_EQ(got.shares, Shares{80});
    EXPECT_EQ(got.side, Side::buy); // the replaced order's side
    EXPECT_EQ(books.order(OrderReference{1}), std::nullopt);
    EXPECT_EQ(books.orders().size(), 1U);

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

// --- Translator ---------------------------------------------------------------------

// A book that records what the translator sends it.
struct RecordingBook {
    std::vector<Change> changes;
    std::vector<Locate> untrusted;
    int feed_untrusted = 0;
    void apply(Change const& change) { changes.push_back(change); }
    void mark_untrusted(Locate locate) { untrusted.push_back(locate); }
    void mark_feed_untrusted() { ++feed_untrusted; }
};

static_assert(parser::MessageHandler<Translator<RecordingBook>>);
static_assert(parser::MessageHandler<Translator<Books>>);

parser::Header header(Locate locate = stock) {
    parser::Header h{};
    h.locate = locate;
    return h;
}

TEST(BookTranslator, AddOrderAndAddOrderWithMPID) {
    RecordingBook book;
    Translator translator{book};
    parser::AddOrder a{};
    a.header = header();
    a.order_reference = OrderReference{1};
    a.buy_sell = BuySell::buy;
    a.shares = Shares{100};
    a.price = Price{1'895'000};
    translator.on_add_order(a);

    parser::AddOrderWithMPID f{};
    f.header = header();
    f.order_reference = OrderReference{2};
    f.buy_sell = BuySell::sell;
    f.shares = Shares{50};
    f.price = Price{1'896'000};
    translator.on_add_order_with_mpid(f);

    EXPECT_EQ(book.changes, (std::vector<Change>{add_order(1, Side::buy, 100, 1'895'000),
                                                 add_order(2, Side::sell, 50, 1'896'000)}));
}

TEST(BookTranslator, ExecutedCancelDeleteAndReplace) {
    RecordingBook book;
    Translator translator{book};

    parser::OrderExecuted e{};
    e.header = header();
    e.order_reference = OrderReference{1};
    e.executed_shares = Shares{30};
    translator.on_order_executed(e);

    parser::OrderExecutedWithPrice c{};
    c.header = header();
    c.order_reference = OrderReference{1};
    c.executed_shares = Shares{20};
    c.execution_price = Price{1'890'000}; // not a book change: ignored
    translator.on_order_executed_with_price(c);

    parser::OrderCancel x{};
    x.header = header();
    x.order_reference = OrderReference{3};
    x.cancelled_shares = Shares{50};
    translator.on_order_cancel(x);

    parser::OrderDelete d{};
    d.header = header();
    d.order_reference = OrderReference{2};
    translator.on_order_delete(d);

    parser::OrderReplace u{};
    u.header = header();
    u.original_order_reference = OrderReference{1};
    u.new_order_reference = OrderReference{4};
    u.shares = Shares{80};
    u.price = Price{1'895'500};
    translator.on_order_replace(u);

    EXPECT_EQ(book.changes, (std::vector<Change>{reduce(1, 30), reduce(1, 20), reduce(3, 50),
                                                 delete_order(2), replace(1, 4, 80, 1'895'500)}));
}

TEST(BookTranslator, SideNotBuyOrSellMarksTheStockAndSendsNoChange) {
    RecordingBook book;
    Translator translator{book};
    parser::AddOrder a{};
    a.header = header();
    a.order_reference = OrderReference{1};
    a.buy_sell = BuySell{'X'};
    a.shares = Shares{100};
    translator.on_add_order(a);
    EXPECT_TRUE(book.changes.empty());
    EXPECT_EQ(book.untrusted, std::vector<Locate>{stock});
    EXPECT_EQ(book.feed_untrusted, 0);
}

TEST(BookTranslator, MalformedAndUnknownMarkTheFeed) {
    RecordingBook book;
    Translator translator{book};
    std::array<std::byte, 1> const msg{std::byte{'A'}};
    translator.on_malformed(parser::MessageType::add_order, msg);
    translator.on_unknown(parser::MessageType{'z'}, msg);
    EXPECT_EQ(book.feed_untrusted, 2);
    EXPECT_TRUE(book.changes.empty());
}

TEST(BookTranslator, OtherMessagesSendNothing) {
    RecordingBook book;
    Translator translator{book};
    translator.on_stock_directory(parser::StockDirectory{});
    translator.on_system_event(parser::SystemEvent{});
    translator.on_stock_trading_action(parser::StockTradingAction{});
    translator.on_trade(parser::Trade{});
    translator.on_cross_trade(parser::CrossTrade{});
    std::array<std::byte, 1> const msg{std::byte{'I'}};
    translator.on_other(parser::MessageType{'I'}, msg);
    EXPECT_TRUE(book.changes.empty());
    EXPECT_TRUE(book.untrusted.empty());
    EXPECT_EQ(book.feed_untrusted, 0);
}

// The whole chain on bytes: parse -> translator -> oracle. Add Order built by hand from the spec
// (the same as hand_add_order in parser_test.cpp): locate 13, order 4242, 'S', 300 shares,
// "AAPL    ", price 1,895,000 ($189.50).
TEST(BookTranslator, ParseIntoTheOracle) {
    std::array<std::byte, parser::add_order_size> msg{};
    std::array<int, parser::add_order_size> const values{
        0x41, 0x00, 0x0d, 0x00, 0x00, 0x1f, 0x1a, 0xce, 0xd9, 0xf4, 0xd2, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x92, 0x53, 0x00, 0x00, 0x01, 0x2c,
        0x41, 0x41, 0x50, 0x4c, 0x20, 0x20, 0x20, 0x20, 0x00, 0x1c, 0xea, 0x58};
    for (std::size_t i = 0; i < msg.size(); ++i) {
        msg[i] = static_cast<std::byte>(values[i]);
    }
    Books books;
    Translator translator{books};
    parser::parse(msg, translator);
    EXPECT_EQ(books.best_ask(stock), level(1'895'000, 300, 1));
    EXPECT_EQ(books.best_bid(stock), std::nullopt);
    EXPECT_TRUE(books.book(stock).trusted);
}

} // namespace
