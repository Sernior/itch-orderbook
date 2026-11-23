// Order index of the fast book: order reference -> Order, an open-addressing hash table.
//
// - The Order lives inside the slot: a lookup touches one place in memory, not a bucket and
//   then a node as std::unordered_map does.
// - Fibonacci hashing: home = (ref * 2^64/phi) >> (64 - log2 capacity). Neighbouring refs land
//   far apart and every bit of the ref counts, unlike ref & mask.
// - Linear probing; erase shifts later entries back (no tombstones), so probe runs never decay.
// - No ref value is reserved (the spec only says "day-unique"): a slot is empty when its shares
//   are 0, which a live order never has.
// - Sized to be at most a quarter full on a normal day: short probe runs, for twice the memory of
//   half full.
// - The capacity and a limit of orders are constructor arguments (configuration, chosen before
//   the open, so no message pays an allocation). The table never grows: the spec sets no limit
//   on live orders, so past the limit insert() refuses (Insert::full) and the fast book marks the
//   feed untrusted. The limit is below the capacity, so every probe run ends at an empty slot.
// - A wrong configuration throws std::invalid_argument at construction.
// - prefetch(ref) asks for the ref's home slot ahead of time.
//
// Positions returned by find() stay valid until the next erase (which may move entries); insert
// never moves one.
//
// Design history, measurements and rejected alternatives: docs/book.md.
#pragma once

#include "itch/book.hpp"
#include "itch/constants.hpp"
#include "itch/huge_array.hpp"
#include "itch/types.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>

namespace itch::book {

// What the fast book keeps per order: 12 bytes.
struct Order {
    Shares shares;       // > 0 while the order lives
    Price price;         // finds the order's level when shares are removed
    Locate locate;
    Side side;
};
static_assert(sizeof(Order) == 12);

class OrderIndex {
public:
    static constexpr std::size_t not_found = static_cast<std::size_t>(-1);

    // Named fields, so a call cannot swap them: OrderIndex({.capacity = c, .max_orders = m}).
    struct Size {
        std::size_t capacity;   // slots, rounded up to a power of two (at least 4)
        std::size_t max_orders; // fewer than the slots
    };

    explicit OrderIndex(Size size)
        : entries_(slots(size)), mask_{entries_.size() - 1},
          shift_{64 - static_cast<unsigned>(std::countr_zero(entries_.size()))},
          max_orders_{size.max_orders} {}

    // The position of `ref`, or not_found.
    [[nodiscard]] std::size_t find(OrderReference ref) const noexcept {
        for (std::size_t i = home(ref);; i = (i + 1) & mask_) {
            Entry const& e = entries_[i];
            if (e.order.shares == Shares{0}) {
                return not_found;
            }
            if (e.ref == ref) {
                return i;
            }
        }
    }

    // pos: from find(), not not_found. Read only: shares change through reduce().
    [[nodiscard]] Order const& order(std::size_t pos) const {
        assert(pos < entries_.size() && entries_[pos].order.shares != Shares{0});
        return entries_[pos].order;
    }

    enum class Insert : std::uint8_t {
        inserted,
        duplicate, // `ref` is already live
        full,      // the index already holds max_orders orders
    };

    // Adds `order` under `ref`; nothing changes unless the result is inserted. A duplicate is
    // found by the probe, so it is reported as duplicate even when the index is full.
    [[nodiscard]] Insert insert(OrderReference ref, Order const& order) {
        assert(order.shares != Shares{0} && "a live order has shares");
        for (std::size_t i = home(ref);; i = (i + 1) & mask_) {
            Entry& e = entries_[i];
            if (e.order.shares == Shares{0}) {
                if (size_ == max_orders_) [[unlikely]] {
                    return Insert::full;
                }
                e = Entry{order, ref};
                ++size_;
                return Insert::inserted;
            }
            if (e.ref == ref) {
                return Insert::duplicate;
            }
        }
    }

    struct Reduced {
        std::uint32_t removed; // min(n, the order's shares)
        bool gone;             // the order had no shares left and was erased
    };

    // Removes up to n shares from the order at pos (from find(), not not_found) and erases it
    // when none are left: the shares of an indexed order never reach 0 from outside.
    Reduced reduce(std::size_t pos, Shares n) {
        Shares& shares = entries_[pos].order.shares;
        std::uint32_t const had = std::to_underlying(shares);
        std::uint32_t const removed = std::min(std::to_underlying(n), had);
        shares = Shares{had - removed};
        bool const gone = removed == had;
        if (gone) {
            erase(pos);
        }
        return Reduced{removed, gone};
    }

    // Removes the order at pos (from find(), not not_found), whatever its shares. The book goes
    // through reduce(), which calls it when an order has no shares left; the tests call it too.
    void erase(std::size_t pos) {
        std::size_t hole = pos;
        // Move each later entry of the run into the hole unless its home lies in (hole, j]:
        // then it would end up before its home, where find() never looks.
        for (std::size_t j = (hole + 1) & mask_;; j = (j + 1) & mask_) {
            Entry const& e = entries_[j];
            if (e.order.shares == Shares{0}) {
                break;
            }
            std::size_t const k = home(e.ref);
            if (((j - k) & mask_) >= ((j - hole) & mask_)) {
                entries_[hole] = e;
                hole = j;
            }
        }
        entries_[hole].order.shares = Shares{0};
        --size_;
    }

    // Asks the CPU to load the home slot of `ref` and the next cache line into the cache;
    // changes nothing. The next line holds the slots that probe runs and erase's backward shift
    // read after the home one.
    // The address is an integer (bit_cast, + 64): a pointer past the end of the table would be
    // undefined even unused, and a prefetch of any address never faults.
    // asm volatile on x86-64: GCC 13 and 14 delete __builtin_prefetch when it is the only
    // effect of a non-inlined function (GCC PR 109985, "__builtin_prefetch ignored by GCC
    // 12/13"); with GCC 14 even always_inline did not keep it. tests/asm/ checks that the
    // instruction is there.
    void prefetch(OrderReference ref) const noexcept {
        auto const slot = std::bit_cast<std::uintptr_t>(entries_.data() + home(ref));
#if defined(__x86_64__)
        asm volatile("prefetcht0 (%0)" : : "r"(slot));
        asm volatile("prefetcht0 (%0)" : : "r"(slot + 64));
#else
        __builtin_prefetch(std::bit_cast<void const*>(slot));
        __builtin_prefetch(std::bit_cast<void const*>(slot + 64));
#endif
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return entries_.size(); }
    [[nodiscard]] std::size_t max_orders() const noexcept { return max_orders_; }

private:
    struct Entry {
        Order order;
        OrderReference ref;
    };
    static_assert(sizeof(Entry) == 24);

    [[nodiscard]] std::size_t home(OrderReference ref) const noexcept {
        return static_cast<std::size_t>((std::to_underlying(ref) * GOLDEN_RATIO_64) >>
                                        shift_);
    }

    // The number of slots; throws if the configuration is wrong (it comes from outside).
    static std::size_t slots(Size size) {
        if (size.capacity > (std::size_t{1} << 62)) {
            throw std::invalid_argument("OrderIndex: capacity too large");
        }
        std::size_t const n = std::bit_ceil(std::max(size.capacity, std::size_t{4}));
        if (size.max_orders >= n) {
            throw std::invalid_argument(
                "OrderIndex: max_orders must be below the slots, so every probe run ends");
        }
        return n;
    }

    HugeArray<Entry> entries_; // huge pages when large, every page touched at construction
    std::size_t mask_;
    unsigned shift_;
    std::size_t max_orders_;
    std::size_t size_ = 0;
};

} // namespace itch::book
