# Book

`include/itch/book.hpp` (`Change`, `Translator`, the reference book `baseline::Books`),
`fast_book.hpp`, `order_index.hpp`, `level_book.hpp`, `book_config.hpp`, `huge_array.hpp`.

## What it does

For every stock, an aggregated book: on each side, the price levels with their total shares and
number of orders, and the best bid and ask. The input is the order messages A, F, E, C, X, D, U.

Two books take the same input: the reference book, on `std::map` and `std::unordered_map`, simple
enough to be obviously right, and the fast book. `itch_compare` applies every message to both and
compares them: no difference on either day.

## Design

**One operation: the `Change`.** Every book message becomes "remove n shares from an order, then
add an order", either part possibly empty. The `Translator`, a parser handler, builds it; both
books apply it, with one code path for all seven messages.

| Message | Remove | Add |
|---|---|---|
| A, F | none | the new order |
| E, C, X | n shares | none |
| D | all | none |
| U | all | the new order, on the removed order's side |

**Only the specification is a constraint.** Order references are 8 bytes and unique within the day;
they are not promised to increase (that sentence left the specification in 2009). Any reference,
price and order of arrival is handled. The two days of data only evaluate designs and choose
defaults.

**Trust.** A structural error (a malformed message, an unknown type, a truncated file) makes the
feed untrusted. A meaning error (an unknown order, an order on another stock, more shares removed
than the order has, a reused reference, an invalid side) makes only its stock untrusted. An
untrusted stock keeps being updated, but its prices should not be used.

**Orders: `OrderIndex`.** An open-addressing table with the 12-byte `Order` (shares, price, locate,
side) inside its 24-byte slot, so a lookup touches one place in memory. Fibonacci hashing (the
reference times 2^64/phi, high bits kept) spreads neighbouring references; libstdc++'s `std::hash`
of an integer is the identity. Linear probing, and deletion by shifting the run back (Knuth's
Algorithm R): no tombstones, so probe runs do not decay during the day. A slot is empty when its
shares are 0, so no reference value is reserved.

**Levels: `LevelBook`.** Per stock and side, 16-byte levels (key, orders, total) sorted with the
best at the back, where most changes land: 47-48% of adds at the best level, 82-85% within 8. The
key is the price for bids and its complement for asks, so both sides share one comparison. The
last 8 levels, one cache line, are searched one by one, the rest by binary search. An order keeps
its price, so a remove finds its level without a handle.

**Prefetch.** The replay loop frames 8 messages ahead of the one being applied. When a message
enters the ring, its order slots, the line after them and its stock's level headers are
requested; halfway, the best line of both sides. 8 is about the memory latency divided by the time
per message, a property of the machine (`BookConfig::prefetch_distance`; 4 to 24 within 10%). The
prefetch is an `asm volatile("prefetcht0")`: GCC 13 and 14 delete `__builtin_prefetch` when it is
the only effect of a function that is not inlined (GCC PR 109985), and `tests/asm/` checks that the
instruction is there.

**Memory before the open.** All of it, about 1.3 GiB, is taken at construction in `HugeArray`s
(`mmap`, aligned to 2 MiB, transparent huge pages, every page touched): the order table, 2^25 slots
(768 MiB); a block of 256 levels for every side of every possible stock (512 MiB); a growth arena
for deeper sides (64 MiB). Nothing is allocated after the open.

**Running out of capacity.** The order table takes at most 2^23 live orders, so a probe always
ends at an empty slot; past that the feed becomes untrusted, since every stock's next order would
be refused too. A full growth arena makes only the stock that needed it untrusted. `exhausted()`
says which; a wrong configuration throws at construction.

## Measured

Two days: 2019-12-30 (8,251,407,909 bytes, 268,744,780 messages) and 2019-01-30 (11,245,883,092
bytes, 368,366,634 messages). "ns per message" is a whole day through framer, parser and book,
divided by the messages. Setups: [setups.md](setups.md).

Setup `quiet`, 2026-11-23, GCC / Clang:

| ns per message | 2019-12-30 | 2019-01-30 |
|---|---|---|
| reference book | 173 / 173 | 159 / 163 |
| fast book | 30.0-30.2 / 28.6-29.0 | 28.6-28.9 / 27.6-27.7 |

How the fast book got there, 2019-12-30, GCC / Clang (setup `pinned` up to huge pages, 2026-11-18;
`isolated` for the next two steps, 2026-11-22; each step against the previous one, interleaved;
the last row is the same code in setup `quiet`):

| Step | ns per message |
|---|---|
| no prefetch | 70.1 / 69.1 |
| prefetch of the order slots | 41.6 / 39.7 |
| plus the level headers and the best levels | 38.6-38.9 / 37.1-37.5 |
| plus the line after the order slot | 34.7-35.1 / 33.6-33.8 |
| plus huge pages for the order table | 34.4-34.5 / 32.7-32.8 |
| levels without the heap (`isolated`: 34.3-34.5 / 32.7-32.9 before) | 33.5-33.7 / 32.5 |
| 2^25 slots instead of 2^23 | 30.4-30.5 / 29.2-29.3 |
| the same code, setup `quiet` (2026-11-23) | 30.0-30.2 / 28.6-29.0 |

The line after the order slot: probe runs and the backward shift read past the home slot; demand
loads from DRAM went from about 44 to 25 million a day. The order table size: 2^24 slots were
2.0-2.3 ns faster than 2^23, 2^25 2.6-3.0, 2^26 at most 0.3 more for twice the memory; at 2^25
the busiest day is 6% full.

**Where the time goes: memory.** Several experiments removed mispredicted branches without saving
time, while each extra cache line cost time (below).

**One message alone** (`latency_book`): each message timed alone between two fenced reads of the
time-stamp counter, parsing and applying it only. This includes about 15.7 ns of reading the clock,
and on this CPU the counter advances in steps of about 10 ns, so times below about 200 ns fall on a
10 ns grid. It is not comparable with ns per message, where consecutive messages overlap.
Setup `quiet`, 2026-11-23, GCC / Clang, ns:

| | 2019-12-30 | 2019-01-30 |
|---|---|---|
| p99 | 136 / 136 | 123 / 123 |
| p99.9 | 300 / 300 | 232 / 204 |
| p99.99 | 464 / 464 | 423 / 409 |

**The tail.** p99.99 went from 818-928 ns to 409-464 in four steps:

| Step | p99.99, ns |
|---|---|
| setup `pinned` | 818-928 |
| setup `isolated`: no timer tick, no preemption (2026-11-22) | 518-600 |
| levels without the heap, larger order table (`isolated`) | 464-518 |
| setup `quiet` (2026-11-23, the table above) | 409-464 |

In `pinned` most messages over 1 µs were the 1 kHz tick and preemption. Taking the levels' memory
before the open removed the page faults (about 18,000 a day to 0). Of the 1,000-2,500 messages a
day still over 1 µs, most insert a level far from the best, which moves every level between it and
the best: 80-87% of the slow A and F insert 256 or more levels away, against 0.04-0.05% of all A and
F.

## Tried and dropped

ns per message on 2019-12-30, GCC / Clang, against the version of the time, interleaved.

| Idea | Result |
|---|---|
| `std::unordered_map` for the orders (book without levels) | 100 / 97 ns, against 38 / 39 for open addressing |
| tombstones instead of the backward shift | 54.5 / 53.7 ns; purging them took up to 84 ms in one message |
| growing the order table during the day | a rehash took up to 37 ms; replaced by a size fixed before the open |
| binary search only, no linear part | 45.3-45.6 / 43.7-44.2 against 38.7-39.4 / 37.3-38.4 |
| branch-free binary search (`cmov`), with and without prefetching both next keys | 0.2-1.7 ns slower |
| counting the levels above the price in the last 8, no loop exit | 0.5 fewer mispredictions, Clang 3 to 6 ns slower |
| keys in their own array, the last 16 compared with AVX-512 | 0.8 fewer mispredictions, 0.67 more L1 misses; GCC equal, Clang 1.1-1.8 ns slower |
| prefetch of the second reference only for U | GCC 0.3-0.6 faster, Clang 0.4-1 slower |
| both sides' headers of a stock in one cache line (`alignas(64)`) | at most 0.3 ns, within noise |
| no load check in the order table | at most 0.4 ns; the check stays |
| leaving `LevelBook::remove` to the inliner | Clang 18 does not inline it (cost 290, threshold 250): 0.3-1.2 ns slower, so `always_inline` |
