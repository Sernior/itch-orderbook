// Parses a whole ITCH 5.0 file with itch::parser::parse() and checks the result:
// - every message reaches the handler method of its type byte (counts compared with a plain
//   count of the type bytes, as itch_count does);
// - no malformed and no unknown message;
// - timestamps below 24 hours and never decreasing;
// - buy/sell 'B' or 'S' on Add Orders; prices at most 200,000.0000, the spec's maximum.
// Every violation is counted and the first few are printed (file offset, type, size); the run
// always goes to the end of the file. Exit code 1 if any check fails.
// Usage: itch_check <itch-file>
#include "itch/framer.hpp"
#include "itch/messages.hpp"
#include "itch/parser.hpp"
#include "itch/types.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <utility>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

using namespace itch;
using namespace itch::parser;

enum class Violation : std::uint8_t {
    malformed,
    unknown,
    timestamp_too_large,
    timestamp_decreasing,
    bad_side,
    price_too_large,
};
constexpr std::array<char const*, 6> violation_names{
    "malformed", "unknown type", "timestamp >= 24 h", "timestamp decreasing",
    "buy/sell not B or S", "price > 200,000.0000"};
constexpr std::size_t examples_per_violation = 3;

constexpr std::uint64_t day_ns = 86'400'000'000'000;
constexpr std::uint32_t max_price = 2'000'000'000; // 200,000.0000 with 4 implied decimals

// The handler: counts each message under the type of the method that received it, and checks
// the decoded fields. Call set_offset() before each parse(), for the examples.
class Checker {
public:
    void set_offset(std::size_t offset) noexcept { offset_ = offset; }

    void on_add_order(AddOrder const& m) {
        seen(m.header);
        check_side(m.header.type, m.buy_sell);
        check_price(m.header.type, m.price);
    }
    void on_add_order_with_mpid(AddOrderWithMPID const& m) { on_add_order(m); }
    void on_stock_directory(StockDirectory const& m) { seen(m.header); }
    void on_order_executed(OrderExecuted const& m) { seen(m.header); }
    void on_order_executed_with_price(OrderExecutedWithPrice const& m) {
        seen(m.header);
        check_price(m.header.type, m.execution_price);
    }
    void on_order_cancel(OrderCancel const& m) { seen(m.header); }
    void on_order_delete(OrderDelete const& m) { seen(m.header); }
    void on_order_replace(OrderReplace const& m) {
        seen(m.header);
        check_price(m.header.type, m.price);
    }
    void on_system_event(SystemEvent const& m) { seen(m.header); }
    void on_stock_trading_action(StockTradingAction const& m) { seen(m.header); }
    void on_trade(Trade const& m) {
        seen(m.header);
        check_price(m.header.type, m.price);
    }
    void on_cross_trade(CrossTrade const& m) {
        seen(m.header);
        check_price(m.header.type, m.cross_price);
    }
    // Recognised but not decoded: the length is right, so the 11-byte header can be read.
    void on_other(MessageType /*type*/, std::span<std::byte const> msg) {
        seen(decode_header(msg.first<header_size>()));
    }
    void on_malformed(MessageType type, std::span<std::byte const> msg) {
        violation(Violation::malformed, type, msg.size());
    }
    void on_unknown(MessageType type, std::span<std::byte const> msg) {
        violation(Violation::unknown, type, msg.size());
    }

    [[nodiscard]] std::array<std::size_t, 256> const& counts() const noexcept { return counts_; }

    // Prints the violations; returns true if there were none.
    [[nodiscard]] bool report() const {
        bool clean = true;
        for (std::size_t v = 0; v < violation_names.size(); ++v) {
            std::fprintf(stdout, "%-22s %zu\n", violation_names[v], violations_[v]);
            for (std::size_t i = 0; i < std::min(violations_[v], examples_per_violation); ++i) {
                Example const& e = examples_[v][i];
                std::fprintf(stdout, "    at offset %zu: type '%c'", e.offset, e.type);
                if (e.size > 0) { // known only for messages that were not decoded
                    std::fprintf(stdout, ", %zu bytes", e.size);
                }
                std::fprintf(stdout, "\n");
            }
            clean = clean && violations_[v] == 0;
        }
        return clean;
    }

private:
    struct Example {
        std::size_t offset;
        char type;
        std::size_t size;
    };

    void seen(Header const& h) {
        ++counts_[std::to_underlying(h.type)];
        auto const ns = std::to_underlying(h.timestamp);
        if (ns >= day_ns) {
            violation(Violation::timestamp_too_large, h.type, 0);
        }
        if (ns < last_timestamp_) {
            violation(Violation::timestamp_decreasing, h.type, 0);
        }
        last_timestamp_ = ns;
    }
    void check_side(MessageType type, BuySell side) {
        if (side != BuySell::buy && side != BuySell::sell) {
            violation(Violation::bad_side, type, 0);
        }
    }
    void check_price(MessageType type, Price price) {
        if (std::to_underlying(price) > max_price) {
            violation(Violation::price_too_large, type, 0);
        }
    }
    void violation(Violation v, MessageType type, std::size_t size) {
        auto const i = std::to_underlying(v);
        if (violations_[i] < examples_per_violation) {
            examples_[i][violations_[i]] =
                Example{offset_, static_cast<char>(std::to_underlying(type)), size};
        }
        ++violations_[i];
    }

    std::size_t offset_ = 0;
    std::uint64_t last_timestamp_ = 0;
    std::array<std::size_t, 256> counts_{};
    std::array<std::size_t, violation_names.size()> violations_{};
    std::array<std::array<Example, examples_per_violation>, violation_names.size()> examples_{};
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
        std::fprintf(stderr, "itch_check: %s: open failed (%s)\n", path, std::strerror(errno));
        return 1;
    }
    struct stat st{};
    if (::fstat(fd, &st) == -1) {
        std::fprintf(stderr, "itch_check: %s: fstat failed (%s)\n", path, std::strerror(errno));
        ::close(fd);
        return 1;
    }
    auto const size = static_cast<std::size_t>(st.st_size);
    if (size == 0) { // mmap rejects a zero length with a vague EINVAL
        std::fprintf(stderr, "itch_check: %s: file is empty\n", path);
        ::close(fd);
        return 1;
    }
    auto const* const data = static_cast<std::byte const*>(
        ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0));
    if (data == MAP_FAILED) {
        std::fprintf(stderr, "itch_check: %s: mmap failed (%s)\n", path, std::strerror(errno));
        ::close(fd);
        return 1;
    }
    ::close(fd); // the mapping keeps its own reference to the file

    auto const start = std::chrono::steady_clock::now();
    Checker checker;
    std::array<std::size_t, 256> type_bytes{}; // the plain count, as itch_count does
    auto const messages = itch::framer::messages(std::span<std::byte const>(data, size));
    auto it = messages.begin();
    for (; it != itch::framer::MessageSentinel{}; ++it) {
        std::span<std::byte const> const msg = *it;
        ++type_bytes[std::to_integer<std::uint8_t>(msg[0])];
        checker.set_offset(it.position());
        parse(msg, checker);
    }
    auto const finish = std::chrono::steady_clock::now();
    std::chrono::duration<double> const elapsed_seconds = finish - start;

    bool ok = true;
    std::size_t const remaining = size - it.position();
    if (remaining > 0) {
        std::fprintf(stderr, "itch_check: %s: %zu bytes remaining after last complete message\n",
                     path, remaining);
        ok = false;
    }

    // Malformed and unknown messages are not counted by the checker, so they show up here too.
    std::size_t total = 0;
    std::fprintf(stdout, "type  type bytes   parsed\n");
    for (std::size_t i = 0; i < type_bytes.size(); ++i) {
        if (type_bytes[i] > 0 || checker.counts()[i] > 0) {
            bool const same = type_bytes[i] == checker.counts()[i];
            std::fprintf(stdout, "%c  %12zu %12zu%s\n", static_cast<char>(i), type_bytes[i],
                         checker.counts()[i], same ? "" : "  MISMATCH");
            ok = ok && same;
            total += type_bytes[i];
        }
    }
    std::fprintf(stdout, "total: %zu\n\n", total);

    ok = checker.report() && ok;

    std::fprintf(stdout, "\nelapsed seconds: %.6f (framer + parser + checks)\n",
                 elapsed_seconds.count());
    std::fprintf(stdout, "messages/s: %.0f\n",
                 static_cast<double>(total) / elapsed_seconds.count());
    std::fprintf(stdout, "%s\n", ok ? "OK" : "FAILED");
    return ok ? 0 : 1;
}
