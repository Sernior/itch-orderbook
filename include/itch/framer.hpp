#pragma once
#include <cassert>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ranges>
#include <span>

namespace itch::framer {

// Splits a block of length-prefixed messages and calls `callable` once per message.
// Wire format, repeated: [2-byte big-endian length][message of that length].
// The span passed to `callable` points into `input`: nothing is copied.
// Returns the number of bytes consumed. It stops early, leaving the rest unconsumed,
// at a truncated message or at a zero length (no ITCH message is empty).
//
// Deprecated: kept only as the push-style baseline in bench/bench_framer.cpp.
// Measured on 256 MiB of 12302019.NASDAQ_ITCH50 (Ryzen 5 7600X, -O3 -march=native):
//   GCC 13:   frame 12.8 ms (8.8 cycles/msg), messages() 11.3 ms (7.9 cycles/msg)
//   Clang 18: frame 11.3 ms,                  messages() 11.3 ms
// GCC's frame loop runs fewer instructions per message but one more cycle (lower IPC).
// Ruled out: benchmark order, cache warm-up, loop alignment, branch misses (0.3%),
// front-end stalls (2%), movbe (same with -mno-movbe), the counter store (same with a
// register sum). Both loops have the same data flow; GCC only rotates the loop differently
// (frame closes on `len != 0`, messages() on the bounds check). Both are back-end bound
// waiting on the length load, and frame waits one cycle more. llvm-mca's Zen 4 model
// predicts the opposite, so the cause is a hardware detail it does not capture.
// messages() is never slower and composes with std::views, so use it instead.
template <std::invocable<std::span<const std::byte>> T>
[[deprecated("use itch::framer::messages(); frame() is kept only as a benchmark baseline")]]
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

// Marks the end of iteration: no complete message is left.
struct MessageSentinel {};

// Pull-style alternative to `frame`: walks the same wire format one message at a time.
// `*it` is the current message (a span into the input), `++it` moves to the next one.
// Iteration stops at the same points as `frame`; `position()` then gives the bytes consumed.
class MessageIterator {
public:
    using value_type = std::span<const std::byte>;
    using difference_type = std::ptrdiff_t;

    MessageIterator() = default;
    explicit MessageIterator(std::span<const std::byte> input) : input_{input} { load(); }

    value_type operator*() const { return input_.subspan(pos_ + 2, len_); }

    MessageIterator& operator++() {
        assert(len_ != 0);
        pos_ += 2 + len_;
        load();
        return *this;
    }
    MessageIterator operator++(int) {
        MessageIterator old = *this;
        ++*this;
        return old;
    }

    friend bool operator==(const MessageIterator& a, const MessageIterator& b) {
        return a.input_.data() + a.pos_ == b.input_.data() + b.pos_;
    }
    friend bool operator==(const MessageIterator& it, MessageSentinel) { return it.len_ == 0; }

    // Offset of the current message's length prefix. At the end: the bytes consumed.
    std::size_t position() const { return pos_; }

private:
    // Reads the length prefix at pos_. Sets len_ = 0 (end) if no complete message is left.
    void load() {
        len_ = 0;
        if (input_.size() - pos_ < 2) {
            return;
        }
        std::uint16_t len_be;
        std::memcpy(&len_be, input_.data() + pos_, sizeof len_be);
        const std::size_t len = std::byteswap(len_be);
        if (len != 0 && input_.size() - pos_ - 2 >= len) {
            len_ = len;
        }
    }

    std::span<const std::byte> input_{};
    std::size_t pos_ = 0;
    std::size_t len_ = 0; // length of the current message; 0 means end
};

static_assert(std::forward_iterator<MessageIterator>);
static_assert(std::sentinel_for<MessageSentinel, MessageIterator>);

// The messages in `input` as a lazy view: `for (auto msg : messages(input))`,
// or composed, e.g. `messages(input) | std::views::take(n)`.
// To learn where iteration stopped, keep the iterator and call `position()`.
//
// Contract: incrementing or dereferencing the end iterator is undefined behaviour.
// load() relies on pos_ <= size so that `size - pos_` cannot wrap. One ++ too many breaks
// that: the check passes, memcpy reads past the input and the iterator can come back to life.
// Debug builds assert in operator++; Release does not check, for performance. A range-for
// never does this, and `pos_ + 2 > size` would remove the wrap at a cost measured on a full
// day with itch_count: GCC 0.376 -> 0.437 s (+16%), Clang 0.382 -> 0.407 s (+7%).
//
// Performance (256 MiB of 12302019.NASDAQ_ITCH50, Ryzen 5 7600X, -O3 -march=native):
//   ~7.85 cycles/message (11.3 ms, ~690 M msg/s) with GCC and Clang when counting by type
//   into memory; 7.5 cycles with a register-only body. Loads hit L1 ~97% (prefetcher).
// The limit is the format: the next message's position depends on this message's length,
// so every step waits for an L1 load (~4-5 cycles) + byteswap + add. Estimated floor:
// ~6-7 cycles (from typical Zen 4 latencies, not demonstrated). Hand-written assembly might
// gain 1-2 cycles (~15-25% of the framer), but the framer is ~1.4 ns of a ~50-100 ns
// per-message budget once the book exists.
// Independent streams (e.g. separate UDP packets) could be interleaved to overlap chains.
inline std::ranges::subrange<MessageIterator, MessageSentinel>
messages(std::span<const std::byte> input) {
    return {MessageIterator{input}, MessageSentinel{}};
}

static_assert(std::ranges::view<decltype(messages({}))>);
static_assert(std::ranges::borrowed_range<decltype(messages({}))>);

} // namespace itch::framer
