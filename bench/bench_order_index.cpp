// Cost of the order index inside the real pipeline, over a whole day.
// Input: all of $ITCH_FILE (replay.hpp), mapped before timing. One iteration is the
// whole day; run with --benchmark_repetitions for spread.
// The book keeps orders only (no levels) and applies each Change with the oracle's rules, so the
// variants differ only in the index:
// - BM_Std: std::unordered_map, the oracle's container.
// - BM_Fast: OrderIndex.
// - BM_FastPrefetch/d: OrderIndex, with each message's slots prefetched d messages ahead.
// Every variant reports the same counters (inserted, removed, live); they must match.
#include "replay.hpp"

#include "itch/book.hpp"
#include "itch/book_config.hpp"
#include "itch/order_index.hpp"
#include "itch/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <utility>

#include <benchmark/benchmark.h>

namespace {

using namespace itch;
using itch::book::Change;
using itch::book::Order;
using itch::book::OrderIndex;
using itch::book::Side;

// Capacity and limit of OrderIndex: the book configuration (see book_config.hpp).
constexpr std::size_t kCapacity = itch::book::BookConfig{}.order_capacity;
constexpr std::size_t kLimit = itch::book::BookConfig{}.order_limit;

// The two indexes behind one small interface: find() gives a handle, valid() tests it.
struct StdOrders {
    std::unordered_map<OrderReference, Order> map;
    using Handle = std::unordered_map<OrderReference, Order>::iterator;
    Handle find(OrderReference ref) { return map.find(ref); }
    bool valid(Handle h) const { return h != map.end(); }
    static Order const& order(Handle h) { return h->second; }
    // Removes up to n shares, erasing the order when none are left; returns what was removed.
    std::uint32_t reduce(Handle h, std::uint32_t n) {
        std::uint32_t const had = std::to_underlying(h->second.shares);
        std::uint32_t const removed = std::min(n, had);
        h->second.shares = Shares{had - removed};
        if (removed == had) {
            map.erase(h);
        }
        return removed;
    }
    bool insert(OrderReference ref, Order const& o) { return map.try_emplace(ref, o).second; }
    void prefetch(OrderReference /*ref*/) const {}
    [[nodiscard]] std::size_t size() const { return map.size(); }
};

struct FastOrders {
    OrderIndex index{{.capacity = kCapacity, .max_orders = kLimit}};
    using Handle = std::size_t;
    [[nodiscard]] Handle find(OrderReference ref) const { return index.find(ref); }
    static bool valid(Handle h) { return h != OrderIndex::not_found; }
    [[nodiscard]] Order const& order(Handle h) const { return index.order(h); }
    std::uint32_t reduce(Handle h, std::uint32_t n) { return index.reduce(h, Shares{n}).removed; }
    bool insert(OrderReference ref, Order const& o) {
        return index.insert(ref, o) == OrderIndex::Insert::inserted;
    }
    void prefetch(OrderReference ref) const { index.prefetch(ref); }
    [[nodiscard]] std::size_t size() const { return index.size(); }
};

// baseline::Books::apply without the levels.
template <typename Orders>
class OrdersOnly {
public:
    void apply(Change const& change) {
        if (change.locate == unbound_locate) [[unlikely]] {
            ++errors_;
            return;
        }
        Side side = change.side;
        if (change.remove_shares != Shares{0}) {
            auto const h = orders_.find(change.remove_ref);
            if (!orders_.valid(h) || orders_.order(h).locate != change.locate) [[unlikely]] {
                ++errors_;
                return;
            }
            side = orders_.order(h).side; // read before reduce(), which may erase the order
            removed_ += orders_.reduce(h, std::to_underlying(change.remove_shares));
        }
        if (change.add_shares != Shares{0}) {
            Order const order{change.add_shares, change.price, change.locate, side};
            if (!orders_.insert(change.add_ref, order)) [[unlikely]] {
                ++errors_;
                return;
            }
            ++inserted_;
        }
    }
    void mark_untrusted(Locate /*locate*/) { ++errors_; }
    void mark_feed_untrusted() { ++errors_; }
    void prefetch(OrderReference ref) const { orders_.prefetch(ref); }

    void report(benchmark::State& state) const {
        state.counters["inserted"] = static_cast<double>(inserted_);
        state.counters["removed"] = static_cast<double>(removed_);
        state.counters["live"] = static_cast<double>(orders_.size());
        state.counters["errors"] = static_cast<double>(errors_);
    }

private:
    Orders orders_;
    std::uint64_t inserted_ = 0;
    std::uint64_t removed_ = 0;
    std::uint64_t errors_ = 0;
};

template <typename Orders>
void BM_Day(benchmark::State& state) {
    auto const in = itch::bench::input();
    if (in.empty()) {
        state.SkipWithError("set ITCH_FILE to an ITCH 5.0 file");
        return;
    }
    auto const distance = static_cast<std::size_t>(state.range(0));
    for (auto _ : state) {
        state.PauseTiming(); // building the index (and zeroing kCapacity slots) is not timed
        auto book = std::make_unique<OrdersOnly<Orders>>();
        state.ResumeTiming();
        std::int64_t const n = distance == 0 ? itch::bench::run(in, *book)
                                             : itch::bench::run_ahead(in, *book, distance);
        state.SetItemsProcessed(n);
        state.counters["ns_per_msg"] = benchmark::Counter(
            static_cast<double>(n), benchmark::Counter::kIsIterationInvariantRate |
                                        benchmark::Counter::kInvert);
        state.PauseTiming();
        book->report(state);
        book.reset();
        state.ResumeTiming();
    }
}

void BM_Std(benchmark::State& state) { BM_Day<StdOrders>(state); }
void BM_Fast(benchmark::State& state) { BM_Day<FastOrders>(state); }
void BM_FastPrefetch(benchmark::State& state) { BM_Day<FastOrders>(state); }

} // namespace

BENCHMARK(BM_Std)->Arg(0)->Iterations(1)->Unit(benchmark::kSecond);
BENCHMARK(BM_Fast)->Arg(0)->Iterations(1)->Unit(benchmark::kSecond);
BENCHMARK(BM_FastPrefetch)
    ->Arg(1)
    ->Arg(4)
    ->Arg(16)
    ->Arg(32)
    ->Iterations(1)
    ->Unit(benchmark::kSecond);
