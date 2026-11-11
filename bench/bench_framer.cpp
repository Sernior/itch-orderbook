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

#if defined(__x86_64__)
// Known-fast reference for scripts/perf_check.sh: the messages() loop in assembly, so no compiler
// can change it. The next position is `lea 2(cur, len)` with len as the index register: on Zen 4
// a three-part lea has 1 cycle of latency through the index and 2 through the base (see
// docs/framer.md, 2026-11-11). Returns the bytes consumed.
std::size_t reference_asm(std::span<std::byte const> in, Counts& counts) {
    std::byte const* cur = in.data();
    std::byte const* const end = in.data() + in.size();
    // rax = bytes left, r9 = length, r10 = type byte
    asm volatile("1:\n\t"
                 "mov %[end], %%rax\n\t"
                 "sub %[cur], %%rax\n\t"             // left = end - cur
                 "cmp $2, %%rax\n\t"
                 "jb 2f\n\t"                          // no length prefix left
                 "movzwl (%[cur]), %%r9d\n\t"
                 "rolw $8, %%r9w\n\t"                 // big-endian length
                 "test %%r9, %%r9\n\t"
                 "jz 2f\n\t"                          // zero length
                 "sub $2, %%rax\n\t"
                 "cmp %%r9, %%rax\n\t"
                 "jb 2f\n\t"                          // truncated message
                 "movzbl 2(%[cur]), %%r10d\n\t"
                 "incq (%[counts], %%r10, 8)\n\t"     // ++counts[type byte]
                 "lea 2(%[cur], %%r9), %[cur]\n\t"    // next message: length as the index
                 "jmp 1b\n\t"
                 "2:"
                 : [cur] "+r"(cur)
                 : [end] "r"(end), [counts] "r"(counts.data())
                 : "rax", "r9", "r10", "cc", "memory");
    return static_cast<std::size_t>(cur - in.data());
}

void BM_ReferenceAsm(benchmark::State& state) {
    std::span<std::byte const> const in{input()};
    if (in.empty()) {
        state.SkipWithError("set ITCH_FILE to an ITCH 5.0 file");
        return;
    }
    // The reference must do exactly the work of messages(), or the comparison means nothing.
    Counts expected{};
    auto const messages = itch::framer::messages(in);
    auto it = messages.begin();
    for (; it != itch::framer::MessageSentinel{}; ++it) {
        count(expected, *it);
    }
    Counts got{};
    if (reference_asm(in, got) != it.position() || got != expected) {
        state.SkipWithError("reference_asm disagrees with messages()");
        return;
    }
    for (auto _ : state) {
        Counts counts{};
        benchmark::DoNotOptimize(reference_asm(in, counts));
        benchmark::DoNotOptimize(counts);
    }
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(message_count(in)));
    state.SetBytesProcessed(state.iterations() * static_cast<std::int64_t>(in.size()));
}
#endif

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
#if defined(__x86_64__)
BENCHMARK(BM_ReferenceAsm)->Unit(benchmark::kMillisecond);
#endif
