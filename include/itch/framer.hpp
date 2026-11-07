// Message framer for ITCH 5.0 data: splits a buffer of length-prefixed messages.
//
// Wire format, repeated: [2-byte big-endian length][message of that length]. The length
// prefix comes from the transport (the NASDAQ file, a MoldUDP64 block), not from the ITCH
// spec, which starts at the message type byte.
//
// Entry point: messages(input), a lazy view of the messages as spans into `input`. Nothing
// is copied. Iteration stops at a truncated message or at a zero length (no ITCH message is
// empty); the iterator's position() then gives the bytes consumed.
//
// Current design, in short:
// - Pull (an iterator) instead of push (a callback): composes with std::views and is faster.
// - MessageIterator stores three pointers, not a span + offset: faster and stable across
//   compilers and surrounding code.
// - Our own contract violations (++ on the end iterator) get an assert, no Release check.
// - baseline::frame() at the bottom is the push version, kept only for the benchmark.
//
// History, measurements and rejected alternatives: docs/framer.md.
#pragma once

#include <bit>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ranges>
#include <span>

namespace itch::framer {

// Marks the end of iteration: no complete message is left.
struct MessageSentinel {};

// Walks the wire format one message at a time.
// `*it` is the current message (a span into the input), `++it` moves to the next one.
// At the end, `position()` gives the bytes consumed.
class MessageIterator {
public:
    using value_type = std::span<const std::byte>;
    using difference_type = std::ptrdiff_t;

    MessageIterator() = default;
    // `input` is the whole buffer, not one message.
    explicit MessageIterator(std::span<const std::byte> input)
    : begin_{input.data()}
    , end_{input.data() + input.size()}
    , current_{begin_}
    { load(); }

    value_type operator*() const { return value_type(current_ + 2, len_); }

    MessageIterator& operator++() {
        assert(len_ != 0 && "incrementing the end iterator is undefined behaviour");
        current_ += 2 + len_;
        load();
        return *this;
    }
    MessageIterator operator++(int) {
        MessageIterator old = *this;
        ++*this;
        return old;
    }

    friend bool operator==(const MessageIterator& a, const MessageIterator& b) {
        return a.current_ == b.current_;
    }
    friend bool operator==(const MessageIterator& it, MessageSentinel) { return it.len_ == 0; }

    // Offset of the current message's length prefix. At the end: the bytes consumed.
    std::size_t position() const { return static_cast<std::size_t>(current_ - begin_); }

private:
    // Reads the length prefix at current_. Sets len_ to that length if the whole message
    // fits before end_, otherwise to 0 (end). A zero length prefix also gives 0.
    void load() {
        len_ = 0;
        if (end_ - current_ < 2) {
            return;
        }
        std::uint16_t len_be;
        std::memcpy(&len_be, current_, sizeof len_be);
        const std::size_t len = std::byteswap(len_be);
        // end_ - current_ >= 2 here, so the cast cannot wrap.
        if (static_cast<std::size_t>(end_ - current_ - 2) >= len) {
            len_ = len;
        }
    }

    const std::byte* begin_ = nullptr;
    const std::byte* end_ = nullptr;
    const std::byte* current_ = nullptr;
    std::size_t len_ = 0; // length of the current message; 0 means end
};

static_assert(std::forward_iterator<MessageIterator>);
static_assert(std::sentinel_for<MessageSentinel, MessageIterator>);

// The messages in `input` as a lazy view: `for (auto msg : messages(input))`,
// or composed, e.g. `messages(input) | std::views::take(n)`.
// To learn where iteration stopped, keep the iterator and call `position()`.
//
// Contract: incrementing or dereferencing the end iterator is undefined behaviour, as with
// STL iterators. Debug builds assert in operator++; Release does not check. A range-for
// never does this.
//
// Performance (Ryzen 5 7600X, -O3 -march=native, GCC 13 and Clang 18, measured 2026-11-07):
// ~7.6 cycles per message (256 MiB in 11.0 ms); a full day, 268,744,780 messages, in 0.37 s.
// The limit is the format: the next message's position depends on this message's length,
// so every step waits for an L1 load + byteswap + add. Estimated floor ~6-7 cycles, not
// demonstrated. Independent streams (e.g. separate UDP packets) could be interleaved to
// overlap these chains.
inline std::ranges::subrange<MessageIterator, MessageSentinel>
messages(std::span<const std::byte> input) {
    return {MessageIterator{input}, MessageSentinel{}};
}

static_assert(std::ranges::view<decltype(messages({}))>);
static_assert(std::ranges::borrowed_range<decltype(messages({}))>);

// Reference implementations, kept for benchmarks and tests. Not for production code.
namespace baseline {

// Push-style version of messages(): calls `callable` once per message and returns the
// bytes consumed. Same wire format, same stopping points. messages() is faster with both
// GCC and Clang (docs/framer.md); this one is the comparison point in bench/bench_framer.cpp.
template <std::invocable<std::span<const std::byte>> T>
std::size_t frame(std::span<const std::byte> input, T&& callable) {
    std::size_t pos = 0;
    while (input.size() - pos >= 2) {
        std::uint16_t len_be;
        std::memcpy(&len_be, input.data() + pos, sizeof len_be);
        const std::size_t len = std::byteswap(len_be);

        if (len == 0 || input.size() - pos - 2 < len) {
            break;
        }
        callable(input.subspan(pos + 2, len));
        pos += 2 + len;
    }
    return pos;
}

} // namespace baseline

} // namespace itch::framer
