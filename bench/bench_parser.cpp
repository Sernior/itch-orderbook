// Cost of parse() on top of the framer, over the same bytes.
// Input: the first 256 MiB of $ITCH_FILE, copied into RAM before timing.
// - BM_FramerOnly: messages() and a count by type byte (as BM_MessagesRangeFor).
// - BM_ParseCount: parse() with a handler that only counts calls: dispatch and length checks.
// - BM_ParseFields: parse() with a handler that reads the book's fields, so the decoders'
//   loads cannot be dropped as unused.
#include "itch/framer.hpp"
#include "itch/messages.hpp"
#include "itch/parser.hpp"
#include "itch/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <span>
#include <utility>
#include <vector>

#include <benchmark/benchmark.h>

namespace {

using namespace itch;
using namespace itch::parser;

constexpr std::size_t kInputBytes = 256u << 20;

std::vector<std::byte> const& input() {
    static std::vector<std::byte> const data = [] {
        std::vector<std::byte> buf;
        char const* path = std::getenv("ITCH_FILE");
        if (path == nullptr) {
            return buf;
        }
        if (std::FILE* f = std::fopen(path, "rb")) {
            buf.resize(kInputBytes);
            buf.resize(std::fread(buf.data(), 1, buf.size(), f));
            std::fclose(f);
        }
        return buf;
    }();
    return data;
}

std::int64_t message_count(std::span<std::byte const> in) {
    return static_cast<std::int64_t>(std::ranges::distance(framer::messages(in)));
}

using Counts = std::array<std::uint64_t, 256>;

// Counts each outcome in its own place: decoded messages by type, other types by type, malformed
// and unknown apart. If every outcome did the same thing, the compiler could drop the switch and
// the length checks (Clang does), and the benchmark would measure nothing.
struct CountHandler {
    Counts decoded{};
    Counts other{};
    std::uint64_t malformed = 0;
    std::uint64_t unknown = 0;
    void seen(Header const& h) { ++decoded[std::to_underlying(h.type)]; }
    void on_add_order(AddOrder const& m) { seen(m.header); }
    void on_add_order_with_mpid(AddOrderWithMPID const& m) { seen(m.header); }
    void on_stock_directory(StockDirectory const& m) { seen(m.header); }
    void on_order_executed(OrderExecuted const& m) { seen(m.header); }
    void on_order_executed_with_price(OrderExecutedWithPrice const& m) { seen(m.header); }
    void on_order_cancel(OrderCancel const& m) { seen(m.header); }
    void on_order_delete(OrderDelete const& m) { seen(m.header); }
    void on_order_replace(OrderReplace const& m) { seen(m.header); }
    void on_system_event(SystemEvent const& m) { seen(m.header); }
    void on_stock_trading_action(StockTradingAction const& m) { seen(m.header); }
    void on_trade(Trade const& m) { seen(m.header); }
    void on_cross_trade(CrossTrade const& m) { seen(m.header); }
    void on_other(MessageType type, std::span<std::byte const> /*msg*/) {
        ++other[std::to_underlying(type)];
    }
    void on_malformed(MessageType /*type*/, std::span<std::byte const> /*msg*/) { ++malformed; }
    void on_unknown(MessageType /*type*/, std::span<std::byte const> /*msg*/) { ++unknown; }
};

// Reads the fields a book needs (locate, order reference, side, shares, price) and folds them
// into a checksum, so every decoder's loads stay.
struct FieldsHandler : CountHandler {
    std::uint64_t sum = 0;
    void book(Header const& h, OrderReference ref) {
        seen(h);
        sum += std::to_underlying(h.locate) ^ std::to_underlying(ref);
    }
    void on_add_order(AddOrder const& m) {
        book(m.header, m.order_reference);
        sum += std::to_underlying(m.buy_sell) + std::to_underlying(m.shares) +
               std::to_underlying(m.price);
    }
    void on_add_order_with_mpid(AddOrderWithMPID const& m) { on_add_order(m); }
    void on_order_executed(OrderExecuted const& m) {
        book(m.header, m.order_reference);
        sum += std::to_underlying(m.executed_shares);
    }
    void on_order_executed_with_price(OrderExecutedWithPrice const& m) {
        on_order_executed(m);
        sum += std::to_underlying(m.execution_price);
    }
    void on_order_cancel(OrderCancel const& m) {
        book(m.header, m.order_reference);
        sum += std::to_underlying(m.cancelled_shares);
    }
    void on_order_delete(OrderDelete const& m) { book(m.header, m.order_reference); }
    void on_order_replace(OrderReplace const& m) {
        book(m.header, m.original_order_reference);
        sum += std::to_underlying(m.new_order_reference) + std::to_underlying(m.shares) +
               std::to_underlying(m.price);
    }
};

static_assert(MessageHandler<CountHandler>);
static_assert(MessageHandler<FieldsHandler>);

void BM_FramerOnly(benchmark::State& state) {
    std::span<std::byte const> const in{input()};
    if (in.empty()) {
        state.SkipWithError("set ITCH_FILE to an ITCH 5.0 file");
        return;
    }
    for (auto _ : state) {
        Counts counts{};
        for (auto const msg : framer::messages(in)) {
            ++counts[std::to_integer<unsigned char>(msg[0])];
        }
        benchmark::DoNotOptimize(counts);
    }
    state.SetItemsProcessed(state.iterations() * message_count(in));
    state.counters["messages"] = static_cast<double>(message_count(in));
}

template <typename Handler>
void run_parse(benchmark::State& state) {
    std::span<std::byte const> const in{input()};
    if (in.empty()) {
        state.SkipWithError("set ITCH_FILE to an ITCH 5.0 file");
        return;
    }
    for (auto _ : state) {
        Handler handler;
        for (auto const msg : framer::messages(in)) {
            parse(msg, handler);
        }
        benchmark::DoNotOptimize(handler);
    }
    state.SetItemsProcessed(state.iterations() * message_count(in));
    state.counters["messages"] = static_cast<double>(message_count(in));
}

void BM_ParseCount(benchmark::State& state) { run_parse<CountHandler>(state); }
void BM_ParseFields(benchmark::State& state) { run_parse<FieldsHandler>(state); }

} // namespace

BENCHMARK(BM_FramerOnly)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_ParseCount)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_ParseFields)->Unit(benchmark::kMillisecond);
