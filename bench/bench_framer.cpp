// Push (`frame` + callback) vs pull (`messages()` view) over the same bytes.
// Input: the first 256 MiB of $ITCH_FILE, copied into RAM before timing
// (larger than L3, no page faults inside the measurement).
#include "itch/framer.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ranges>
#include <vector>

#include <benchmark/benchmark.h>

namespace {

constexpr std::size_t kInputBytes = 256u << 20;

const std::vector<std::byte>& input() {
    static const std::vector<std::byte> data = [] {
        std::vector<std::byte> buf;
        const char* path = std::getenv("ITCH_FILE");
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

std::size_t message_count(std::span<const std::byte> in) {
    return static_cast<std::size_t>(std::ranges::distance(itch::framer::messages(in)));
}

// Same work in every variant: count messages by type byte.
using Counts = std::array<std::uint64_t, 256>;
inline void count(Counts& counts, std::span<const std::byte> msg) {
    ++counts[std::to_integer<unsigned char>(msg[0])];
}

// frame() is deprecated on purpose: this benchmark is the reason it still exists.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
void BM_FrameCallback(benchmark::State& state) {
    const std::span<const std::byte> in{input()};
    if (in.empty()) {
        state.SkipWithError("set ITCH_FILE to an ITCH 5.0 file");
        return;
    }
    for (auto _ : state) {
        Counts counts{};
        itch::framer::frame(in, [&](std::span<const std::byte> msg) { count(counts, msg); });
        benchmark::DoNotOptimize(counts);
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(message_count(in)));
    state.SetBytesProcessed(state.iterations() * static_cast<std::int64_t>(in.size()));
}
#pragma GCC diagnostic pop

void BM_MessagesRangeFor(benchmark::State& state) {
    const std::span<const std::byte> in{input()};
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
    const std::span<const std::byte> in{input()};
    if (in.empty()) {
        state.SkipWithError("set ITCH_FILE to an ITCH 5.0 file");
        return;
    }
    const auto n = static_cast<std::ptrdiff_t>(message_count(in));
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
