// Order book: one book per stock, built from the parser's messages.
//
// Every book message becomes one uniform operation, a Change: "remove n shares from an order, then
// add a new order", either part possibly empty. Both books take Changes:
// - baseline::Books, the oracle: std::map and std::unordered_map, simple and obviously correct;
// - the fast book (later): same input and same queries, compared with the oracle.
// A translator (a parser handler) turns each decoded message into a Change.
//
// Trust: a structure error (malformed message) makes the whole feed untrusted; a meaning error with
// intact structure (unknown order, shares below zero) makes only that stock untrusted. Untrusted
// means "no prices until recovered", not "thrown away".
//
// Design history, measurements and rejected alternatives: docs/book.md.
#pragma once

#include "itch/constants.hpp"
#include "itch/messages.hpp"
#include "itch/types.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace itch::book {

// --- Change: the input of every book ------------------------------------------------
// The book's own side, not the wire's 'B'/'S': the translator converts and rejects other bytes,
// so a Change cannot carry an invalid side. 0/1 is also an index (sides[side]).
enum class Side : std::uint8_t { buy = 0, sell = 1 };

// An unused field is 0.
struct Change {
    Locate locate{};
    OrderReference remove_ref{}; // E, C, X, D, U: the order to reduce
    Shares remove_shares{};      // n for E, C, X; all_shares for D and U; 0 for A, F
    OrderReference add_ref{};    // A, F, U: the new order
    Side side{};                 // A, F: the new order's side; U: ignored, the removed one's
    Price price{};
    Shares add_shares{};         // 0 for E, C, X, D
    bool operator==(Change const&) const = default;
};

// all_shares: a Shares value meaning "the whole order".
// Known ambiguity: an E, C or X of exactly this many shares reads as "the whole order" too.
// None on 12302019 or 01302019 (itch_book); the largest A/F/U is 999,999 shares on both.
inline constexpr Shares all_shares{0xFFFF'FFFF};

//         remove        add
// A, F    0             the new order
// E, C    n executed    -
// X       n cancelled   -
// D       all           -
// U       all           the new order (same locate and side as the removed one)

// --- Translator: a parser handler that sends Changes to a book ----------------------
// Book needs apply(Change), mark_untrusted(Locate) and mark_feed_untrusted().
// - A, F, E, C, X, D, U: one Change each (see the table above).
// - A side byte not 'B'/'S': mark_untrusted(locate), no Change.
// - Malformed or unknown (it might have changed a book): mark_feed_untrusted().
// - S, H, R, P, Q and the other types: nothing for now.
template <typename Book>
class Translator {
public:
    explicit Translator(Book& book) : book_{&book} {}

    void on_add_order(parser::AddOrder const& m) { add(m); }
    void on_add_order_with_mpid(parser::AddOrderWithMPID const& m) { add(m); } // the AddOrder part
    void on_order_executed(parser::OrderExecuted const& m) {
        reduce(m.header.locate, m.order_reference, m.executed_shares);
    }
    void on_order_executed_with_price(parser::OrderExecutedWithPrice const& m) {
        reduce(m.header.locate, m.order_reference, m.executed_shares);
    }
    void on_order_cancel(parser::OrderCancel const& m) {
        reduce(m.header.locate, m.order_reference, m.cancelled_shares);
    }
    void on_order_delete(parser::OrderDelete const& m) {
        reduce(m.header.locate, m.order_reference, all_shares);
    }
    void on_order_replace(parser::OrderReplace const& m) {
        book_->apply({.locate = m.header.locate,
                      .remove_ref = m.original_order_reference,
                      .remove_shares = all_shares,
                      .add_ref = m.new_order_reference,
                      .price = m.price,
                      .add_shares = m.shares});
    }

    void on_stock_directory(parser::StockDirectory const& /*m*/) {}
    void on_system_event(parser::SystemEvent const& /*m*/) {}
    void on_stock_trading_action(parser::StockTradingAction const& /*m*/) {}
    void on_trade(parser::Trade const& /*m*/) {}
    void on_cross_trade(parser::CrossTrade const& /*m*/) {}
    void on_other(parser::MessageType /*type*/, std::span<std::byte const> /*msg*/) {}

    void on_malformed(parser::MessageType /*type*/, std::span<std::byte const> /*msg*/) {
        book_->mark_feed_untrusted();
    }
    void on_unknown(parser::MessageType /*type*/, std::span<std::byte const> /*msg*/) {
        book_->mark_feed_untrusted();
    }

private:
    void add(parser::AddOrder const& m) {
        Side side{};
        if (m.buy_sell == BuySell::buy) {
            side = Side::buy;
        } else if (m.buy_sell == BuySell::sell) {
            side = Side::sell;
        } else [[unlikely]] {
            book_->mark_untrusted(m.header.locate);
            return;
        }
        book_->apply({.locate = m.header.locate,
                      .add_ref = m.order_reference,
                      .side = side,
                      .price = m.price,
                      .add_shares = m.shares});
    }

    void reduce(Locate locate, OrderReference ref, Shares shares) {
        book_->apply({.locate = locate, .remove_ref = ref, .remove_shares = shares});
    }

    Book* book_; // a pointer, not a reference: the translator stays assignable
};

namespace baseline {

// --- The oracle ---------------------------------------------------------------------
struct Order { Locate locate; Side side; Price price; Shares shares; };

// total is 64 bits: the orders at one price can add up to more than 2^32 shares.
struct Level {
    std::uint64_t total;
    std::uint32_t orders;
    bool operator==(Level const&) const = default;
};

struct Book  { std::map<Price, Level, std::greater<>> bids;   // best = begin(): highest price
               std::map<Price, Level> asks;                   // best = begin(): lowest price
               bool trusted = true; };

struct PriceLevel {
    Price price;
    Level level;
    bool operator==(PriceLevel const&) const = default;
};

class Books {
public:
    // 1. Remove part (remove_shares != 0): find remove_ref; not found, or on another stock ->
    //    stock untrusted, stop. removed = min(remove_shares, order.shares); more than the order
    //    has (and not all_shares) -> stock untrusted, go on. Order at 0: erase it, level.orders
    //    -= 1; level at 0 orders: erase it.
    // 2. Add part (add_shares != 0): the side is the removed order's for U. A reference already
    //    present -> stock untrusted, stop. Otherwise add to the level.
    // An untrusted stock keeps being updated. Locate 0 (no stock) -> feed untrusted.
    void apply(Change const& change) {
        if (change.locate == unbound_locate) [[unlikely]] {
            mark_feed_untrusted(); // a book message always names a stock
            return;
        }
        Book& b = mutable_book(change.locate);
        Side side = change.side;

        if (change.remove_shares != Shares{0}) {
            auto const it = orders_.find(change.remove_ref);
            // If this change had no entry in our book or the change locate is somewhere else
            if (it == orders_.end() || it->second.locate != change.locate) [[unlikely]] {
                b.trusted = false;
                return;
            }
            Order& order = it->second;
            if (change.remove_shares != all_shares && change.remove_shares > order.shares)
                [[unlikely]] {
                b.trusted = false;
            }
            auto const removed = std::min(std::to_underlying(change.remove_shares),
                                          std::to_underlying(order.shares));
            order.shares = Shares{std::to_underlying(order.shares) - removed};
            bool const gone = order.shares == Shares{0};
            side = order.side;
            if (side == Side::buy) {
                reduce(b.bids, order.price, removed, gone);
            } else {
                reduce(b.asks, order.price, removed, gone);
            }
            if (gone) {
                orders_.erase(it);
            }
        }

        if (change.add_shares != Shares{0}) {
            auto const [it, inserted] = orders_.try_emplace(
                change.add_ref, Order{change.locate, side, change.price, change.add_shares});
            if (!inserted) [[unlikely]] {
                b.trusted = false;
                return;
            }
            if (side == Side::buy) {
                grow(b.bids, change.price, change.add_shares);
            } else {
                grow(b.asks, change.price, change.add_shares);
            }
        }
    }

    // For errors found outside the book. A stock: a side byte not 'B'/'S'. The feed: a malformed
    // message, a truncated file, a sequence gap.
    void mark_untrusted(Locate locate) {
        if (locate == unbound_locate) [[unlikely]] {
            mark_feed_untrusted(); // no stock to blame
            return;
        }
        mutable_book(locate).trusted = false;
    }
    void mark_feed_untrusted() { feed_trusted_ = false; }

    // Queries. books_ has LOCATE_COUNT entries: every locate is in range.
    [[nodiscard]] Book const& book(Locate locate) const {
        return books_[std::to_underlying(locate)];
    }
    [[nodiscard]] std::optional<PriceLevel> best_bid(Locate locate) const {
        return best(book(locate).bids);
    }
    [[nodiscard]] std::optional<PriceLevel> best_ask(Locate locate) const {
        return best(book(locate).asks);
    }
    [[nodiscard]] bool feed_trusted() const { return feed_trusted_; }
    [[nodiscard]] std::size_t live_orders() const { return orders_.size(); }
    // The live order `ref`, if any, and all of them. For comparisons.
    [[nodiscard]] std::optional<Order> order(OrderReference ref) const {
        auto const it = orders_.find(ref);
        if (it == orders_.end()) {
            return std::nullopt;
        }
        return it->second;
    }
    [[nodiscard]] std::unordered_map<OrderReference, Order> const& orders() const {
        return orders_;
    }

private:
    Book& mutable_book(Locate locate) { return books_[std::to_underlying(locate)]; }

    // The level exists: the order being reduced is in it.
    template <typename Levels>
    static void reduce(Levels& levels, Price price, std::uint32_t removed, bool order_gone) {
        auto const it = levels.find(price);
        assert(it != levels.end() && "a live order always has its level");
        Level& level = it->second;
        level.total -= removed;
        if (order_gone) {
            --level.orders;
        }
        if (level.orders == 0) {
            levels.erase(it);
        }
    }

    template <typename Levels>
    static void grow(Levels& levels, Price price, Shares shares) {
        Level& level = levels[price]; // a new level starts at {0, 0}
        level.total += std::to_underlying(shares);
        ++level.orders;
    }

    template <typename Levels>
    static std::optional<PriceLevel> best(Levels const& levels) {
        if (levels.empty()) {
            return std::nullopt;
        }
        return PriceLevel{levels.begin()->first, levels.begin()->second};
    }

    std::unordered_map<OrderReference, Order> orders_;
    std::vector<Book> books_ = std::vector<Book>(LOCATE_COUNT); // indexed by locate
    bool feed_trusted_ = true;
};

} // namespace baseline

} // namespace itch::book
