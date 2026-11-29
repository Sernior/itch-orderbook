// Price levels of the fast book: for each stock and side, the levels sorted by key in a block of
// memory taken at construction, the best level at the back.
//
// - A level is only its aggregates: key, number of orders, total shares (16 bytes, 4 per cache
//   line). Orders find their level by (locate, side, price): the price is kept in the Order.
// - key = price for bids, ~price for asks. Ascending keys then put the highest bid and the lowest
//   ask both at the back, so both sides share one comparison and one code path, without branches
//   on the side and for every 32-bit price.
// - Search from the back: most adds and removes happen near the best price. After `linear_steps`
//   levels the search turns binary, so a deep level costs O(log n) to find; inserting or erasing
//   it moves the levels behind it (correct, and rare near the best).
// - No heap. All memory is taken and touched at construction, in HugeArrays: every side of every
//   possible stock (LOCATE_COUNT, a limit of the spec) has a fixed block of `levels_per_side`
//   levels, and a side that fills its block moves to one twice as large taken from a second,
//   growth arena (the old block is not reused). The spec sets no limit on levels per side, so
//   the growth arena can run out: add() then refuses the level and returns false, and the caller
//   marks the stock untrusted. Its size comes from configuration; a wrong configuration throws
//   std::invalid_argument at construction.
//
// Design history, measurements and rejected alternatives: docs/book.md.
#pragma once

#include "itch/book.hpp"
#include "itch/constants.hpp"
#include "itch/huge_array.hpp"
#include "itch/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>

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

    // levels_per_side: the fixed block of each side (at least 1). growth_levels: the growth
    // arena. Both in levels (16 bytes each), both below 2^32.
    LevelBook(std::size_t levels_per_side, std::size_t growth_levels)
        : fixed_(fixed_levels(levels_per_side, growth_levels)), growth_(growth_levels),
          sides_(LOCATE_COUNT * 2) {
        for (std::size_t i = 0; i < sides_.size(); ++i) {
            sides_[i] = SideLevels{fixed_.data() + (i * levels_per_side), 0,
                                   static_cast<std::uint32_t>(levels_per_side)};
        }
    }

    // One more order of `shares` at `price`: the level is created if missing. False if a new
    // level was needed and the side is full and the growth arena has no room: nothing changes.
    [[nodiscard]] bool add(Locate locate, Side side, Price price, Shares shares) {
        SideLevels& s = side_of(locate, side);
        std::uint32_t const k = key(side, price);
        auto const [pos, found] = position(s, k);
        if (found) {
            Level& level = s.data[pos];
            ++level.orders;
            level.total += std::to_underlying(shares);
            return true;
        }
        if (s.size == s.capacity && !grow(s)) [[unlikely]] {
            return false;
        }
        Level* const end = s.data + s.size;
        std::copy_backward(s.data + pos, end, end + 1); // one place towards the back
        s.data[pos] = Level{k, 1, std::to_underlying(shares)};
        ++s.size;
        return true;
    }

    // `removed` shares leave the level at `price`; if `order_gone`, so does one order, and the
    // level is erased when its last order goes. False if there is no level at `price`: a live
    // order always has its level, unless add() refused it (the stock is untrusted then).
    // always_inline: otherwise Clang 18 does not inline it into FastBook::apply (estimated cost
    // 290, threshold 250: -Rpass-missed=inline), 0.3-1.2 ns per message slower (2026-11-22).
    [[nodiscard, gnu::always_inline]] bool remove(Locate locate, Side side, Price price,
                                                  std::uint32_t removed, bool order_gone) {
        SideLevels& s = side_of(locate, side);
        auto const [pos, found] = position(s, key(side, price));
        if (!found) [[unlikely]] {
            return false;
        }
        Level& level = s.data[pos];
        level.total -= removed;
        if (order_gone && --level.orders == 0) {
            std::copy(s.data + pos + 1, s.data + s.size, s.data + pos); // one place forward
            --s.size;
        }
        return true;
    }

    [[nodiscard]] std::optional<Quote> best(Locate locate, Side side) const {
        SideLevels const& s = sides_[index(locate, side)];
        if (s.size == 0) {
            return std::nullopt;
        }
        Level const& b = s.data[s.size - 1];
        return Quote{price_of(side, b.key), b.total, b.orders};
    }

    // Prefetch, stage 1: the two headers of a stock (32 bytes, never across two cache lines).
    // Their address depends only on the locate, so nothing is read.
    void prefetch_sides(Locate locate) const noexcept {
        prefetch_line(&sides_[index(locate, Side::buy)]);
    }
    // Prefetch, stage 2: the best end of both sides. Reads the headers, so call it after stage 1
    // had time to bring them in.
    // No branch on an empty side: it prefetches the start of the (empty) block instead, a useless
    // but harmless request.
    void prefetch_best(Locate locate) const noexcept {
        for (Side const side : {Side::buy, Side::sell}) {
            SideLevels const& s = sides_[index(locate, side)];
            prefetch_line(s.data + (s.size == 0 ? 0 : s.size - 1));
        }
    }

    // The level at `price` on a side, if any. For tests and comparisons.
    [[nodiscard]] std::optional<Level> level(Locate locate, Side side, Price price) const {
        SideLevels const& s = sides_[index(locate, side)];
        auto const [pos, found] = position(s, key(side, price));
        if (!found) {
            return std::nullopt;
        }
        return s.data[pos];
    }

    // Every level of a side, best last. For tests and comparisons.
    [[nodiscard]] std::span<Level const> levels(Locate locate, Side side) const {
        SideLevels const& s = sides_[index(locate, side)];
        return {s.data, s.size};
    }

    // Levels of the growth arena taken so far, and its size.
    [[nodiscard]] std::size_t growth_used() const noexcept { return growth_used_; }
    [[nodiscard]] std::size_t growth_capacity() const noexcept { return growth_.size(); }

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

    // The levels of one side: a block in fixed_ or in growth_, best last. Trivially copyable,
    // so the headers live in a HugeArray too.
    struct SideLevels {
        Level* data;
        std::uint32_t size;
        std::uint32_t capacity;
    };
    static_assert(sizeof(SideLevels) == 16);

    // Both sides of a stock are next to each other: 32 bytes, aligned to 32.
    static std::size_t index(Locate locate, Side side) noexcept {
        return (std::size_t{std::to_underlying(locate)} * 2) + std::to_underlying(side);
    }
    SideLevels& side_of(Locate locate, Side side) { return sides_[index(locate, side)]; }

    // The size of fixed_; throws if the configuration is wrong (it comes from outside).
    static std::size_t fixed_levels(std::size_t levels_per_side, std::size_t growth_levels) {
        if (levels_per_side == 0 || levels_per_side > UINT32_MAX ||
            growth_levels > UINT32_MAX) {
            throw std::invalid_argument(
                "LevelBook: levels_per_side must be 1 to 2^32 - 1, growth_levels below 2^32");
        }
        return LOCATE_COUNT * 2 * levels_per_side;
    }

    // Moves a full side to a block twice as large from the growth arena. False if there is no
    // room: nothing changes.
    bool grow(SideLevels& s) {
        std::size_t const capacity = std::size_t{s.capacity} * 2;
        if (capacity > growth_.size() - growth_used_) {
            return false;
        }
        Level* const block = growth_.data() + growth_used_;
        growth_used_ += capacity;
        std::copy(s.data, s.data + s.size, block);
        s.data = block;
        s.capacity = static_cast<std::uint32_t>(capacity);
        return true;
    }

    struct Position {
        std::size_t index; // of the level if found, else where it would be inserted
        bool found;
    };

    // Linear from the back for linear_steps levels, then binary on the rest.
    static Position position(SideLevels const& s, std::uint32_t k) {
        Level const* const levels = s.data;
        std::size_t i = s.size;
        std::size_t const stop = i > linear_steps ? i - linear_steps : 0;
        while (i > stop && levels[i - 1].key > k) {
            --i;
        }
        if (i > stop) { // stopped on a level with key <= k
            return levels[i - 1].key == k ? Position{i - 1, true} : Position{i, false};
        }
        // All of [stop, size) are above k: search [0, stop).
        Level const* const it = std::lower_bound(
            levels, levels + stop, k, [](Level const& l, std::uint32_t v) { return l.key < v; });
        auto const index = static_cast<std::size_t>(it - levels);
        return Position{index, index < stop && it->key == k};
    }

    HugeArray<Level> fixed_;      // LOCATE_COUNT * 2 blocks of levels_per_side
    HugeArray<Level> growth_;     // blocks of sides past their fixed block, taken in order
    std::size_t growth_used_ = 0; // levels of growth_ taken
    HugeArray<SideLevels> sides_; // by locate, then side
};

} // namespace itch::book
