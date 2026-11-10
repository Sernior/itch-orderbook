// Push (`frame` + callback) vs pull (`messages()` view) over the same bytes.
// Input: the first 256 MiB of $ITCH_FILE, copied into RAM before timing
// (larger than L3, no page faults inside the measurement).
#include "itch/framer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <ranges>
#include <span>
#include <vector>

#include <benchmark/benchmark.h>

namespace {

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

std::size_t message_count(std::span<std::byte const> in) {
    return static_cast<std::size_t>(std::ranges::distance(itch::framer::messages(in)));
}

// Same work in every variant: count messages by type byte.
using Counts = std::array<std::uint64_t, 256>;
inline void count(Counts& counts, std::span<std::byte const> msg) {
    ++counts[std::to_integer<unsigned char>(msg[0])];
}

// baseline::frame() exists for this benchmark: the push-style reference for messages().
void BM_FrameCallback(benchmark::State& state) {
    std::span<std::byte const> const in{input()};
    if (in.empty()) {
        state.SkipWithError("set ITCH_FILE to an ITCH 5.0 file");
        return;
    }
    for (auto _ : state) {
        Counts counts{};
        itch::framer::baseline::frame(in, [&](std::span<std::byte const> msg) {
            count(counts, msg);
        });
        benchmark::DoNotOptimize(counts);
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(message_count(in)));
    state.SetBytesProcessed(state.iterations() * static_cast<std::int64_t>(in.size()));
}

void BM_MessagesRangeFor(benchmark::State& state) {
    std::span<std::byte const> const in{input()};
    if (in.empty()) {
        state.SkipWithError("set ITCH_FILE to an ITCH 5.0 file");
        return;
    }
    for (auto _ : state) {
        Counts counts{};
        for (auto msg : itch::framer::messages(in)) {
            count(counts, msg);
        }
        benchmark::DoNotOptimize(counts);
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(message_count(in)));
    state.SetBytesProcessed(state.iterations() * static_cast<std::int64_t>(in.size()));
}

// take(n) with n = all messages: same work, plus the counted_iterator bookkeeping.
void BM_MessagesTake(benchmark::State& state) {
    std::span<std::byte const> const in{input()};
    if (in.empty()) {
        state.SkipWithError("set ITCH_FILE to an ITCH 5.0 file");
        return;
    }
    auto const n = static_cast<std::ptrdiff_t>(message_count(in));
    for (auto _ : state) {
        Counts counts{};
        for (auto msg : itch::framer::messages(in) | std::views::take(n)) {
            count(counts, msg);
        }
        benchmark::DoNotOptimize(counts);
    }
    state.SetItemsProcessed(state.iterations() * n);
    state.SetBytesProcessed(state.iterations() * static_cast<std::int64_t>(in.size()));
}

} // namespace

BENCHMARK(BM_FrameCallback)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_MessagesRangeFor)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_MessagesTake)->Unit(benchmark::kMillisecond);
