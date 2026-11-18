// Cost of the whole book inside the real pipeline, over a whole day: framer -> parse ->
// Translator -> book. Input: all of $ITCH_FILE (replay.hpp), mapped before timing. One iteration
// is the whole day; run with --benchmark_repetitions for spread.
// - BM_Oracle: baseline::Books (std::map levels, std::unordered_map orders).
// - BM_Fast: FastBook (OrderIndex + LevelBook), memory reserved as in BookConfig.
// - BM_FastPrefetch/d: FastBook, with each message's order slots prefetched d messages ahead.
// The counters (live orders, feed trust) must match; itch_compare checks every message.
#include "replay.hpp"

#include "itch/book.hpp"
#include "itch/fast_book.hpp"
#include "itch/types.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>

#include <benchmark/benchmark.h>

namespace {

template <typename Book, bool TwoStages = false>
void BM_Day(benchmark::State& state) {
    auto const in = itch::bench::input();
    if (in.empty()) {
        state.SkipWithError("set ITCH_FILE to an ITCH 5.0 file");
        return;
    }
    auto const distance = static_cast<std::size_t>(state.range(0));
    for (auto _ : state) {
        state.PauseTiming(); // building the book (and zeroing the order index) is not timed
        auto book = std::make_unique<Book>();
        state.ResumeTiming();
        std::int64_t n = 0;
        if constexpr (requires(Book const& b) { b.prefetch(itch::OrderReference{}); }) {
            if (distance == 0) {
                n = itch::bench::run(in, *book);
            } else if constexpr (TwoStages) {
                n = itch::bench::run_ahead2(in, *book, distance);
            } else {
                n = itch::bench::run_ahead(in, *book, distance);
            }
        } else {
            n = itch::bench::run(in, *book); // no prefetch(): the oracle
        }
        state.SetItemsProcessed(n);
        state.counters["ns_per_msg"] = benchmark::Counter(
            static_cast<double>(n), benchmark::Counter::kIsIterationInvariantRate |
                                        benchmark::Counter::kInvert);
        state.PauseTiming();
        state.counters["live"] = static_cast<double>(book->live_orders());
        state.counters["feed_trusted"] = book->feed_trusted() ? 1 : 0;
        book.reset();
        state.ResumeTiming();
    }
}

void BM_Oracle(benchmark::State& state) { BM_Day<itch::book::baseline::Books>(state); }
void BM_Fast(benchmark::State& state) { BM_Day<itch::book::FastBook>(state); }
void BM_FastPrefetch(benchmark::State& state) { BM_Day<itch::book::FastBook>(state); }
void BM_FastPrefetch2(benchmark::State& state) { BM_Day<itch::book::FastBook, true>(state); }

} // namespace

BENCHMARK(BM_Oracle)->Arg(0)->Iterations(1)->Unit(benchmark::kSecond);
BENCHMARK(BM_Fast)->Arg(0)->Iterations(1)->Unit(benchmark::kSecond);
// The argument is the prefetch distance d. The sweep finds the best d on this machine; the value
// the book uses is BookConfig::prefetch_distance.
BENCHMARK(BM_FastPrefetch)
    ->Arg(4)
    ->Arg(8)
    ->Arg(16)
    ->Arg(24)
    ->Iterations(1)
    ->Unit(benchmark::kSecond);
BENCHMARK(BM_FastPrefetch2)
    ->Arg(8)
    ->Arg(16)
    ->Arg(24)
    ->Iterations(1)
    ->Unit(benchmark::kSecond);
