#include "itch/book.hpp"
#include "itch/level_book.hpp"
#include "itch/types.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

using namespace itch;
using itch::book::Level;
using itch::book::LevelBook;
using itch::book::Quote;
using itch::book::Side;

constexpr Locate stock{13};
// Small blocks, so the tests grow sides past them.
constexpr std::size_t per_side = 4;
constexpr std::size_t growth = std::size_t{1} << 20;

std::optional<Quote> quote(std::uint32_t price, std::uint64_t total, std::uint32_t orders) {
    return Quote{Price{price}, total, orders};
}

TEST(LevelBook, EmptySideHasNoBest) {
    LevelBook const book(per_side, growth);
    EXPECT_EQ(book.best(stock, Side::buy), std::nullopt);
    EXPECT_EQ(book.best(stock, Side::sell), std::nullopt);
}

TEST(LevelBook, BestIsHighestBidAndLowestAsk) {
    LevelBook book(per_side, growth);
    EXPECT_TRUE(book.add(stock, Side::buy, Price{1'000'000}, Shares{10}));
    EXPECT_TRUE(book.add(stock, Side::buy, Price{1'000'100}, Shares{20}));
    EXPECT_TRUE(book.add(stock, Side::sell, Price{1'000'300}, Shares{30}));
    EXPECT_TRUE(book.add(stock, Side::sell, Price{1'000'200}, Shares{40}));
    EXPECT_EQ(book.best(stock, Side::buy), quote(1'000'100, 20, 1));
    EXPECT_EQ(book.best(stock, Side::sell), quote(1'000'200, 40, 1));
}

TEST(LevelBook, SamePriceAddsUp) {
    LevelBook book(per_side, growth);
    EXPECT_TRUE(book.add(stock, Side::buy, Price{1'895'000}, Shares{100}));
    EXPECT_TRUE(book.add(stock, Side::buy, Price{1'895'000}, Shares{50}));
    EXPECT_EQ(book.best(stock, Side::buy), quote(1'895'000, 150, 2));
    EXPECT_EQ(book.levels(stock, Side::buy).size(), 1U);
    auto const level = book.level(stock, Side::buy, Price{1'895'000});
    ASSERT_TRUE(level.has_value());
    EXPECT_EQ(level.value_or(Level{}).total, 150U);
    EXPECT_EQ(level.value_or(Level{}).orders, 2U);
    EXPECT_EQ(book.level(stock, Side::buy, Price{1'894'000}), std::nullopt);
    EXPECT_EQ(book.level(stock, Side::sell, Price{1'895'000}), std::nullopt);
}

TEST(LevelBook, LastOrderGoneErasesTheLevel) {
    LevelBook book(per_side, growth);
    EXPECT_TRUE(book.add(stock, Side::sell, Price{1'896'000}, Shares{200}));
    EXPECT_TRUE(book.add(stock, Side::sell, Price{1'897'000}, Shares{100}));
    EXPECT_TRUE(book.remove(stock, Side::sell, Price{1'896'000}, 50, false)); // the order stays
    EXPECT_EQ(book.best(stock, Side::sell), quote(1'896'000, 150, 1));
    EXPECT_TRUE(book.remove(stock, Side::sell, Price{1'896'000}, 150, true)); // the order is gone
    EXPECT_EQ(book.best(stock, Side::sell), quote(1'897'000, 100, 1));
}

// The key covers every 32-bit price: 0 and the largest value sort right on both sides.
TEST(LevelBook, ExtremePrices) {
    LevelBook book(per_side, growth);
    for (Side const side : {Side::buy, Side::sell}) {
        EXPECT_TRUE(book.add(stock, side, Price{0}, Shares{1}));
        EXPECT_TRUE(book.add(stock, side, Price{0xFFFF'FFFF}, Shares{2}));
    }
    EXPECT_EQ(book.best(stock, Side::buy), quote(0xFFFF'FFFF, 2, 1));
    EXPECT_EQ(book.best(stock, Side::sell), quote(0, 1, 1));
}

TEST(LevelBook, StocksAndSidesAreSeparate) {
    LevelBook book(per_side, growth);
    EXPECT_TRUE(book.add(stock, Side::buy, Price{100}, Shares{1}));
    EXPECT_EQ(book.best(Locate{14}, Side::buy), std::nullopt);
    EXPECT_EQ(book.best(stock, Side::sell), std::nullopt);
}

// The prefetch hints read nothing they change, on empty and non-empty sides.
TEST(LevelBook, PrefetchChangesNothing) {
    LevelBook book(per_side, growth);
    book.prefetch_sides(stock);
    book.prefetch_best(stock); // both sides empty
    EXPECT_TRUE(book.add(stock, Side::buy, Price{1'895'000}, Shares{100}));
    book.prefetch_sides(stock);
    book.prefetch_best(stock);
    EXPECT_EQ(book.best(stock, Side::buy), quote(1'895'000, 100, 1));
    EXPECT_EQ(book.best(stock, Side::sell), std::nullopt);
}

// A side past its fixed block moves to the growth arena: block 4, then 8, then 16.
TEST(LevelBook, GrowsPastItsBlock) {
    LevelBook book(per_side, growth);
    for (std::uint32_t p = 0; p < 10; ++p) {
        EXPECT_TRUE(book.add(stock, Side::buy, Price{(p * 7) % 10}, Shares{p + 1})); // any order
    }
    auto const got = book.levels(stock, Side::buy);
    ASSERT_EQ(got.size(), 10U);
    for (std::uint32_t p = 0; p < 10; ++p) {
        EXPECT_EQ(LevelBook::price_of(Side::buy, got[p].key), Price{p}); // best (9) last
    }
    EXPECT_EQ(book.growth_used(), 8U + 16U);
    EXPECT_EQ(book.best(stock, Side::sell), std::nullopt); // the other side is untouched
}

// With no room left, a new level is refused and nothing changes; existing levels still work, and
// removing at a price with no level says so.
// A wrong configuration (it comes from outside) throws, in Release too.
TEST(LevelBook, WrongSizeThrows) {
    EXPECT_THROW(LevelBook(0, growth), std::invalid_argument);
    EXPECT_THROW(LevelBook(per_side, std::size_t{1} << 32), std::invalid_argument);
}

TEST(LevelBook, FullArenaRefusesNewLevels) {
    LevelBook book(2, 4); // fixed block 2, growth room for one block of 4
    for (std::uint32_t p = 1; p <= 4; ++p) {
        EXPECT_TRUE(book.add(stock, Side::sell, Price{p}, Shares{10}));
    }
    EXPECT_EQ(book.growth_used(), 4U);
    EXPECT_FALSE(book.add(stock, Side::sell, Price{5}, Shares{10})); // needs a block of 8
    EXPECT_EQ(book.levels(stock, Side::sell).size(), 4U);
    EXPECT_TRUE(book.add(stock, Side::sell, Price{1}, Shares{5})); // an existing level
    EXPECT_EQ(book.best(stock, Side::sell), quote(1, 15, 2));
    EXPECT_FALSE(book.remove(stock, Side::sell, Price{5}, 10, true));
    EXPECT_TRUE(book.add(Locate{14}, Side::sell, Price{5}, Shares{10})); // other sides: own blocks
}

// The same random adds and removes on LevelBook and on std::map (the oracle's layout) must give
// the same levels. Prices span a few hundred values, so sides grow far past linear_steps and the
// binary search runs; one stock in eight gets prices from all of u32.
TEST(LevelBook, MatchesMapsOnRandomOperations) {
    std::mt19937_64 rng(20261118);
    LevelBook book(per_side, growth);
    struct Model {
        std::map<std::uint32_t, std::pair<std::uint64_t, std::uint32_t>, std::greater<>> bids;
        std::map<std::uint32_t, std::pair<std::uint64_t, std::uint32_t>> asks;
    };
    std::vector<Model> model(8);
    struct Live { Locate locate; Side side; std::uint32_t price; std::uint32_t shares; };
    std::vector<Live> live; // the orders, so removes hit existing levels

    auto check = [&](std::size_t s) {
        Locate const locate{static_cast<std::uint16_t>(s + 1)};
        auto const compare = [&](Side side, auto const& levels) {
            auto const got = book.levels(locate, side);
            ASSERT_EQ(got.size(), levels.size());
            std::size_t i = got.size(); // got is best last, the maps are best first
            for (auto const& [price, agg] : levels) {
                --i;
                ASSERT_EQ(LevelBook::price_of(side, got[i].key), Price{price});
                ASSERT_EQ(got[i].total, agg.first);
                ASSERT_EQ(got[i].orders, agg.second);
            }
        };
        compare(Side::buy, model[s].bids);
        compare(Side::sell, model[s].asks);
    };

    for (int step = 0; step < 1'000'000; ++step) {
        if (live.empty() || rng() % 5 < 3) { // add
            std::size_t const s = rng() % model.size();
            Side const side = rng() % 2 == 0 ? Side::buy : Side::sell;
            std::uint32_t const price =
                s == 0 ? static_cast<std::uint32_t>(rng())
                       : 1'000'000 + static_cast<std::uint32_t>(rng() % 400);
            std::uint32_t const shares = static_cast<std::uint32_t>(rng() % 1000) + 1;
            Locate const locate{static_cast<std::uint16_t>(s + 1)};
            ASSERT_TRUE(book.add(locate, side, Price{price}, Shares{shares}));
            auto& agg = side == Side::buy ? model[s].bids[price] : model[s].asks[price];
            agg.first += shares;
            ++agg.second;
            live.push_back({locate, side, price, shares});
        } else { // remove part or all of a random live order
            std::size_t const o = rng() % live.size();
            Live& l = live[o];
            std::uint32_t const removed = static_cast<std::uint32_t>(rng() % l.shares) + 1;
            bool const gone = removed == l.shares;
            ASSERT_TRUE(book.remove(l.locate, l.side, Price{l.price}, removed, gone));
            std::size_t const s = std::to_underlying(l.locate) - 1U;
            auto erase = [&](auto& levels) {
                auto it = levels.find(l.price);
                it->second.first -= removed;
                if (gone && --it->second.second == 0) {
                    levels.erase(it);
                }
            };
            if (l.side == Side::buy) {
                erase(model[s].bids);
            } else {
                erase(model[s].asks);
            }
            l.shares -= removed;
            if (gone) {
                live[o] = live.back();
                live.pop_back();
            }
        }
        if (step % 50'000 == 0) {
            for (std::size_t s = 0; s < model.size(); ++s) {
                check(s);
            }
        }
    }
    for (std::size_t s = 0; s < model.size(); ++s) {
        check(s);
    }
}

} // namespace
