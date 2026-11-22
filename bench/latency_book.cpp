// Per-message latency of the fast book over a whole day: the time of parse() (Translator and
// FastBook::apply included) for every message, read with rdtsc fenced by lfence, in a histogram.
// The fences stop the CPU from overlapping one message with the next, so these are the costs of
// one message at a time; their sum is higher than the throughput measured by bench_book.
// Prefetches of later messages (mode ahead2) are issued outside the timed interval.
// Raw numbers: the cost of an empty timed interval is printed, not subtracted.
// To explain the tail it also prints what happened to the thread during the run (page faults,
// context switches, the interrupts of its CPU) and can write every message slower than
// slow_ns to a CSV file: its position, TSC, cycles, type and ITCH timestamp.
// Usage: latency_book <itch-file> <plain|ahead2> [distance] [slow.csv]
#include "replay.hpp"

#include "itch/book.hpp"
#include "itch/book_config.hpp"
#include "itch/fast_book.hpp"
#include "itch/framer.hpp"
#include "itch/parser.hpp"
#include "itch/wire.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <ratio>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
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

// Messages slower than this go to the slow list. Arbitrary: about p99.99 on 12302019.
constexpr double slow_ns = 1000.0;

// A message slower than slow_ns.
struct Slow {
    std::uint64_t index;     // position in the file, from 0
    std::uint64_t start;     // TSC at the start of its timed interval
    std::uint64_t ticks;     // its timed interval
    std::uint64_t timestamp; // ITCH header: nanoseconds since midnight
    char type;
};

struct Histograms {
    Histogram all;
    std::array<Histogram, 256> by_type; // by the type byte
    std::uint64_t messages = 0;
    std::uint64_t slow_ticks = 0;  // slow_ns in TSC ticks
    std::vector<Slow> slow;        // reserved before the run: no allocation while it grows
    std::size_t peak_orders = 0;   // the most live orders at once
};

// The 48-bit timestamp at offset 5 of the header; 0 if the message is too short to have one.
std::uint64_t timestamp_of(std::span<std::byte const> msg) {
    if (msg.size() < 11) {
        return 0;
    }
    return (std::uint64_t{itch::read_be<std::uint16_t>(msg.data() + 5)} << 32) |
           itch::read_be<std::uint32_t>(msg.data() + 7);
}

template <typename Book>
void timed_parse(std::span<std::byte const> msg, itch::book::Translator<Book>& translator,
                 Histograms& h) {
    std::uint64_t const t0 = tick();
    itch::parser::parse(msg, translator);
    std::uint64_t const d = tick() - t0;
    h.all.add(d);
    h.by_type[std::to_integer<std::uint8_t>(msg[0])].add(d);
    if (d > h.slow_ticks && h.slow.size() < h.slow.capacity()) [[unlikely]] {
        h.slow.push_back({h.messages, t0, d, timestamp_of(msg), std::to_integer<char>(msg[0])});
    }
    ++h.messages;
}

[[gnu::noinline]] void run_plain(std::span<std::byte const> in, itch::book::FastBook& book,
                                 Histograms& h) {
    itch::book::Translator translator{book};
    auto const messages = itch::framer::messages(in);
    for (auto it = messages.begin(); it != itch::framer::MessageSentinel{}; ++it) {
        timed_parse(*it, translator, h);
        h.peak_orders = std::max(h.peak_orders, book.live_orders());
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
        h.peak_orders = std::max(h.peak_orders, book.live_orders());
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

// The interrupt counters of one CPU, by the row label of /proc/interrupts ("LOC", "24", ...).
// The value keeps the row's description as well.
struct InterruptRow {
    std::uint64_t count = 0;
    std::string what;
};
std::map<std::string, InterruptRow> interrupts_of(int cpu) {
    std::map<std::string, InterruptRow> rows;
    std::ifstream file("/proc/interrupts");
    std::string line;
    std::getline(file, line); // "CPU0 CPU1 ...": the column of `cpu`
    std::istringstream header(line);
    std::string word;
    int column = -1;
    for (int i = 0; header >> word; ++i) {
        if (word == "CPU" + std::to_string(cpu)) {
            column = i;
        }
    }
    while (std::getline(file, line)) {
        std::istringstream in(line);
        std::string label;
        in >> label;
        label.pop_back(); // the ':'
        std::vector<std::uint64_t> counts;
        std::uint64_t n = 0;
        while (in >> n) {
            counts.push_back(n);
        }
        in.clear();
        InterruptRow row;
        std::getline(in, row.what);
        if (column >= 0 && static_cast<std::size_t>(column) < counts.size()) {
            row.count = counts[static_cast<std::size_t>(column)];
        }
        rows[label] = row;
    }
    return rows;
}

// rusage comes from <sys/resource.h>, which takes it from a private glibc header: the
// include checker does not know that, hence the one NOLINT.
using Usage = rusage; // NOLINT(misc-include-cleaner)

void print_thread_events(Usage const& r0, Usage const& r1,
                         std::map<std::string, InterruptRow> const& i0,
                         std::map<std::string, InterruptRow> const& i1, int cpu) {
    std::printf("during the run: minor faults %ld, major faults %ld, voluntary switches %ld, "
                "involuntary switches %ld\n",
                r1.ru_minflt - r0.ru_minflt, r1.ru_majflt - r0.ru_majflt,
                r1.ru_nvcsw - r0.ru_nvcsw, r1.ru_nivcsw - r0.ru_nivcsw);
    std::uint64_t total = 0;
    for (auto const& [label, row] : i1) {
        auto const before = i0.find(label);
        std::uint64_t const d = row.count - (before == i0.end() ? 0 : before->second.count);
        if (d > 0) {
            std::printf("  interrupts on CPU %d, %-5s %9llu %s\n", cpu, label.c_str(),
                        static_cast<unsigned long long>(d), row.what.c_str());
            total += d;
        }
    }
    std::printf("  interrupts on CPU %d, total %llu\n", cpu, static_cast<unsigned long long>(total));
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <itch-file> <plain|ahead2> [distance] [slow.csv]\n",
                     argv[0]);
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

    // A first TSC rate for slow_ticks, over 100 ms; the one printed is measured over the run.
    double ticks_per_ns = 0;
    {
        auto const c = std::chrono::steady_clock::now();
        std::uint64_t const t = __rdtsc();
        while (std::chrono::steady_clock::now() - c < std::chrono::milliseconds(100)) {
        }
        std::chrono::duration<double, std::nano> const e = std::chrono::steady_clock::now() - c;
        ticks_per_ns = static_cast<double>(__rdtsc() - t) / e.count();
    }

    auto book = std::make_unique<itch::book::FastBook>();
    auto h = std::make_unique<Histograms>();
    h->slow_ticks = static_cast<std::uint64_t>(slow_ns * ticks_per_ns);
    h->slow.reserve(std::size_t{1} << 20);
    for (std::size_t i = 0; i < h->slow.capacity(); ++i) { // touch the pages now
        h->slow.push_back({});
    }
    h->slow.clear();

    int const cpu = ::sched_getcpu();
    Usage r0{};
    Usage r1{};
    auto const i0 = interrupts_of(cpu);
    ::getrusage(RUSAGE_THREAD, &r0);
    auto const c0 = std::chrono::steady_clock::now();
    std::uint64_t const t0 = __rdtsc();
    if (ahead) {
        run_ahead2(in, *book, distance, *h);
    } else {
        run_plain(in, *book, *h);
    }
    std::uint64_t const t1 = __rdtsc();
    std::chrono::duration<double, std::nano> const elapsed = std::chrono::steady_clock::now() - c0;
    ::getrusage(RUSAGE_THREAD, &r1);
    auto const i1 = interrupts_of(cpu);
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
    for (std::size_t t = 0; t < h->by_type.size(); ++t) {
        char const name[2] = {static_cast<char>(t), '\0'};
        print(name, h->by_type[t], ns_per_tick);
    }
    std::printf("peak live orders %zu (rehashes: none if under a quarter of the capacity, %zu)\n",
                h->peak_orders, itch::book::BookConfig{}.order_capacity / 4);
    print_thread_events(r0, r1, i0, i1, cpu);
    std::printf("messages over %.0f ns: %zu%s\n", slow_ns, h->slow.size(),
                h->slow.size() == h->slow.capacity() ? " (list full, more not recorded)" : "");
    if (argc > 4) {
        std::FILE* out = std::fopen(argv[4], "w");
        if (out == nullptr) {
            std::perror("fopen");
            return 1;
        }
        std::fprintf(out, "index,tsc,ns,type,timestamp\n");
        for (Slow const& s : h->slow) {
            std::fprintf(out, "%llu,%llu,%.1f,%c,%llu\n", static_cast<unsigned long long>(s.index),
                         static_cast<unsigned long long>(s.start - t0),
                         static_cast<double>(s.ticks) * ns_per_tick, s.type,
                         static_cast<unsigned long long>(s.timestamp));
        }
        std::fclose(out);
    }
    return 0;
}
