// The fast book: OrderIndex (ref -> order) + LevelBook (price levels), with the oracle's rules.
//
// Same input as baseline::Books (apply(Change), mark_untrusted, mark_feed_untrusted) and the same
// answers: tests and itch_compare check it against the oracle after every message. Memory is
// reserved before the open: the order index at construction (BookConfig), the levels of a stock
// at its R message (reserve(), called by the Translator).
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
#include <optional>
#include <utility>

namespace itch::book {

class FastBook {
public:
    explicit FastBook(BookConfig const& config = {})
        : orders_{config.order_capacity}, levels_{config.levels_per_side} {}

    void reserve(Locate locate) { levels_.reserve(locate); }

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
            Order& order = orders_.order(pos);
            if (order.locate != change.locate) [[unlikely]] {
                untrust(change.locate);
                return;
            }
            if (change.remove_shares != all_shares && change.remove_shares > order.shares)
                [[unlikely]] {
                untrust(change.locate);
            }
            auto const removed = std::min(std::to_underlying(change.remove_shares),
                                          std::to_underlying(order.shares));
            order.shares = Shares{std::to_underlying(order.shares) - removed};
            bool const gone = order.shares == Shares{0};
            side = order.side;
            levels_.remove(order.locate, order.side, order.price, removed, gone);
            if (gone) {
                orders_.erase(pos);
            }
        }

        if (change.add_shares != Shares{0}) {
            if (!orders_.insert(change.add_ref,
                                Order{change.add_shares, change.price, change.locate, side}))
                [[unlikely]] {
                untrust(change.locate);
                return;
            }
            levels_.add(change.locate, side, change.price, change.add_shares);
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
    [[nodiscard]] std::size_t live_orders() const { return orders_.size(); }
    [[nodiscard]] LevelBook const& levels() const { return levels_; }

private:
    void untrust(Locate locate) { untrusted_.set(std::to_underlying(locate)); }

    OrderIndex orders_;
    LevelBook levels_;
    std::bitset<LOCATE_COUNT> untrusted_;
    bool feed_trusted_ = true;
};

} // namespace itch::book
