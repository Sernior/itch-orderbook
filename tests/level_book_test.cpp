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
#include <utility>
#include <vector>

namespace {

using namespace itch;
using itch::book::Level;
using itch::book::LevelBook;
using itch::book::Quote;
using itch::book::Side;

constexpr Locate stock{13};

std::optional<Quote> quote(std::uint32_t price, std::uint64_t total, std::uint32_t orders) {
    return Quote{Price{price}, total, orders};
}

TEST(LevelBook, EmptySideHasNoBest) {
    LevelBook const book;
    EXPECT_EQ(book.best(stock, Side::buy), std::nullopt);
    EXPECT_EQ(book.best(stock, Side::sell), std::nullopt);
}

TEST(LevelBook, BestIsHighestBidAndLowestAsk) {
    LevelBook book;
    book.add(stock, Side::buy, Price{1'000'000}, Shares{10});
    book.add(stock, Side::buy, Price{1'000'100}, Shares{20});
    book.add(stock, Side::sell, Price{1'000'300}, Shares{30});
    book.add(stock, Side::sell, Price{1'000'200}, Shares{40});
    EXPECT_EQ(book.best(stock, Side::buy), quote(1'000'100, 20, 1));
    EXPECT_EQ(book.best(stock, Side::sell), quote(1'000'200, 40, 1));
}

TEST(LevelBook, SamePriceAddsUp) {
    LevelBook book;
    book.add(stock, Side::buy, Price{1'895'000}, Shares{100});
    book.add(stock, Side::buy, Price{1'895'000}, Shares{50});
    EXPECT_EQ(book.best(stock, Side::buy), quote(1'895'000, 150, 2));
    EXPECT_EQ(book.levels(stock, Side::buy).size(), 1U);
}

TEST(LevelBook, LastOrderGoneErasesTheLevel) {
    LevelBook book;
    book.add(stock, Side::sell, Price{1'896'000}, Shares{200});
    book.add(stock, Side::sell, Price{1'897'000}, Shares{100});
    book.remove(stock, Side::sell, Price{1'896'000}, 50, false); // partial: the order stays
    EXPECT_EQ(book.best(stock, Side::sell), quote(1'896'000, 150, 1));
    book.remove(stock, Side::sell, Price{1'896'000}, 150, true); // the order is gone
    EXPECT_EQ(book.best(stock, Side::sell), quote(1'897'000, 100, 1));
}

// The key covers every 32-bit price: 0 and the largest value sort right on both sides.
TEST(LevelBook, ExtremePrices) {
    LevelBook book;
    for (Side const side : {Side::buy, Side::sell}) {
        book.add(stock, side, Price{0}, Shares{1});
        book.add(stock, side, Price{0xFFFF'FFFF}, Shares{2});
    }
    EXPECT_EQ(book.best(stock, Side::buy), quote(0xFFFF'FFFF, 2, 1));
    EXPECT_EQ(book.best(stock, Side::sell), quote(0, 1, 1));
}

TEST(LevelBook, StocksAndSidesAreSeparate) {
    LevelBook book;
    book.add(stock, Side::buy, Price{100}, Shares{1});
    EXPECT_EQ(book.best(Locate{14}, Side::buy), std::nullopt);
    EXPECT_EQ(book.best(stock, Side::sell), std::nullopt);
}

// The prefetch hints read nothing they change, on empty and non-empty sides.
TEST(LevelBook, PrefetchChangesNothing) {
    LevelBook book;
    book.prefetch_sides(stock);
    book.prefetch_best(stock); // both sides empty
    book.add(stock, Side::buy, Price{1'895'000}, Shares{100});
    book.prefetch_sides(stock);
    book.prefetch_best(stock);
    EXPECT_EQ(book.best(stock, Side::buy), quote(1'895'000, 100, 1));
    EXPECT_EQ(book.best(stock, Side::sell), std::nullopt);
}

// The same random adds and removes on LevelBook and on std::map (the oracle's layout) must give
// the same levels. Prices span a few hundred values, so sides grow far past linear_steps and the
// binary search runs; one stock in eight gets prices from all of u32.
TEST(LevelBook, MatchesMapsOnRandomOperations) {
    std::mt19937_64 rng(20261118);
    LevelBook book(4);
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
            book.add(locate, side, Price{price}, Shares{shares});
            auto& agg = side == Side::buy ? model[s].bids[price] : model[s].asks[price];
            agg.first += shares;
            ++agg.second;
            live.push_back({locate, side, price, shares});
        } else { // remove part or all of a random live order
            std::size_t const o = rng() % live.size();
            Live& l = live[o];
            std::uint32_t const removed = static_cast<std::uint32_t>(rng() % l.shares) + 1;
            bool const gone = removed == l.shares;
            book.remove(l.locate, l.side, Price{l.price}, removed, gone);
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
