// Price levels of the fast book: for each stock and side, a vector of levels sorted by key, the
// best level at the back.
//
// - A level is only its aggregates: key, number of orders, total shares (16 bytes, 4 per cache
//   line). Orders find their level by (locate, side, price): the price is kept in the Order.
// - key = price for bids, ~price for asks. Ascending keys then put the highest bid and the lowest
//   ask both at the back, so both sides share one comparison and one code path, without branches
//   on the side and for every 32-bit price.
// - Search from the back: most adds and removes happen near the best price. After `linear_steps`
//   levels the search turns binary, so a deep level costs O(log n) to find; inserting or erasing
//   it moves the levels behind it (correct, and rare near the best).
// - reserve(locate) gives both sides of a stock their initial capacity: call it before the open
//   (at the stock's R message) so no message pays an allocation. A side may still grow past it.
//
// Design history, measurements and rejected alternatives: docs/book.md.
#pragma once

#include "itch/book.hpp"
#include "itch/constants.hpp"
#include "itch/types.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace itch::book {

struct Level {
    std::uint32_t key; // price for bids, ~price for asks
    std::uint32_t orders;
    std::uint64_t total; // 64 bits: the orders at one price can add up to more than 2^32 shares
};
static_assert(sizeof(Level) == 16);

// The best level of a side, as the queries return it.
struct Quote {
    Price price;
    std::uint64_t total;
    std::uint32_t orders;
    bool operator==(Quote const&) const = default;
};

class LevelBook {
public:
    static constexpr std::size_t linear_steps = 8; // one cache line of levels

    explicit LevelBook(std::size_t levels_per_side = 256) : levels_per_side_{levels_per_side} {}

    void reserve(Locate locate) {
        for (auto& side : books_[std::to_underlying(locate)]) {
            side.reserve(levels_per_side_);
        }
    }

    // One more order of `shares` at `price`: the level is created if missing.
    void add(Locate locate, Side side, Price price, Shares shares) {
        std::vector<Level>& levels = side_of(locate, side);
        std::uint32_t const k = key(side, price);
        auto const [pos, found] = position(levels, k);
        if (found) {
            Level& level = levels[pos];
            ++level.orders;
            level.total += std::to_underlying(shares);
        } else {
            levels.insert(levels.begin() + static_cast<std::ptrdiff_t>(pos),
                          Level{k, 1, std::to_underlying(shares)});
        }
    }

    // `removed` shares leave the level at `price`; if `order_gone`, so does one order, and the
    // level is erased when its last order goes. Precondition: the level exists (a live order is
    // in it).
    void remove(Locate locate, Side side, Price price, std::uint32_t removed, bool order_gone) {
        std::vector<Level>& levels = side_of(locate, side);
        auto const [pos, found] = position(levels, key(side, price));
        assert(found && "a live order always has its level");
        Level& level = levels[pos];
        level.total -= removed;
        if (order_gone && --level.orders == 0) {
            levels.erase(levels.begin() + static_cast<std::ptrdiff_t>(pos));
        }
    }

    [[nodiscard]] std::optional<Quote> best(Locate locate, Side side) const {
        auto const& levels = books_[std::to_underlying(locate)][std::to_underlying(side)];
        if (levels.empty()) {
            return std::nullopt;
        }
        Level const& b = levels.back();
        return Quote{price_of(side, b.key), b.total, b.orders};
    }

    // Prefetch, stage 1: the two vector headers of a stock (data pointer and size of each side).
    // Their address depends only on the locate, so nothing is read.
    void prefetch_sides(Locate locate) const noexcept {
        prefetch_line(&books_[std::to_underlying(locate)]);
    }
    // Prefetch, stage 2: the best end of both sides. Reads the headers, so call it after stage 1
    // had time to bring them in.
    // No branch on an empty side: it prefetches the start of the (empty) buffer instead, a useless
    // but harmless request (a prefetch never faults, even on a null pointer).
    void prefetch_best(Locate locate) const noexcept {
        for (auto const& levels : books_[std::to_underlying(locate)]) {
            std::size_t const n = levels.size();
            prefetch_line(levels.data() + (n == 0 ? 0 : n - 1));
        }
    }

    // Every level of a side, best last. For tests and comparisons.
    [[nodiscard]] std::span<Level const> levels(Locate locate, Side side) const {
        return books_[std::to_underlying(locate)][std::to_underlying(side)];
    }

    [[nodiscard]] static std::uint32_t key(Side side, Price price) noexcept {
        return std::to_underlying(price) ^ mask(side);
    }
    [[nodiscard]] static Price price_of(Side side, std::uint32_t key) noexcept {
        return Price{key ^ mask(side)};
    }

private:
    template <typename T>
    static void prefetch_line(T const* p) noexcept {
#if defined(__x86_64__)
        asm volatile("prefetcht0 %0" : : "m"(*p)); // see OrderIndex::prefetch
#else
        __builtin_prefetch(p);
#endif
    }

    static std::uint32_t mask(Side side) noexcept {
        return 0U - static_cast<std::uint32_t>(std::to_underlying(side)); // buy 0, sell all ones
    }

    std::vector<Level>& side_of(Locate locate, Side side) {
        return books_[std::to_underlying(locate)][std::to_underlying(side)];
    }

    struct Position {
        std::size_t index; // of the level if found, else where it would be inserted
        bool found;
    };

    // Linear from the back for linear_steps levels, then binary on the rest.
    static Position position(std::vector<Level> const& levels, std::uint32_t k) {
        std::size_t i = levels.size();
        std::size_t const stop = i > linear_steps ? i - linear_steps : 0;
        while (i > stop && levels[i - 1].key > k) {
            --i;
        }
        if (i > stop) { // stopped on a level with key <= k
            return levels[i - 1].key == k ? Position{i - 1, true} : Position{i, false};
        }
        // All of [stop, size) are above k: search [0, stop).
        auto const first = levels.begin();
        auto const it = std::lower_bound(first, first + static_cast<std::ptrdiff_t>(stop), k,
                                         [](Level const& l, std::uint32_t v) { return l.key < v; });
        auto const index = static_cast<std::size_t>(it - first);
        return Position{index, index < stop && it->key == k};
    }

    std::size_t levels_per_side_;
    std::vector<std::array<std::vector<Level>, 2>> books_ =
        std::vector<std::array<std::vector<Level>, 2>>(LOCATE_COUNT); // by locate, then side
};

} // namespace itch::book
