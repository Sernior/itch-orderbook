// The fast book: OrderIndex (ref -> order) + LevelBook (price levels), with the oracle's rules.
//
// Same input as baseline::Books (apply(Change), mark_untrusted, mark_feed_untrusted) and the same
// answers: tests and itch_compare check it against the oracle after every message. All memory is
// taken at construction (BookConfig); a wrong configuration throws std::invalid_argument.
//
// Running out of room is not an error of the feed, so it is also recorded, to say why
// (exhausted(), with the codes of Exhausted):
// - order index at its limit: global (every stock's next order would be refused too), so the
//   feed is marked untrusted;
// - no room for a new level (growth arena full): local (only very deep sides need it), so only
//   the stock is marked untrusted.
// Both are handled out of the hot path (cold functions). In a complete system a single thread
// applies the messages and trades: it reads the trust before every decision and, on exhaustion,
// cancels its orders and reports; another machine decides a failover. No other thread runs.
//
// Design history, measurements and rejected alternatives: docs/book.md.
#pragma once

#include "itch/book.hpp"
#include "itch/book_config.hpp"
#include "itch/constants.hpp"
#include "itch/level_book.hpp"
#include "itch/order_index.hpp"
#include "itch/types.hpp"

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace itch::book {

// The book's own capacities that can run out; also indices of a bitset, since both can run out
// on the same day.
enum class Exhausted : std::uint8_t {
    orders = 0, // the order index reached order_limit: the feed is untrusted
    levels = 1, // a level growth arena was full: the stocks that needed it are untrusted
};

class FastBook {
public:
    explicit FastBook(BookConfig const& config = {})
        : orders_{{.capacity = config.order_capacity, .max_orders = config.order_limit}},
          levels_{config.levels_per_side, config.level_growth} {}

    // The rules of baseline::Books::apply.
    void apply(Change const& change) {
        if (change.locate == unbound_locate) [[unlikely]] {
            feed_trusted_ = false; // a book message always names a stock
            return;
        }
        Side side = change.side;

        if (change.remove_shares != Shares{0}) {
            std::size_t const pos = orders_.find(change.remove_ref);
            if (pos == OrderIndex::not_found) [[unlikely]] {
                untrust(change.locate);
                return;
            }
            Order const order = orders_.order(pos); // a copy: reduce() may erase the slot
            if (order.locate != change.locate) [[unlikely]] {
                untrust(change.locate);
                return;
            }
            if (change.remove_shares != all_shares && change.remove_shares > order.shares)
                [[unlikely]] {
                untrust(change.locate);
            }
            auto const [removed, gone] = orders_.reduce(pos, change.remove_shares);
            side = order.side;
            if (!levels_.remove(order.locate, order.side, order.price, removed, gone))
                [[unlikely]] {
                untrust(change.locate); // its level was refused earlier: untrusted already
            }
        }

        if (change.add_shares != Shares{0}) {
            OrderIndex::Insert const inserted = orders_.insert(
                change.add_ref, Order{change.add_shares, change.price, change.locate, side});
            if (inserted != OrderIndex::Insert::inserted) [[unlikely]] {
                refuse_order(change.locate, inserted);
                return;
            }
            if (!levels_.add(change.locate, side, change.price, change.add_shares)) [[unlikely]] {
                refuse_level(change.locate);
            }
        }
    }

    void mark_untrusted(Locate locate) {
        if (locate == unbound_locate) [[unlikely]] {
            feed_trusted_ = false; // no stock to blame
            return;
        }
        untrust(locate);
    }
    void mark_feed_untrusted() { feed_trusted_ = false; }

    // Asks for the order's slot ahead of time (see OrderIndex::prefetch).
    void prefetch(OrderReference ref) const noexcept { orders_.prefetch(ref); }
    void prefetch_sides(Locate locate) const noexcept { levels_.prefetch_sides(locate); }
    void prefetch_best(Locate locate) const noexcept { levels_.prefetch_best(locate); }

    [[nodiscard]] std::optional<Quote> best_bid(Locate locate) const {
        return levels_.best(locate, Side::buy);
    }
    [[nodiscard]] std::optional<Quote> best_ask(Locate locate) const {
        return levels_.best(locate, Side::sell);
    }
    [[nodiscard]] bool trusted(Locate locate) const {
        return !untrusted_[std::to_underlying(locate)];
    }
    [[nodiscard]] bool feed_trusted() const { return feed_trusted_; }
    // Whether `what` ran out: the cause is the book's own capacity, not the feed.
    [[nodiscard]] bool exhausted(Exhausted what) const {
        return exhausted_.test(std::to_underlying(what));
    }
    [[nodiscard]] std::size_t live_orders() const { return orders_.size(); }
    // The live order `ref`, if any. For tests and comparisons.
    [[nodiscard]] std::optional<Order> order(OrderReference ref) const {
        std::size_t const pos = orders_.find(ref);
        if (pos == OrderIndex::not_found) {
            return std::nullopt;
        }
        return orders_.order(pos);
    }
    [[nodiscard]] LevelBook const& levels() const { return levels_; }

private:
    void untrust(Locate locate) { untrusted_.set(std::to_underlying(locate)); }

    // A duplicate ref is an error of the feed on that stock; a full index is a global lack of
    // capacity.
    [[gnu::cold, gnu::noinline]] void refuse_order(Locate locate, OrderIndex::Insert why) {
        untrust(locate);
        if (why == OrderIndex::Insert::full) {
            exhausted_.set(std::to_underlying(Exhausted::orders));
            feed_trusted_ = false;
        }
    }
    [[gnu::cold, gnu::noinline]] void refuse_level(Locate locate) {
        exhausted_.set(std::to_underlying(Exhausted::levels));
        untrust(locate);
    }

    OrderIndex orders_;
    LevelBook levels_;
    std::bitset<LOCATE_COUNT> untrusted_;
    bool feed_trusted_ = true;
    std::bitset<2> exhausted_; // indexed by Exhausted
};

} // namespace itch::book
