// Per-message latency of the fast book over a whole day: the time of parse() (Translator and
// FastBook::apply included) for every message, read with rdtsc fenced by lfence, in a histogram.
// The fences stop the CPU from overlapping one message with the next, so these are the costs of
// one message at a time; their sum is higher than the throughput measured by bench_book.
// Prefetches of later messages (mode ahead2) are issued outside the timed interval.
// Raw numbers: the cost of an empty timed interval is printed, not subtracted. On the Ryzen 5
// 7600X the TSC advances in steps of about 10 ns: single readings (and so the percentiles) are
// rounded to that step, the means are not (docs/book.md, "Clock resolution").
// To explain the tail it also prints what happened to the thread during the run (page faults,
// context switches, the interrupts of its CPU) and can write every message slower than
// slow_ns to a CSV file: its position, TSC, cycles, type, ITCH timestamp, stock and the number
// of levels on each side of that stock after it; for A and F, where the order's level is. One
// A or F in sample_every goes to the same file, slow or not, as the reference. It also prints
// how deep the books get.
// Usage: latency_book <itch-file> <plain|ahead2> [distance] [slow.csv]
#include "replay.hpp"

#include "itch/book.hpp"
#include "itch/book_config.hpp"
#include "itch/constants.hpp"
#include "itch/fast_book.hpp"
#include "itch/framer.hpp"
#include "itch/level_book.hpp"
#include "itch/parser.hpp"
#include "itch/types.hpp"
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
#include <utility>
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
        sum_ += v;
    }
    [[nodiscard]] std::uint64_t total() const noexcept { return total_; }
    [[nodiscard]] std::uint64_t max() const noexcept { return max_; }
    [[nodiscard]] double mean() const noexcept {
        return static_cast<double>(sum_) / static_cast<double>(total_);
    }

    // The upper bound of the first bucket with more than a fraction `q` of the samples at or
    // below it: the bucket of the sample of rank floor(q * total) + 1, counting from 1. When
    // q * total is not an integer, that is the nearest-rank percentile.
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
    std::uint64_t sum_ = 0; // exact, not from the buckets
};

// Messages slower than this go to the slow list. Arbitrary: about p99.99 on 12302019.
constexpr double slow_ns = 1000.0;

// A message slower than slow_ns, or one of the sampled A and F messages.
struct Slow {
    std::uint64_t index;     // position in the file, from 0
    std::uint64_t start;     // TSC at the start of its timed interval
    std::uint64_t ticks;     // its timed interval
    std::uint64_t timestamp; // ITCH header: nanoseconds since midnight
    char type;
    std::uint16_t locate = 0;    // set after the message, outside the timed interval
    std::uint32_t buy_levels = 0;
    std::uint32_t sell_levels = 0;
    std::int32_t from_best = -1; // A, F: levels between the order's level and the best
    bool new_level = false;      // A, F: this message created the level (an insert)
};

// One A or F message in sample_every goes to the sample list. Arbitrary: about half a million
// samples a day.
constexpr std::uint64_t sample_every = 256;

// Book depth, read after every message outside the timed interval: the levels of the message's
// stock, deeper side. Depths of 4096 and more share the last counter.
constexpr std::size_t depth_buckets = 4097;

struct Histograms {
    Histogram all;
    std::array<Histogram, 256> by_type; // by the type byte
    std::uint64_t messages = 0;
    std::uint64_t slow_ticks = 0;  // slow_ns in TSC ticks
    std::vector<Slow> slow;        // reserved before the run: no allocation while it grows
    std::vector<Slow> sample;      // same
    std::size_t peak_orders = 0;   // the most live orders at once
    std::vector<std::uint64_t> messages_by_depth = std::vector<std::uint64_t>(depth_buckets);
    std::vector<std::array<std::uint32_t, 2>> peak_levels =
        std::vector<std::array<std::uint32_t, 2>>(itch::LOCATE_COUNT); // by locate, then side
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
    Slow const record{h.messages, t0, d, timestamp_of(msg), std::to_integer<char>(msg[0])};
    if (d > h.slow_ticks && h.slow.size() < h.slow.capacity()) [[unlikely]] {
        h.slow.push_back(record);
    }
    if ((record.type == 'A' || record.type == 'F') && h.messages % sample_every == 0 &&
        h.sample.size() < h.sample.capacity()) {
        h.sample.push_back(record);
    }
    ++h.messages;
}

// For an A or F, after it was applied: where its order's level is. The A and F layout: side at
// offset 19, price at offset 32.
void place(std::span<std::byte const> msg, itch::book::FastBook const& book, Slow& r) {
    using itch::book::Level;
    using itch::book::LevelBook;
    using itch::book::Side;
    if ((r.type != 'A' && r.type != 'F') || msg.size() < 36) {
        return;
    }
    Side const side = msg[19] == std::byte{'B'} ? Side::buy : Side::sell;
    std::uint32_t const key =
        LevelBook::key(side, itch::Price{itch::read_be<std::uint32_t>(msg.data() + 32)});
    auto const levels = book.levels().levels(itch::Locate{r.locate}, side);
    auto const it = std::lower_bound(levels.begin(), levels.end(), key,
                                     [](Level const& l, std::uint32_t k) { return l.key < k; });
    if (it == levels.end() || it->key != key) {
        return; // the message was rejected
    }
    r.from_best = static_cast<std::int32_t>(levels.end() - it - 1);
    r.new_level = it->orders == 1;
}

// After a message: depth counters, and the stock of the message if it went to a list.
void observe(std::span<std::byte const> msg, itch::book::FastBook const& book, Histograms& h) {
    using itch::book::Side;
    h.peak_orders = std::max(h.peak_orders, book.live_orders());
    itch::Locate const locate = itch::bench::locate_of(msg);
    auto const buy = static_cast<std::uint32_t>(book.levels().levels(locate, Side::buy).size());
    auto const sell = static_cast<std::uint32_t>(book.levels().levels(locate, Side::sell).size());
    ++h.messages_by_depth[std::min<std::size_t>(std::max(buy, sell), depth_buckets - 1)];
    auto& peak = h.peak_levels[std::to_underlying(locate)];
    peak[0] = std::max(peak[0], buy);
    peak[1] = std::max(peak[1], sell);
    for (std::vector<Slow>* list : {&h.slow, &h.sample}) {
        if (!list->empty() && list->back().index + 1 == h.messages) {
            Slow& r = list->back();
            r.locate = std::to_underlying(locate);
            r.buy_levels = buy;
            r.sell_levels = sell;
            place(msg, book, r);
        }
    }
}

[[gnu::noinline]] void run_plain(std::span<std::byte const> in, itch::book::FastBook& book,
                                 Histograms& h) {
    itch::book::Translator translator{book};
    auto const messages = itch::framer::messages(in);
    for (auto it = messages.begin(); it != itch::framer::MessageSentinel{}; ++it) {
        timed_parse(*it, translator, h);
        observe(*it, book, h);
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
        observe(msg, book, h);
    }
}

void print(char const* name, Histogram const& h, double ns_per_tick) {
    if (h.total() == 0) {
        return;
    }
    auto const ns = [&](std::uint64_t t) { return static_cast<double>(t) * ns_per_tick; };
    std::printf("%-4s %12llu  mean %6.1f  p50 %7.1f  p90 %7.1f  p99 %7.1f  p99.9 %8.1f  "
                "p99.99 %9.1f  max %11.1f\n",
                name, static_cast<unsigned long long>(h.total()), h.mean() * ns_per_tick,
                ns(h.quantile(0.50)),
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
    std::printf("  interrupts on CPU %d, total %llu\n", cpu,
                static_cast<unsigned long long>(total));
}

// How deep the books get: the sides whose peak passed the reserved capacity (each doubling is
// a reallocation), and the share of messages by depth.
void print_depth(Histograms const& h, std::size_t reserved) {
    std::array<std::size_t, 5> over{}; // peak > reserved, 2x, 4x, 8x, 16x
    std::uint32_t deepest = 0;
    for (auto const& sides : h.peak_levels) {
        for (std::uint32_t const peak : sides) {
            deepest = std::max(deepest, peak);
            for (std::size_t k = 0; k < over.size(); ++k) {
                over[k] += peak > (reserved << k) ? 1 : 0;
            }
        }
    }
    std::printf("sides with a peak over %zu levels: %zu, over 2x: %zu, 4x: %zu, 8x: %zu, 16x: "
                "%zu; deepest %u\n",
                reserved, over[0], over[1], over[2], over[3], over[4], deepest);
    std::uint64_t seen = 0;
    std::size_t from = 0;
    std::printf("messages by depth of their stock (deeper side), cumulative:");
    for (std::size_t const bound : {16, 64, 256, 1024, 4096}) {
        for (; from < bound; ++from) {
            seen += h.messages_by_depth[from];
        }
        std::printf("  <%zu %.4f%%", bound,
                    100.0 * static_cast<double>(seen) / static_cast<double>(h.messages));
    }
    std::printf("\n");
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
    h->sample.reserve(std::size_t{1} << 20);
    for (std::size_t i = 0; i < h->sample.capacity(); ++i) {
        h->sample.push_back({});
    }
    h->sample.clear();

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
    std::printf("empty timed interval: mean %.2f ns, p50 %.1f ns, p99 %.1f ns (included in every "
                "number below)\n",
                empty.mean() * ns_per_tick, static_cast<double>(empty.quantile(0.5)) * ns_per_tick,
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
    std::size_t untrusted = 0;
    for (std::size_t l = 0; l < itch::LOCATE_COUNT; ++l) {
        untrusted += book->trusted(itch::Locate{static_cast<std::uint16_t>(l)}) ? 0 : 1;
    }
    std::printf("level growth arena: %zu of %zu levels used; untrusted stocks %zu\n",
                book->levels().growth_used(), book->levels().growth_capacity(), untrusted);
    print_thread_events(r0, r1, i0, i1, cpu);
    print_depth(*h, itch::book::BookConfig{}.levels_per_side);
    std::printf("messages over %.0f ns: %zu%s\n", slow_ns, h->slow.size(),
                h->slow.size() == h->slow.capacity() ? " (list full, more not recorded)" : "");
    if (argc > 4) {
        std::FILE* out = std::fopen(argv[4], "w");
        if (out == nullptr) {
            std::perror("fopen");
            return 1;
        }
        std::fprintf(out, "list,index,tsc,ns,type,timestamp,locate,buy_levels,sell_levels,"
                          "from_best,new_level\n");
        for (auto const& [name, list] : {std::pair{"slow", &h->slow},
                                         std::pair{"sample", &h->sample}}) {
            for (Slow const& s : *list) {
                std::fprintf(out, "%s,%llu,%llu,%.1f,%c,%llu,%u,%u,%u,%d,%d\n", name,
                             static_cast<unsigned long long>(s.index),
                             static_cast<unsigned long long>(s.start - t0),
                             static_cast<double>(s.ticks) * ns_per_tick, s.type,
                             static_cast<unsigned long long>(s.timestamp), unsigned{s.locate},
                             s.buy_levels, s.sell_levels, s.from_best, s.new_level ? 1 : 0);
            }
        }
        std::fclose(out);
    }
    return 0;
}
