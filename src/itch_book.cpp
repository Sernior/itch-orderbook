// Builds the book of a whole ITCH 5.0 file with the oracle (framer -> parser -> Translator ->
// baseline::Books) and checks it:
// - the feed and every stock stay trusted;
// - no live order is left at the end of the day;
// - in continuous trading the book is never crossed (best bid above best ask); crosses while a
//   stock reopens and locked books (equal) are counted, not failures (see Verifier);
// - edge cases of the Change encoding: E/C/X of 0xFFFF'FFFF shares (all_shares), 0 shares.
// Prints AAPL's best bid and ask at the end of market hours.
// Usage: itch_book <itch-file>
#include "itch/book.hpp"
#include "itch/constants.hpp"
#include "itch/framer.hpp"
#include "itch/messages.hpp"
#include "itch/parser.hpp"
#include "itch/types.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <span>
#include <utility>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

using namespace itch;
using namespace itch::parser;
using itch::book::Change;
using itch::book::Translator;
using itch::book::baseline::Books;

constexpr StockSymbol aapl{0x4141'504c'2020'2020}; // "AAPL    "
constexpr std::size_t locates = LOCATE_COUNT;
constexpr std::size_t examples = 3;

double dollars(Price price) { return static_cast<double>(std::to_underlying(price)) / 10000.0; }

double hours(Timestamp t) { return static_cast<double>(std::to_underlying(t)) / 3.6e12; }

// The 8 ASCII bytes of a symbol, big-endian as on the wire, plus a terminating zero.
std::array<char, 9> name(StockSymbol stock) {
    std::array<char, 9> out{};
    auto const v = std::to_underlying(stock);
    for (std::size_t i = 0; i < 8; ++i) {
        out[i] = static_cast<char>((v >> (56 - (8 * i))) & 0xFF);
    }
    return out;
}

// The Book of the Translator: forwards to the oracle and checks the touched stock afterwards.
//
// Crossed books: when a stock enters the trading state (market open, or the end of a halt or a
// LULD pause), NASDAQ publishes the cross (Q) and the state (H 'T') with the same timestamp,
// but part of the cross's executions (C) come after them; until they do, the book is crossed.
// So after each (re)entry a stock is "reopening" until its book is first not crossed: a cross
// then is counted, not a failure. A cross outside reopening is a failure.
class Verifier {
public:
    void apply(Change const& change) {
        books_.apply(change);
        if (change.add_shares != Shares{0}) {
            track_level_total(change);
        }
        if (market_open_ && trading_[std::to_underlying(change.locate)]) {
            check_cross(change.locate);
        }
    }
    void mark_untrusted(Locate locate) { books_.mark_untrusted(locate); }
    void mark_feed_untrusted() { books_.mark_feed_untrusted(); }

    void set_time(Timestamp t) { now_ = t; }
    void set_market_open(bool open) {
        if (open && !market_open_) {
            reopening_.set();
            entered_.fill(now_);
        }
        market_open_ = open;
    }
    void set_trading(Locate locate, bool trading) {
        auto const l = std::to_underlying(locate);
        if (trading && !trading_[l]) {
            reopening_.set(l);
            entered_[l] = now_;
        }
        trading_[l] = trading;
    }

    [[nodiscard]] Books const& books() const { return books_; }

    // Returns true when every check passed. symbols: the stock of each locate (from R).
    bool report(std::array<StockSymbol, locates> const& symbols) const {
        std::size_t untrusted = 0;
        for (std::size_t l = 0; l < locates; ++l) {
            if (!books_.book(Locate{static_cast<std::uint16_t>(l)}).trusted) {
                if (untrusted < examples) {
                    std::printf("  untrusted stock: locate %zu\n", l);
                }
                ++untrusted;
            }
        }
        std::printf("feed trusted: %s\n", books_.feed_trusted() ? "yes" : "NO");
        std::printf("untrusted stocks: %zu\n", untrusted);
        std::printf("live orders at the end: %zu\n", books_.live_orders());
        std::printf("crossed (bid > ask) in continuous trading: %zu messages\n", crossed_);
        for (std::size_t l = 0; l < locates; ++l) {
            if (crossed_by_stock_[l] > 0) {
                std::printf("  %-8s locate %5zu: %u messages, first at %.6f h\n",
                            name(symbols[l]).data(), l, crossed_by_stock_[l],
                            hours(first_crossed_[l]));
            }
        }
        std::printf("crossed while reopening: %zu messages on %zu stocks; longest reopening "
                    "with a cross: %.6f s\n",
                    crossed_reopening_, crossed_reopening_stocks_.count(),
                    static_cast<double>(longest_reopening_ns_) / 1e9);
        std::printf("locked (bid == ask) in continuous trading: %zu messages\n", locked_);
        for (std::size_t l = 0; l < locates; ++l) {
            if (locked_by_stock_[l] > 0) {
                std::printf("  %-8s locate %5zu: %u messages\n", name(symbols[l]).data(), l,
                            locked_by_stock_[l]);
            }
        }
        std::printf("largest level total: %llu shares\n",
                    static_cast<unsigned long long>(max_level_total_));
        return books_.feed_trusted() && untrusted == 0 && books_.live_orders() == 0 &&
               crossed_ == 0;
    }

private:
    void track_level_total(Change const& change) {
        auto const& book = books_.book(change.locate);
        auto const total = [&](auto const& levels) -> std::uint64_t {
            auto const it = levels.find(change.price);
            return it == levels.end() ? 0 : it->second.total;
        };
        max_level_total_ = std::max({max_level_total_, total(book.bids), total(book.asks)});
    }

    void check_cross(Locate locate) {
        auto const bid = books_.best_bid(locate);
        auto const ask = books_.best_ask(locate);
        auto const l = std::to_underlying(locate);
        bool const crossed = bid && ask && bid->price > ask->price;
        if (reopening_[l]) {
            if (crossed) {
                ++crossed_reopening_;
                crossed_reopening_stocks_.set(l);
                reopening_crossed_.set(l);
                return;
            }
            reopening_.reset(l); // the first book not crossed: continuous trading from here
            if (reopening_crossed_[l]) {
                reopening_crossed_.reset(l);
                auto const d = std::to_underlying(now_) - std::to_underlying(entered_[l]);
                longest_reopening_ns_ = std::max(longest_reopening_ns_, d);
            }
        }
        if (crossed) {
            if (crossed_by_stock_[l] == 0) {
                first_crossed_[l] = now_;
            }
            ++crossed_;
            ++crossed_by_stock_[l];
        } else if (bid && ask && bid->price == ask->price) {
            ++locked_;
            ++locked_by_stock_[l];
        }
    }

    Books books_;
    Timestamp now_{};
    bool market_open_ = false;
    std::bitset<locates> trading_;
    std::bitset<locates> reopening_;
    std::bitset<locates> reopening_crossed_; // crossed at least once in the current reopening
    std::array<Timestamp, locates> entered_{}; // the last entry into trading
    std::size_t crossed_ = 0;
    std::array<std::uint32_t, locates> crossed_by_stock_{};
    std::array<Timestamp, locates> first_crossed_{};
    std::size_t crossed_reopening_ = 0;
    std::bitset<locates> crossed_reopening_stocks_;
    std::uint64_t longest_reopening_ns_ = 0;
    std::size_t locked_ = 0;
    std::array<std::uint32_t, locates> locked_by_stock_{};
    std::uint64_t max_level_total_ = 0;
};

// The Translator plus what the checks need: the time, market hours, trading states, AAPL, and
// counts of the edge cases. Each override counts, then calls the Translator's method.
class Runner : public Translator<Verifier> {
public:
    explicit Runner(Verifier& verifier) : Translator<Verifier>{verifier}, verifier_{&verifier} {}

    void on_add_order(AddOrder const& m) {
        seen(m.header);
        count_add(m.shares);
        Translator::on_add_order(m);
    }
    void on_add_order_with_mpid(AddOrderWithMPID const& m) {
        seen(m.header);
        count_add(m.shares);
        Translator::on_add_order_with_mpid(m);
    }
    void on_order_executed(OrderExecuted const& m) {
        seen(m.header);
        count_reduce(m.executed_shares);
        Translator::on_order_executed(m);
    }
    void on_order_executed_with_price(OrderExecutedWithPrice const& m) {
        seen(m.header);
        count_reduce(m.executed_shares);
        Translator::on_order_executed_with_price(m);
    }
    void on_order_cancel(OrderCancel const& m) {
        seen(m.header);
        count_reduce(m.cancelled_shares);
        Translator::on_order_cancel(m);
    }
    void on_order_delete(OrderDelete const& m) {
        seen(m.header);
        Translator::on_order_delete(m);
    }
    void on_order_replace(OrderReplace const& m) {
        seen(m.header);
        count_add(m.shares);
        Translator::on_order_replace(m);
    }
    void on_stock_directory(StockDirectory const& m) {
        symbols_[std::to_underlying(m.header.locate)] = m.stock;
        if (m.stock == aapl) {
            aapl_locate_ = m.header.locate;
        }
    }
    void on_stock_trading_action(StockTradingAction const& m) {
        seen(m.header);
        verifier_->set_trading(m.header.locate, m.trading_state == TradingState::trading);
    }
    void on_system_event(SystemEvent const& m) {
        if (m.event_code == EventCode::start_of_market_hours) {
            verifier_->set_market_open(true);
        } else if (m.event_code == EventCode::end_of_market_hours) {
            verifier_->set_market_open(false);
            if (aapl_locate_) {
                aapl_bid_ = verifier_->books().best_bid(*aapl_locate_);
                aapl_ask_ = verifier_->books().best_ask(*aapl_locate_);
            }
        }
    }

    [[nodiscard]] std::array<StockSymbol, locates> const& symbols() const { return symbols_; }

    void report() const {
        std::printf("E/C/X of 0xFFFF'FFFF shares (read as all_shares): %zu\n", reduce_all_);
        std::printf("E/C/X of 0 shares: %zu\n", reduce_zero_);
        std::printf("A/F/U of 0 shares: %zu\n", add_zero_);
        std::printf("largest A/F/U shares: %u\n", max_add_);
        if (aapl_bid_ && aapl_ask_) {
            std::printf("AAPL at the end of market hours: bid %.4f x %llu, ask %.4f x %llu\n",
                        dollars(aapl_bid_->price),
                        static_cast<unsigned long long>(aapl_bid_->level.total),
                        dollars(aapl_ask_->price),
                        static_cast<unsigned long long>(aapl_ask_->level.total));
        } else {
            std::printf("AAPL at the end of market hours: no bid or no ask\n");
        }
    }

private:
    void seen(Header const& h) { verifier_->set_time(h.timestamp); }
    void count_add(Shares s) {
        auto const n = std::to_underlying(s);
        add_zero_ += n == 0 ? 1 : 0;
        max_add_ = std::max(max_add_, n);
    }
    void count_reduce(Shares s) {
        reduce_all_ += s == itch::book::all_shares ? 1 : 0;
        reduce_zero_ += s == Shares{0} ? 1 : 0;
    }

    Verifier* verifier_;
    std::array<StockSymbol, locates> symbols_{};
    std::optional<Locate> aapl_locate_;
    std::optional<itch::book::baseline::PriceLevel> aapl_bid_;
    std::optional<itch::book::baseline::PriceLevel> aapl_ask_;
    std::size_t reduce_all_ = 0;
    std::size_t reduce_zero_ = 0;
    std::size_t add_zero_ = 0;
    std::uint32_t max_add_ = 0;
};

static_assert(MessageHandler<Runner>);

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <itch-file>\n", argv[0]);
        return 2;
    }
    char const* const path = argv[1];

    auto const fd = ::open(path, O_RDONLY);
    if (fd == -1) {
        std::fprintf(stderr, "itch_book: %s: open failed (%s)\n", path, std::strerror(errno));
        return 1;
    }
    struct stat st{};
    if (::fstat(fd, &st) == -1) {
        std::fprintf(stderr, "itch_book: %s: fstat failed (%s)\n", path, std::strerror(errno));
        ::close(fd);
        return 1;
    }
    auto const size = static_cast<std::size_t>(st.st_size);
    if (size == 0) { // mmap rejects a zero length with a vague EINVAL
        std::fprintf(stderr, "itch_book: %s: file is empty\n", path);
        ::close(fd);
        return 1;
    }
    auto const* const data = static_cast<std::byte const*>(
        ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0));
    if (data == MAP_FAILED) {
        std::fprintf(stderr, "itch_book: %s: mmap failed (%s)\n", path, std::strerror(errno));
        ::close(fd);
        return 1;
    }
    ::close(fd); // the mapping keeps its own reference to the file

    auto const start = std::chrono::steady_clock::now();
    Verifier verifier;
    Runner runner{verifier};
    std::size_t total = 0;
    auto const messages = itch::framer::messages(std::span<std::byte const>(data, size));
    auto it = messages.begin();
    for (; it != itch::framer::MessageSentinel{}; ++it) {
        parse(*it, runner);
        ++total;
    }
    std::chrono::duration<double> const elapsed_seconds = std::chrono::steady_clock::now() - start;

    std::size_t const remaining = size - it.position();
    if (remaining > 0) {
        std::fprintf(stderr, "itch_book: %s: %zu bytes remaining after last complete message\n",
                     path, remaining);
        verifier.mark_feed_untrusted(); // a truncated file
    }

    std::printf("messages: %zu\n", total);
    bool const ok = verifier.report(runner.symbols());
    runner.report();
    std::printf("\nelapsed seconds: %.3f (framer + parser + oracle + checks)\n",
                elapsed_seconds.count());
    std::printf("%s\n", ok ? "OK" : "FAILED");
    return ok ? 0 : 1;
}
