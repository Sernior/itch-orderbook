// Per-message latency of the fast book over a whole day: the time of parse() (Translator and
// FastBook::apply included) for every message, read with rdtsc fenced by lfence, in a histogram.
// The fences stop the CPU from overlapping one message with the next, so these are the costs of
// one message at a time; their sum is higher than the throughput measured by bench_book.
// Prefetches of later messages (mode ahead2) are issued outside the timed interval.
// Raw numbers: the cost of an empty timed interval is printed, not subtracted.
// Usage: latency_book <itch-file> <plain|ahead2> [distance]
#include "replay.hpp"

#include "itch/book.hpp"
#include "itch/book_config.hpp"
#include "itch/fast_book.hpp"
#include "itch/framer.hpp"
#include "itch/parser.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <ratio>
#include <span>
#include <string>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <x86intrin.h>

namespace {

// rdtsc, kept in place by lfence on both sides.
inline std::uint64_t tick() noexcept {
    _mm_lfence();
    std::uint64_t const t = __rdtsc();
    _mm_lfence();
    return t;
}

// Log-linear histogram of cycle counts: exact below 32, then 16 buckets per power of two (about
// 6% wide). Also the exact maximum.
class Histogram {
public:
    void add(std::uint64_t v) noexcept {
        ++counts_[index(v)];
        ++total_;
        max_ = std::max(max_, v);
    }
    [[nodiscard]] std::uint64_t total() const noexcept { return total_; }
    [[nodiscard]] std::uint64_t max() const noexcept { return max_; }

    // The smallest bucket bound below which at least `q` of the samples lie.
    [[nodiscard]] std::uint64_t quantile(double q) const noexcept {
        auto const target = static_cast<std::uint64_t>(q * static_cast<double>(total_));
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < counts_.size(); ++i) {
            seen += counts_[i];
            if (seen > target) {
                return upper(i);
            }
        }
        return max_;
    }

private:
    static constexpr std::size_t buckets = 32 + (59 * 16);

    static std::size_t index(std::uint64_t v) noexcept {
        if (v < 32) {
            return static_cast<std::size_t>(v);
        }
        auto const m = static_cast<unsigned>(std::bit_width(v) - 1); // 5..63
        auto const sub = static_cast<std::size_t>((v >> (m - 4)) & 15U);
        return 32 + ((m - 5) * 16) + sub;
    }
    static std::uint64_t upper(std::size_t i) noexcept { // the bucket's largest value
        if (i < 32) {
            return i;
        }
        std::size_t const m = ((i - 32) / 16) + 5;
        std::uint64_t const sub = (i - 32) % 16;
        return (((16 + sub + 1) << (m - 4)) - 1);
    }

    std::array<std::uint64_t, buckets> counts_{};
    std::uint64_t total_ = 0;
    std::uint64_t max_ = 0;
};

struct Histograms {
    Histogram all;
    std::array<Histogram, 256> by_type; // by the type byte
};

template <typename Book>
void timed_parse(std::span<std::byte const> msg, itch::book::Translator<Book>& translator,
                 Histograms& h) {
    std::uint64_t const t0 = tick();
    itch::parser::parse(msg, translator);
    std::uint64_t const d = tick() - t0;
    h.all.add(d);
    h.by_type[std::to_integer<std::uint8_t>(msg[0])].add(d);
}

[[gnu::noinline]] void run_plain(std::span<std::byte const> in, itch::book::FastBook& book,
                                 Histograms& h) {
    itch::book::Translator translator{book};
    auto const messages = itch::framer::messages(in);
    for (auto it = messages.begin(); it != itch::framer::MessageSentinel{}; ++it) {
        timed_parse(*it, translator, h);
    }
}

// The loop of itch::bench::run_ahead2, with only parse() timed.
[[gnu::noinline]] void run_ahead2(std::span<std::byte const> in, itch::book::FastBook& book,
                                  std::size_t distance, Histograms& h) {
    using itch::bench::locate_of;
    using itch::bench::prefetch_refs;
    itch::book::Translator translator{book};
    std::array<std::span<std::byte const>, 64> ring{};
    auto const messages = itch::framer::messages(in);
    auto ahead = messages.begin();
    std::size_t queued = 0;
    for (; queued < distance && ahead != itch::framer::MessageSentinel{}; ++queued, ++ahead) {
        ring[queued] = *ahead;
        prefetch_refs(ring[queued], book);
        book.prefetch_sides(locate_of(ring[queued]));
    }
    std::size_t const half = distance / 2;
    std::size_t mid = half;
    for (std::size_t slot = 0; queued > 0; slot = (slot + 1 == distance) ? 0 : slot + 1,
                     mid = (mid + 1 == distance) ? 0 : mid + 1) {
        std::span<std::byte const> const msg = ring[slot];
        if (queued > half) {
            book.prefetch_best(locate_of(ring[mid]));
        }
        if (ahead != itch::framer::MessageSentinel{}) {
            ring[slot] = *ahead;
            prefetch_refs(ring[slot], book);
            book.prefetch_sides(locate_of(ring[slot]));
            ++ahead;
        } else {
            --queued;
        }
        timed_parse(msg, translator, h);
    }
}

void print(char const* name, Histogram const& h, double ns_per_tick) {
    if (h.total() == 0) {
        return;
    }
    auto const ns = [&](std::uint64_t t) { return static_cast<double>(t) * ns_per_tick; };
    std::printf("%-4s %12llu  p50 %7.1f  p90 %7.1f  p99 %7.1f  p99.9 %8.1f  p99.99 %9.1f  "
                "max %11.1f\n",
                name, static_cast<unsigned long long>(h.total()), ns(h.quantile(0.50)),
                ns(h.quantile(0.90)), ns(h.quantile(0.99)), ns(h.quantile(0.999)),
                ns(h.quantile(0.9999)), ns(h.max()));
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <itch-file> <plain|ahead2> [distance]\n", argv[0]);
        return 2;
    }
    int const fd = ::open(argv[1], O_RDONLY);
    if (fd == -1) {
        std::perror("open");
        return 1;
    }
    struct stat st{};
    ::fstat(fd, &st);
    auto const size = static_cast<std::size_t>(st.st_size);
    void* const map = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0);
    ::close(fd);
    if (map == MAP_FAILED) {
        std::perror("mmap");
        return 1;
    }
    std::span<std::byte const> const in(static_cast<std::byte const*>(map), size);
    bool const ahead = std::strcmp(argv[2], "ahead2") == 0;
    std::size_t const distance =
        argc > 3 ? std::strtoul(argv[3], nullptr, 10) : itch::book::BookConfig{}.prefetch_distance;

    // The cost of an empty timed interval.
    Histogram empty;
    for (int i = 0; i < 1'000'000; ++i) {
        std::uint64_t const t0 = tick();
        empty.add(tick() - t0);
    }

    auto book = std::make_unique<itch::book::FastBook>();
    auto h = std::make_unique<Histograms>();
    auto const c0 = std::chrono::steady_clock::now();
    std::uint64_t const t0 = __rdtsc();
    if (ahead) {
        run_ahead2(in, *book, distance, *h);
    } else {
        run_plain(in, *book, *h);
    }
    std::uint64_t const t1 = __rdtsc();
    std::chrono::duration<double, std::nano> const elapsed = std::chrono::steady_clock::now() - c0;
    double const ns_per_tick = elapsed.count() / static_cast<double>(t1 - t0);

    std::string const mode = ahead ? "ahead2, distance " + std::to_string(distance) : "plain";
    std::printf("mode %s, TSC %.3f GHz, live orders at the end %zu, feed %s\n", mode.c_str(),
                1.0 / ns_per_tick, book->live_orders(), book->feed_trusted() ? "trusted" : "NOT");
    std::printf("empty timed interval: p50 %.1f ns, p99 %.1f ns (included in every number below)\n",
                static_cast<double>(empty.quantile(0.5)) * ns_per_tick,
                static_cast<double>(empty.quantile(0.99)) * ns_per_tick);
    std::printf("wall time per message with the timing on: %.1f ns\n",
                elapsed.count() / static_cast<double>(h->all.total()));
    std::printf("type     messages     (ns, upper bound of the bucket)\n");
    print("all", h->all, ns_per_tick);
    for (char const t : {'A', 'F', 'E', 'C', 'X', 'D', 'U'}) {
        char const name[2] = {t, '\0'};
        print(name, h->by_type[static_cast<unsigned char>(t)], ns_per_tick);
    }
    return 0;
}
