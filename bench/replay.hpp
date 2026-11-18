// Shared by the whole-day benchmarks: the input file, and the replay loops (framer -> parse ->
// Translator -> book), plain and with prefetch.
#pragma once

#include "itch/book.hpp"
#include "itch/framer.hpp"
#include "itch/parser.hpp"
#include "itch/types.hpp"
#include "itch/wire.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace itch::bench {

// All of $ITCH_FILE, mapped with mmap + MAP_POPULATE once; empty if unset or unreadable.
inline std::span<std::byte const> input() {
    static std::span<std::byte const> const data = [] {
        char const* path = std::getenv("ITCH_FILE");
        int const fd = path == nullptr ? -1 : ::open(path, O_RDONLY);
        if (fd == -1) {
            return std::span<std::byte const>{};
        }
        struct stat st{};
        ::fstat(fd, &st);
        auto const size = static_cast<std::size_t>(st.st_size);
        void* const map = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0);
        ::close(fd);
        if (map == MAP_FAILED) {
            return std::span<std::byte const>{};
        }
        return std::span<std::byte const>(static_cast<std::byte const*>(map), size);
    }();
    return data;
}

// Every message of `in` through the Translator into `book`; returns the number of messages.
template <typename Book>
[[gnu::noinline]] std::int64_t run(std::span<std::byte const> in, Book& book) {
    itch::book::Translator translator{book};
    std::int64_t n = 0;
    auto const messages = framer::messages(in);
    for (auto it = messages.begin(); it != framer::MessageSentinel{}; ++it) {
        parser::parse(*it, translator);
        ++n;
    }
    return n;
}

// Prefetches the slots a message will use, without branches on its type: the ref at offset 11,
// and for U also the new ref at offset 19 (for the others the same address again). For a type
// without a ref the 8 bytes are not a ref: a useless, harmless prefetch. The message is not
// parsed yet, so its length is checked here: a short one (no ITCH type is under 12 bytes, but the
// data comes from outside) is skipped, never read past its end.
template <typename Book>
void prefetch_refs(std::span<std::byte const> msg, Book const& book) {
    if (msg.size() < 19) [[unlikely]] {
        return;
    }
    std::size_t const second = (msg[0] == std::byte{'U'} && msg.size() >= 27) ? 19 : 11;
    book.prefetch(read_be<OrderReference>(msg.subspan<11, 8>()));
    book.prefetch(read_be<OrderReference>(msg.subspan(second).first<8>()));
}

// Like run(), but the framer stays `distance` (1..64) messages ahead of parse(): a ring holds the
// messages framed but not yet applied, and each is prefetched when it enters the ring. The order
// of the messages does not change. On a live feed the same works with the messages already
// received (never wait to fill the ring). See BookConfig::prefetch_distance for the value.
template <typename Book>
[[gnu::noinline]] std::int64_t run_ahead(std::span<std::byte const> in, Book& book,
                                         std::size_t distance) {
    itch::book::Translator translator{book};
    std::array<std::span<std::byte const>, 64> ring{};
    auto const messages = framer::messages(in);
    auto ahead = messages.begin();
    std::size_t queued = 0;
    for (; queued < distance && ahead != framer::MessageSentinel{}; ++queued, ++ahead) {
        ring[queued] = *ahead;
        prefetch_refs(ring[queued], book);
    }
    std::int64_t n = 0;
    for (std::size_t slot = 0; queued > 0; ++n, slot = (slot + 1 == distance) ? 0 : slot + 1) {
        std::span<std::byte const> const msg = ring[slot];
        if (ahead != framer::MessageSentinel{}) {
            ring[slot] = *ahead;
            prefetch_refs(ring[slot], book);
            ++ahead;
        } else {
            --queued;
        }
        parser::parse(msg, translator);
    }
    return n;
}

// The stock locate of a message: offset 1, 2 bytes big-endian, the same in every type, so it is
// read without parsing. A message too short to hold it (malformed) gives locate 0.
inline Locate locate_of(std::span<std::byte const> msg) {
    if (msg.size() < 3) [[unlikely]] {
        return unbound_locate;
    }
    return read_be<Locate>(msg.subspan<1, 2>());
}

// Like run_ahead(), with a second prefetch stage for the levels. When a message enters the ring
// (distance messages ahead): its order slots and its stock's level headers. Halfway (distance / 2
// messages ahead), when the headers have arrived: the best end of both sides of its stock.
template <typename Book>
[[gnu::noinline]] std::int64_t run_ahead2(std::span<std::byte const> in, Book& book,
                                          std::size_t distance) {
    itch::book::Translator translator{book};
    std::array<std::span<std::byte const>, 64> ring{};
    auto const messages = framer::messages(in);
    auto ahead = messages.begin();
    std::size_t queued = 0;
    for (; queued < distance && ahead != framer::MessageSentinel{}; ++queued, ++ahead) {
        ring[queued] = *ahead;
        prefetch_refs(ring[queued], book);
        book.prefetch_sides(locate_of(ring[queued]));
    }
    std::size_t const half = distance / 2;
    std::int64_t n = 0;
    std::size_t mid = half; // the slot halfway ahead
    for (std::size_t slot = 0; queued > 0; ++n, slot = (slot + 1 == distance) ? 0 : slot + 1,
                     mid = (mid + 1 == distance) ? 0 : mid + 1) {
        std::span<std::byte const> const msg = ring[slot];
        if (queued > half) {
            book.prefetch_best(locate_of(ring[mid]));
        }
        if (ahead != framer::MessageSentinel{}) {
            ring[slot] = *ahead;
            prefetch_refs(ring[slot], book);
            book.prefetch_sides(locate_of(ring[slot]));
            ++ahead;
        } else {
            --queued;
        }
        parser::parse(msg, translator);
    }
    return n;
}

} // namespace itch::bench
