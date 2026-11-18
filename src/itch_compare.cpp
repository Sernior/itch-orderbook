// Runs the fast book and the oracle side by side on a whole ITCH 5.0 file and compares them:
// after every book message, the best bid, best ask and trust of the stock it touched; at the end,
// every stock, the feed trust and the live orders. Each message is framed and parsed once and the
// same Change goes to both books. Exit code 1 on any difference.
// Usage: itch_compare <itch-file>
#include "itch/book.hpp"
#include "itch/constants.hpp"
#include "itch/fast_book.hpp"
#include "itch/framer.hpp"
#include "itch/level_book.hpp"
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
    void reserve(Locate locate) { fast_.reserve(locate); }
    void apply(Change const& change) {
        oracle_.apply(change);
        fast_.apply(change);
        ++changes_;
        check(change.locate);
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

    // Returns true when the books agree everywhere.
    bool finish() {
        for (std::size_t l = 0; l < LOCATE_COUNT; ++l) {
            check(Locate{static_cast<std::uint16_t>(l)});
        }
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
            if (differences_ < 5) {
                std::printf("difference: locate %u after the message at file offset %zu\n",
                            static_cast<unsigned>(std::to_underlying(locate)), offset_);
            }
            ++differences_;
        }
    }

    baseline::Books oracle_;
    FastBook fast_;
    std::uint64_t changes_ = 0;
    std::uint64_t differences_ = 0;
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
