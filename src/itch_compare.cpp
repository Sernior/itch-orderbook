// Applies every message of a whole ITCH 5.0 file to the fast book and to the oracle, one after the
// other, and compares them:
// - after every book message: the best bid, best ask and trust of the stock it touched, and every
//   level the message touched (the removed order's, looked up before the change, and the added
//   order's);
// - every 2^24 messages and at the end (when the book is empty again): every level of every side
//   of every stock, the trust of every stock, and every live order (stock, side, price, shares);
// - at the end also the feed trust and the number of live orders.
// Each message is framed and parsed once and the same Change goes to both books. Exit code 1 on
// any difference.
// Usage: itch_compare <itch-file>
#include "itch/book.hpp"
#include "itch/constants.hpp"
#include "itch/fast_book.hpp"
#include "itch/framer.hpp"
#include "itch/level_book.hpp"
#include "itch/order_index.hpp"
#include "itch/parser.hpp"
#include "itch/types.hpp"

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

using namespace itch;
using namespace itch::book;

std::optional<Quote> as_quote(std::optional<baseline::PriceLevel> const& p) {
    if (!p) {
        return std::nullopt;
    }
    return Quote{p->price, p->level.total, p->level.orders};
}

// The Book of the Translator: both books get every call.
class Both {
public:
    void apply(Change const& change) {
        // The order being reduced, before the change: its level is one of those touched.
        std::optional<baseline::Order> const removed = change.remove_shares != Shares{0}
                                                           ? oracle_.order(change.remove_ref)
                                                           : std::nullopt;
        oracle_.apply(change);
        fast_.apply(change);
        ++changes_;
        check(change.locate);
        if (removed) {
            check_level(removed->locate, removed->side, removed->price);
        }
        if (change.add_shares != Shares{0}) { // for U the side is the removed order's
            check_level(change.locate, removed ? removed->side : change.side, change.price);
        }
    }
    void mark_untrusted(Locate locate) {
        oracle_.mark_untrusted(locate);
        fast_.mark_untrusted(locate);
        check(locate);
    }
    void mark_feed_untrusted() {
        oracle_.mark_feed_untrusted();
        fast_.mark_feed_untrusted();
    }

    void set_offset(std::size_t offset) { offset_ = offset; }

    // Every level, every stock's trust and every live order.
    void check_all() {
        for (std::size_t l = 0; l < LOCATE_COUNT; ++l) {
            Locate const locate{static_cast<std::uint16_t>(l)};
            check(locate);
            check_side(locate, Side::buy, oracle_.book(locate).bids);
            check_side(locate, Side::sell, oracle_.book(locate).asks);
        }
        for (auto const& [ref, o] : oracle_.orders()) {
            std::optional<Order> const f = fast_.order(ref);
            if (!f || f->locate != o.locate || f->side != o.side || f->price != o.price ||
                f->shares != o.shares) [[unlikely]] {
                report("live order", o.locate);
            }
        }
        // Every oracle order is in the fast book; with the same number, nothing more is there.
        if (oracle_.live_orders() != fast_.live_orders()) [[unlikely]] {
            report("number of live orders", unbound_locate);
        }
        ++full_checks_;
    }

    // Returns true when the books agree everywhere.
    bool finish() {
        check_all();
        std::printf("full comparisons (every level and live order): %llu\n",
                    static_cast<unsigned long long>(full_checks_));
        std::printf("changes compared: %llu\n", static_cast<unsigned long long>(changes_));
        std::printf("differences: %llu\n", static_cast<unsigned long long>(differences_));
        std::printf("feed trusted: oracle %s, fast %s\n", oracle_.feed_trusted() ? "yes" : "no",
                    fast_.feed_trusted() ? "yes" : "no");
        std::printf("live orders at the end: oracle %zu, fast %zu\n", oracle_.live_orders(),
                    fast_.live_orders());
        return differences_ == 0 && oracle_.feed_trusted() == fast_.feed_trusted() &&
               oracle_.live_orders() == fast_.live_orders();
    }

private:
    void check(Locate locate) {
        bool const same = fast_.best_bid(locate) == as_quote(oracle_.best_bid(locate)) &&
                          fast_.best_ask(locate) == as_quote(oracle_.best_ask(locate)) &&
                          fast_.trusted(locate) == oracle_.book(locate).trusted;
        if (!same) [[unlikely]] {
            report("best or trust", locate);
        }
    }

    // The level at `price`: present in both books with the same aggregates, or in neither.
    void check_level(Locate locate, Side side, Price price) {
        auto const& b = oracle_.book(locate);
        std::optional<baseline::Level> expected;
        if (side == Side::buy) {
            if (auto const it = b.bids.find(price); it != b.bids.end()) {
                expected = it->second;
            }
        } else if (auto const it = b.asks.find(price); it != b.asks.end()) {
            expected = it->second;
        }
        std::optional<Level> const got = fast_.levels().level(locate, side, price);
        bool const same = expected.has_value() == got.has_value() &&
                          (!got || (got->total == expected->total &&
                                    got->orders == expected->orders));
        if (!same) [[unlikely]] {
            report("touched level", locate);
        }
    }

    // Every level of a side, in order: the oracle's map is best first, the fast book best last.
    template <typename Levels>
    void check_side(Locate locate, Side side, Levels const& expected) {
        auto const got = fast_.levels().levels(locate, side);
        bool same = got.size() == expected.size();
        std::size_t i = got.size();
        for (auto it = expected.begin(); same && it != expected.end(); ++it) {
            Level const& g = got[--i];
            same = LevelBook::price_of(side, g.key) == it->first &&
                   g.total == it->second.total && g.orders == it->second.orders;
        }
        if (!same) [[unlikely]] {
            report("side", locate);
        }
    }

    void report(char const* what, Locate locate) {
        if (differences_ < 5) {
            std::printf("difference (%s): locate %u after the message at file offset %zu\n", what,
                        static_cast<unsigned>(std::to_underlying(locate)), offset_);
        }
        ++differences_;
    }

    baseline::Books oracle_;
    FastBook fast_;
    std::uint64_t changes_ = 0;
    std::uint64_t differences_ = 0;
    std::uint64_t full_checks_ = 0;
    std::size_t offset_ = 0;
};

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <itch-file>\n", argv[0]);
        return 2;
    }
    char const* const path = argv[1];
    auto const fd = ::open(path, O_RDONLY);
    if (fd == -1) {
        std::fprintf(stderr, "itch_compare: %s: open failed (%s)\n", path, std::strerror(errno));
        return 1;
    }
    struct stat st{};
    if (::fstat(fd, &st) == -1 || st.st_size == 0) {
        std::fprintf(stderr, "itch_compare: %s: empty or unreadable\n", path);
        ::close(fd);
        return 1;
    }
    auto const size = static_cast<std::size_t>(st.st_size);
    auto const* const data = static_cast<std::byte const*>(
        ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0));
    ::close(fd);
    if (data == MAP_FAILED) {
        std::fprintf(stderr, "itch_compare: %s: mmap failed (%s)\n", path, std::strerror(errno));
        return 1;
    }

    auto const start = std::chrono::steady_clock::now();
    auto both = std::make_unique<Both>();
    Translator translator{*both};
    std::size_t messages = 0;
    auto const all = framer::messages(std::span<std::byte const>(data, size));
    auto it = all.begin();
    for (; it != framer::MessageSentinel{}; ++it) {
        both->set_offset(it.position());
        parser::parse(*it, translator);
        ++messages;
        if (messages % (std::size_t{1} << 24) == 0) {
            both->check_all(); // during the day, when the book is full
        }
    }
    if (it.position() != size) {
        both->mark_feed_untrusted(); // a truncated file
    }
    bool const ok = both->finish();
    std::chrono::duration<double> const elapsed = std::chrono::steady_clock::now() - start;
    std::printf("messages: %zu\nelapsed seconds: %.1f (both books and the checks)\n%s\n",
                messages, elapsed.count(), ok ? "OK" : "FAILED");
    return ok ? 0 : 1;
}
