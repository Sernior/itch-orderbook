// Cost of the order index inside the real pipeline, over a whole day.
// Input: all of $ITCH_FILE, mapped with mmap + MAP_POPULATE before timing. One iteration is the
// whole day; run with --benchmark_repetitions for spread.
// The book keeps orders only (no levels) and applies each Change with the oracle's rules, so the
// variants differ only in the index:
// - BM_Std: std::unordered_map, the oracle's container.
// - BM_Fast: OrderIndex.
// - BM_FastPrefetch/d: OrderIndex, with each message's slots prefetched d messages ahead.
// Every variant reports the same counters (inserted, removed, live); they must match.
#include "itch/book.hpp"
#include "itch/framer.hpp"
#include "itch/order_index.hpp"
#include "itch/parser.hpp"
#include "itch/types.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>

#include <benchmark/benchmark.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

using namespace itch;
using itch::book::Change;
using itch::book::Order;
using itch::book::OrderIndex;
using itch::book::Side;

// Initial capacity of OrderIndex: the mean of the peak live orders of the two days we have
// (12302019: 1,924,078; 01302019: 1,742,866), times 4 for the quarter load, rounded up.
constexpr std::size_t kCapacity = std::size_t{1} << 23;

std::span<std::byte const> input() {
    static std::span<std::byte const> const data = [] {
        char const* path = std::getenv("ITCH_FILE");
        int const fd = path == nullptr ? -1 : ::open(path, O_RDONLY);
        if (fd == -1) {
            return std::span<std::byte const>{};
        }
        struct stat st{};
        ::fstat(fd, &st);
        auto const size = static_cast<std::size_t>(st.st_size);
        void* const map = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0);
        ::close(fd);
        if (map == MAP_FAILED) {
            return std::span<std::byte const>{};
        }
        return std::span<std::byte const>(static_cast<std::byte const*>(map), size);
    }();
    return data;
}

// The two indexes behind one small interface: find() gives a handle, valid() tests it.
struct StdOrders {
    std::unordered_map<OrderReference, Order> map;
    using Handle = std::unordered_map<OrderReference, Order>::iterator;
    Handle find(OrderReference ref) { return map.find(ref); }
    bool valid(Handle h) const { return h != map.end(); }
    static Order& order(Handle h) { return h->second; }
    bool insert(OrderReference ref, Order const& o) { return map.try_emplace(ref, o).second; }
    void erase(Handle h) { map.erase(h); }
    void prefetch(OrderReference /*ref*/) const {}
    [[nodiscard]] std::size_t size() const { return map.size(); }
};

struct FastOrders {
    OrderIndex index{kCapacity};
    using Handle = std::size_t;
    [[nodiscard]] Handle find(OrderReference ref) const { return index.find(ref); }
    static bool valid(Handle h) { return h != OrderIndex::not_found; }
    Order& order(Handle h) { return index.order(h); }
    bool insert(OrderReference ref, Order const& o) { return index.insert(ref, o); }
    void erase(Handle h) { index.erase(h); }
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
            Order& o = orders_.order(h);
            auto const removed = std::min(std::to_underlying(change.remove_shares),
                                          std::to_underlying(o.shares));
            o.shares = Shares{std::to_underlying(o.shares) - removed};
            removed_ += removed;
            side = o.side;
            if (o.shares == Shares{0}) {
                orders_.erase(h);
            }
        }
        if (change.add_shares != Shares{0}) {
            if (!orders_.insert(change.add_ref,
                                Order{change.add_shares, change.price, change.locate, side})) [[unlikely]] {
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
[[gnu::noinline]] std::int64_t run(std::span<std::byte const> in, OrdersOnly<Orders>& book) {
    itch::book::Translator translator{book};
    std::int64_t n = 0;
    auto const messages = framer::messages(in);
    for (auto it = messages.begin(); it != framer::MessageSentinel{}; ++it) {
        parser::parse(*it, translator);
        ++n;
    }
    return n;
}

// Prefetches the slots a message will use, without branches on its type: the ref at offset 11
// (offset 0 if the message is shorter: a useless, harmless prefetch), and for U also the new ref
// at offset 19 (for the others the same address again). A prefetch never faults.
template <typename Book>
void prefetch_refs(std::span<std::byte const> msg, Book const& book) {
    auto const ref_at = [&](std::size_t offset) {
        std::uint64_t v = 0;
        std::memcpy(&v, msg.data() + offset, sizeof v);
        return OrderReference{std::byteswap(v)};
    };
    std::size_t const first = msg.size() >= 19 ? 11 : 0;
    std::size_t const second = (msg[0] == std::byte{'U'} && msg.size() >= 27) ? 19 : first;
    book.prefetch(ref_at(first));
    book.prefetch(ref_at(second));
}

// Like run(), but the framer stays `distance` messages ahead of parse(): a ring holds the
// messages framed but not yet applied, and each is prefetched when it enters the ring.
template <typename Orders>
[[gnu::noinline]] std::int64_t run_ahead(std::span<std::byte const> in,
                                         OrdersOnly<Orders>& book, std::size_t distance) {
    itch::book::Translator translator{book};
    std::array<std::span<std::byte const>, 64> ring{};
    auto const messages = framer::messages(in);
    auto ahead = messages.begin();
    std::size_t queued = 0;
    for (; queued < distance && ahead != framer::MessageSentinel{}; ++queued, ++ahead) {
        ring[queued] = *ahead;
        prefetch_refs(ring[queued], book);
    }
    std::int64_t n = 0;
    for (std::size_t slot = 0; queued > 0; ++n, slot = (slot + 1 == distance) ? 0 : slot + 1) {
        std::span<std::byte const> const msg = ring[slot];
        if (ahead != framer::MessageSentinel{}) {
            ring[slot] = *ahead;
            prefetch_refs(ring[slot], book);
            ++ahead;
        } else {
            --queued;
        }
        parser::parse(msg, translator);
    }
    return n;
}

template <typename Orders>
void BM_Day(benchmark::State& state) {
    auto const in = input();
    if (in.empty()) {
        state.SkipWithError("set ITCH_FILE to an ITCH 5.0 file");
        return;
    }
    auto const distance = static_cast<std::size_t>(state.range(0));
    for (auto _ : state) {
        state.PauseTiming(); // building the index (and zeroing kCapacity slots) is not timed
        auto book = std::make_unique<OrdersOnly<Orders>>();
        state.ResumeTiming();
        std::int64_t const n = distance == 0 ? run(in, *book) : run_ahead(in, *book, distance);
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
