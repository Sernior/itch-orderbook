# Book: design and measurements

Notes on `include/itch/book.hpp` (the `Change`, the `Translator` and the oracle
`baseline::Books`), `fast_book.hpp`, `order_index.hpp`, `level_book.hpp`, `book_config.hpp` and
`huge_array.hpp`: why the book looks the way it does, how it was checked, and what it costs.

Measurement conditions as in [framer.md](framer.md#measurement-conditions), with two days of data:

| Day | Bytes | Messages |
|---|---|---|
| `12302019.NASDAQ_ITCH50` (2019-12-30) | 8,251,407,909 | 268,744,780 |
| `01302019.NASDAQ_ITCH50` (2019-01-30) | 11,245,883,092 | 368,366,634 |

"ns per message" is always the whole pipeline over a whole day: framer, parser, `Translator` and
book, the file mapped with `mmap` + `MAP_POPULATE`. Benchmarks: `bench/bench_book.cpp` (the book)
and `bench/bench_order_index.cpp` (the order index alone, a book without levels), one iteration
per day, with `bench/replay.hpp` for the input and the replay loops. Correctness tools:
`itch_book` (the oracle on a day, with checks) and `itch_compare` (the fast book against the
oracle after every message).

## The job

Rebuild every stock's book from the order messages (A, F, E, C, X, D, U): for each side, price
levels with total shares and number of orders; queries for the best bid and ask. Prices and
references are trusted only as far as the spec promises.

## The book today

The dated sections below are a log, in the order things were tried. This is where they ended up.

- **Input**: one `Change` per book message, "remove n shares from an order, then add an order",
  built by the `Translator` ([design](#2026-11-17-design)).
- **Orders** (`OrderIndex`): open addressing, the 12-byte `Order` inside a 24-byte slot,
  Fibonacci hashing, linear probing, deletion by backward shift; 2^25 slots, at most 2^23 live
  orders, 6% full on these days ([order index](#2026-11-17-the-order-index),
  [without rehash](#2026-11-22-order-index-without-rehash)).
- **Levels** (`LevelBook`): per stock and side, 16-byte levels sorted with the best at the back;
  bids keyed by price, asks by its complement; the last 8 searched one by one, the rest by binary
  search. A fixed block of 256 per side, then a growth arena ([levels](#2026-11-18-the-levels),
  [without the heap](#2026-11-22-levels-without-the-heap)).
- **Prefetch**: the replay loop runs 8 messages ahead. When a message enters the ring, its order
  slots, the line after them and its stock's level headers are requested; halfway, the best levels
  ([fast book](#2026-11-18-the-fast-book)).
- **Memory**: about 1.3 GiB, all taken and touched at construction, on huge pages; nothing is
  allocated after the open.
- **Trust**: a malformed message makes the feed untrusted, an inconsistent one its stock; a full
  order table the feed, a full growth arena the stock, each recorded in `exhausted()`
  ([running out of capacity](#2026-11-23-running-out-of-capacity)).
- **Checked**: `itch_compare` against the oracle, every touched level after every message and the
  whole book every 2^24 messages, 0 differences on both days
  ([itch_compare](#2026-11-23-itch_compare-checks-every-level)).
- **Cost**: 27.6-30.2 ns per message; one message alone, raw, p99 123-136 ns and p99.99 409-464 ns
  ([numbers](#2026-11-23-the-numbers-of-the-readme), [tail](#2026-11-22-the-latency-tail)).

## 2026-11-17: design

**One operation for every message: the `Change`.** Each book message becomes "remove n shares from
an order, then add a new order", either part possibly empty:

| Message | Remove | Add |
|---|---|---|
| A, F | none | the new order |
| E, C | n executed | none |
| X | n cancelled | none |
| D | all | none |
| U | all | the new order, on the removed order's side |

The `Translator` (a parser handler) turns each decoded message into a `Change`; both books take
`Change`s. One translator serves both, and the two books can be compared message by message.

**`all_shares` is the largest `Shares` value** and means "the whole order", so
`min(remove, order.shares)` needs no special case. An E, C or X of exactly 0xFFFF'FFFF shares would
read as "the whole order" too: none on either day (`itch_book`), and the largest A, F or U is
999,999 shares.

**Only what the spec guarantees becomes a constraint of the code.** Order references are 8 bytes
and day-unique; the spec's revision history shows that "the order reference number is increasing"
was removed in 2009. The book is correct for any reference, any price and any order of arrival.
Observed values (ranges, peaks) are used to evaluate designs and to choose defaults, never as
limits.

**The book's side is its own type.** `Side` is 0 (buy) or 1 (sell); the wire's 'B'/'S' stays in
the parser. The `Translator` converts and rejects any other byte, so a `Change` cannot carry an
invalid side, and 0/1 is also an index.

**Two levels of trust.** A structural error (malformed message, unknown type, truncated file) makes
the whole feed untrusted. A meaning error with intact structure (unknown reference, an order on
another stock, more shares removed than the order has, a reused reference, a side byte that is not
'B'/'S', locate 0 on a book message) makes only that stock untrusted. An untrusted stock keeps being
updated: untrusted means "no prices until recovered", not "thrown away".

## 2026-11-17: the oracle

`baseline::Books`: `std::map` levels per side (bids with `std::greater<>`, so the best of both is
`begin()`), a `std::unordered_map` of orders, one book per locate. Simple enough to be obviously
correct; it is what the fast book is compared with.

`itch_book` runs it on a whole day and checks it. Both days: feed trusted, no stock untrusted, no
live order at the end, no crossed book in continuous trading.

**Crossed books while a stock reopens.** At first 634 messages on 9 stocks of 2019-12-30 left a
book crossed (bid above ask) during market hours. All 19 episodes started within 1.2 ms of a stock
entering the trading state after a halt or a LULD pause, and the number of episodes matched the
number of reopenings (MKD 7 and 7, ARDS 3 and 3). On CETXP the messages show why: the cross (Q, type
'H') and the state (H 'T') have the same timestamp, but part of the cross's executions (C) arrive
58 us later; until then the book is crossed. So after each entry into trading a stock is
"reopening" until its book is first not crossed; a cross outside that is a failure. 2019-01-30:
61 crossed messages while reopening, on 1 stock. Locked books (bid equal to ask) in continuous
trading are counted, not investigated: 8 messages on 3 stocks, and 2 on 1 stock.

**Cost: 188-205 ns per message.** `perf` (GCC): 1,019 cycles and 397 instructions per message
(IPC 0.39); the hot instructions are pointer chasing in the hash buckets and down the trees.
Without levels (orders only) 98.5 ns, so about half is the hash of orders and half the trees.
Transparent huge pages for the heap (`GLIBC_TUNABLES=glibc.malloc.hugetlb=1`): 165.5 ns.

## 2026-11-17: the order index

`OrderIndex`, order reference -> `Order` (12 bytes: shares, price, locate, side):

- **Open addressing, the `Order` inside the slot** (24 bytes with the reference): a lookup touches
  one place in memory, not a bucket and then a node.
- **Fibonacci hashing**: the reference times 2^64/phi (`GOLDEN_RATIO_64`), the high bits kept.
  Neighbouring references land far apart and every bit counts; libstdc++'s `std::hash<uint64_t>` is
  the identity, which with a power-of-two table would be `ref & mask`.
- **Linear probing, backward-shift erase**: no tombstones, so probe runs never decay over a day.
- **No reference value reserved**: a slot is empty when its shares are 0, which a live order never
  has. Shares change only through `reduce()`, which erases the order at 0.
- **At most a quarter full**, and the initial capacity comes from `BookConfig` (below).

Orders only (`bench_order_index`, 2026-11-17, GCC / Clang):

| Index | 2019-12-30 | 2019-01-30 |
|---|---|---|
| `std::unordered_map` | 100.1-100.3 / 96.9-97.0 | 94.4 / 91.5 |
| open addressing, at most half full | 45.9-46.3 / 45.0-45.1 | 43.5-43.7 / 42.4-42.7 |
| open addressing, at most a quarter full | 37.8 / 38.9 | 37.0 / - |

**Tombstones instead of the backward shift** (exploratory variant, not kept): 54.5 / 53.7 ns on the
first day, and the purges of tombstones took 4 s in total, the longest 84 ms, paid by a single
message. Without the purges it looked faster per operation, but it ended with a table twice as
large; with the same size the backward shift wins. **At most an eighth full**: 36.3 ns, twice the
memory again, so a quarter is kept.

**Initial capacity: configuration, not a limit.** Growing the table during the day costs a rehash
(the longest 37 ms at half load). `BookConfig::order_capacity` is chosen before the open: the mean
of the two days' peaks of live orders (1,924,078 and 1,742,866) times 4, rounded up to 2^23 slots
(192 MiB). Past it the table still doubles and stays correct.

### Prefetching ahead

The framer knows the next messages before `parse()` needs them. A ring keeps the last `d` framed
messages; when a message enters it, the slot of its order reference (offset 11 in every order
message; for U also the new reference at offset 19) is prefetched, `d` messages before the message
is applied. The order of the messages does not change. On a live feed the same works with the
messages already received, without waiting to fill the ring.

Orders only, quarter load, 2019-12-30 (GCC / Clang, 2026-11-18): no prefetch 32.5 / 39.6;
d = 1 30.2 / 32.7; d = 4 23.0 / 24.0; d = 16 18.9 / 19.8; d = 32 23.3 / 24.8.

**GCC deletes `__builtin_prefetch` there.** With GCC 13.3 the first version had no prefetch
instruction in the binary: when a non-inlined function's only effect is `__builtin_prefetch`, the
mod/ref analysis treats it as having no effect and the call is removed (`-fno-ipa-modref` keeps
it; a 10-line C reproducer gives the same with GCC 14.2; this is GCC PR 109985, "[14 Regression]
__builtin_prefetch ignored by GCC 12/13"). `always_inline`
on the chain fixed GCC 13 but not GCC 14. The prefetch is an `asm volatile("prefetcht0 ...")` on
x86-64, and `tests/asm/` fails if the instruction or the call disappears.

## 2026-11-18: the levels

`LevelBook`: for each stock and side, a vector of levels (key, number of orders, total; 16 bytes)
sorted by key, the best at the back.

- **key = price for bids, ~price for asks**, so the highest bid and the lowest ask are both at the
  back: one comparison and one code path for both sides, for every 32-bit price.
- **Search from the back** for 8 levels (one cache line), then binary search on the rest.
- **The price is kept in the `Order`**, so a remove finds its level by (locate, side, price); no
  handle to keep valid while levels move.
- **`reserve()` at the stock's R message** gives both sides `BookConfig::levels_per_side` (256).

Where adds and removes land, counted from the best level (`std::map` book, both days):

| Depth | Adds 12-30 | Adds 01-30 | Emptied levels 12-30 | Emptied levels 01-30 |
|---|---|---|---|---|
| 0 | 47.3% | 48.1% | 31.1% | 31.9% |
| at most 8 | 81.6% | 84.5% | 64.0% | 69.7% |
| at most 64 | 97.4% | 98.8% | 94.4% | 98.0% |
| above 1024 | 0.05% | 0.04% | 0.02% | 0.002% |

31% of adds create a level. A side had on average about 159 levels when an order was added; the
largest had 4,227.

## 2026-11-18: the fast book

`FastBook` = `OrderIndex` + `LevelBook`, with the oracle's rules and the same queries.

**Checks.** A differential test applies random `Change`s, errors included but rare and spread
over 64 stocks (an untrusted stock stays untrusted and would hide later errors), to the fast book
and the oracle, and compares the touched stock after every step; three deliberate bugs (no
stock check, no "more than it has" check, wrong side for U) each made it fail. `itch_compare`,
every message applied to both books and the two compared after it: 263,241,937 `Change`s on
2019-12-30 and 363,118,215 on 2019-01-30, no difference, same feed trust and live orders.

**Cost**, 2019-12-30 (GCC / Clang, ns per message):

| Step | ns per message |
|---|---|
| oracle | 203.8 / 205.7 |
| fast book, no prefetch | 70.1 / 69.1 |
| prefetch of the order slots, d = 8 | 41.6 / 39.7 |
| second stage for the levels | 38.6-38.9 / 37.1-37.5 |
| plus the line after the order slot | 34.7-35.1 / 33.6-33.8 |
| plus huge pages for the order index | **34.4-34.5 / 32.7-32.8** |

2019-01-30, last step: **32.7-33.3 / 31.1-31.4**.

**Second stage.** In `FastBook::apply` the time was in two loads the first prefetch did not cover:
the header of the stock's level vector and the best end of it. When a message enters the ring, the
headers of its stock are prefetched too (their address depends only on the locate, offset 1 of
every message); halfway, when they have arrived, the best line of both sides (the message does not
say the side for E, C, X, D). `run_ahead2` in `bench/replay.hpp`.

**The next line of the order slot.** Zen 4 counters showed 0.17 loads per message still waiting for
DRAM, and IBS load latencies put them in the order index after the home slot: probe runs, and
`erase`'s backward shift, which always reads the next slot. Prefetching the line after the slot
(address + 64) took demand DRAM loads from about 44 to 25 million and about 10% off the time.

**Huge pages.** `HugeArray` maps the order index with `mmap`, aligned to 2 MiB, asks for
transparent huge pages (`madvise`) and touches every page at construction: 0.5-1.2 ns with
prefetch, 4-5 ns without. With the whole heap on huge pages (glibc's tunable, before `HugeArray`)
dTLB misses went from about 620 million to under 2 million per day. If the
kernel gives 4 KiB pages it works the same, slower. A production system would rather reserve
explicit huge pages (`vm.nr_hugepages`, `MAP_HUGETLB`).

**Prefetch distance.** `BookConfig::prefetch_distance` (8): about memory latency divided by the
time per message, a property of the machine. `bench_book` sweeps 4, 8, 16 and 24; 8 was the best
on this machine, 4 to 24 within 10%.

**Where the time goes now** (GCC, 2019-12-30, second stage, before huge pages; per message): 190
cycles, 313 instructions, 3.14 mispredicted branches, 0.10 loads waiting for DRAM, 5.8 L1 misses in
flight on average. Mispredicted branches by place (IBS): the level search 65% (whether a level
exists on an add, the exit of the linear part, the binary part), the order index probe 7.5%, the
parser's type switch 5%, the side byte in the `Translator` 4%. The branches of `apply` itself
(remove part, add part) are under 1%: `apply` is one function called for every type, and these
branches are predicted.

## 2026-11-18: latency per message

`bench/latency_book.cpp`: the time of `parse()` (`Translator` and `FastBook::apply` included) for
every message of a day, read with `rdtsc` between two `lfence`, in a log-linear histogram (buckets
about 6% wide; pN is the upper bound of the first bucket with more than N% of the messages at or
below it). The fences stop the CPU from overlapping one message with the next, so these are costs
of one message at a time. They are not comparable with the throughput figures in either direction:
they include the cost of the timer (below), and they leave out framing, the replay loop and the
prefetches of later messages, which are issued outside the timed interval.

**Clock resolution.** On this CPU the TSC runs at 4.691 GHz but advances in steps of 46-47 ticks,
about 10 ns (two back-to-back `rdtsc`: 1, 46 or 47 ticks apart; measured 2026-11-22). Every
reading is rounded to that step, so the percentiles below about 200 ns fall on a 10 ns grid (20.3,
30.5, 40.7, ...): p50 40.7 means about 40 ns, within 10. Means are not affected, since where the
step falls is random with respect to the message. An empty timed interval reads 10 or 20 ns (41%
and 59%), 15.7 ns on average; it is included in every number, not subtracted.

Second stage of prefetch, d = 8, ns (GCC; Clang within one bucket except where noted):

| Day | Type | p50 | p90 | p99 | p99.9 | p99.99 | max |
|---|---|---|---|---|---|---|---|
| 2019-12-30 | all | 40.7 | 61.2 | 170.3 | 381.8 | 982.1 | 202,424 |
| | A | 40.7 | 50.9 | 91.9 | 211.3 | 463.6 | 42,741 |
| | D | 40.7 | 61.2 | 143.0 | 354.5 | 518.2 | 48,492 |
| | U | 81.6 | 170.3 | 368.1 | 545.5 | 1,364.1 | 36,189 |
| 2019-01-30 | all | 40.7 | 61.2 | 156.7 (Clang 143.0) | 340.9 | 736.5 (Clang 818.4) | 197,545 |

Without prefetch (2019-12-30, both compilers): all p50 115.8, p90 184.0, p99 409.1, p99.9 545.5,
p99.99 3,055.8 ns. The process was pinned to a core but the core was not isolated from the kernel;
the tail is examined in the next section.

## 2026-11-22: the latency tail

Same benchmark (prefetch second stage, d = 8, pinned to CPU 2), now also counting what happens to
the thread during the run (`getrusage`, `/proc/interrupts`) and listing every message over 1 µs
with its type, stock, time and, for A and F, where its level is. Ryzen 5 7600X, kernel 7.0,
`HZ=1000`, governor `performance`, boost on.

**Machine setup -> percentiles** (ns; isolated = kernel parameters `isolcpus=managed_irq,domain,2,8
nohz_full=2,8 rcu_nocbs=2,8 irqaffinity=0,1,3-7,9-11`, CPU 8 being CPU 2's SMT sibling):

| Run | Setup | p50 | p99 | p99.9 | p99.99 | max | timer interrupts | involuntary switches | over 1 µs |
|---|---|---|---|---|---|---|---|---|---|
| 2019-12-30 Clang | pinned | 40.7 | 163.5 | 381.8 | 927.5 | 135,296 | 29,364 | 189 | 24,224 |
| | isolated | 40.7 | 170.3 | 381.8 | **600.1** | **59,914** | 8 | 1 | 11,112 |
| 2019-12-30 GCC | pinned | 40.7 | 170.3 | 381.8 | 927.5 | 96,292 | 29,673 | 179 | 24,647 |
| | isolated | 40.7 | 170.3 | 381.8 | **572.8** | **34,926** | 9 | 1 | 10,550 |
| 2019-01-30 Clang | pinned | 40.7 | 143.0 | 340.9 | 818.4 | 104,277 | 42,968 | 260 | 28,756 |
| | isolated | 40.7 | 143.0 | 340.9 | **518.2** | **26,049** | 12 | 2 | 10,816 |

Up to p99.9 nothing changes: that part is the book. Above it:

- **Timer tick.** Pinned, about 15,000-20,000 messages a day over 1 µs (R excluded), and 83-84%
  of the gaps between two of them within 50 µs of a whole number of milliseconds: the 1 kHz tick
  landing inside a timed interval (2-5 µs each). Gone when isolated.
- **Preemption.** Messages over 10 µs (R excluded): 196-278 pinned, against 179-260 involuntary
  context switches; 10-17 isolated.
- **R messages** (stock directory, before the open): about 2-3 µs each, `reserve()` of the two
  level vectors. Of 18,558 page faults during the run (2019-12-30), `perf record -e page-faults`
  puts 17,811 in that `malloc`, 2 per R.
- **Levels inserted far from the best.** Isolated, 1,600-2,200 messages over 1 µs remain besides
  R. 96-98% of those between 1 and 2 µs are on stocks with at least 256 levels on a side, against
  4% of all messages on stocks with 1,024 or more. A and F among them (sampled A and F, one in 256,
  as reference):

  | | creates a level | level 256 or more from the best |
  |---|---|---|
  | all A and F (sample) | 25-27% | 0.04-0.05% (inserts) |
  | A and F of 1-2 µs | 98-99.8% | 80-87% |

  A new level moves every level between it and the best (`vector::insert`); an existing level
  1,024 or more from the best costs about 30 ns (median), a new one about 200 ns, over 1 µs when
  those levels are not in the cache. On average these inserts are 0.2-0.3% of the A and F time:
  they matter for the tail, not for throughput.
- **Level vectors past 256.** 200-285 sides a day grow past the reserved 256 levels (one up to
  4,227); `perf` puts about 750 page faults a day in that growth.

Rehashes of the order index: none (peak live orders 1,924,078 and 1,742,866, a quarter of the
capacity is 2,097,152). One isolated run of 2019-12-30 was noisier (p99.9 463.6, 21,977 over 1 µs)
with no cause recorded; the repeat was in line with the table.

## 2026-11-22: levels without the heap

The levels took their memory from the heap: two 4 KiB `malloc`s at each R message (2.5-2.7 µs,
two page faults) and a new `malloc` whenever a side grew past 256 levels during the day. Now all
of it is taken at construction, in `HugeArray`s (every page touched, huge pages):

- every side of every possible stock (`LOCATE_COUNT`, a limit of the spec) has a fixed block of
  `levels_per_side` (256) levels: 512 MiB;
- a side that fills its block moves to one twice as large in a growth arena (`level_growth`,
  2^22 levels, 64 MiB); the old block is not reused;
- the headers (pointer, size, capacity: 16 bytes) are a `HugeArray` too, so `std::vector` is gone
  (it is not trivially copyable); a stock's two headers take 32 bytes, never across two lines.

The spec sets no limit on levels per side, so the growth arena can run out. Then the new level is
refused and `FastBook` marks the stock untrusted, as for an error in the feed; a later remove that
finds no level only confirms it. Growth arena used: 301,568 levels on 2019-12-30, 230,400 on
2019-01-30 (7% and 5%); no stock untrusted. `itch_compare`: 0 differences on both days, GCC and
Clang.

`bench_book`, ns per message, before and after, interleaved on the isolated core:

| | 2019-12-30 GCC | 2019-12-30 Clang | 2019-01-30 GCC | 2019-01-30 Clang |
|---|---|---|---|---|
| before | 34.3-34.5 | 32.7-32.9 | 32.4-32.8 | 30.9-31.1 |
| after | 33.5-33.7 | 32.5 | 31.7-31.8 | 30.6 |

With Clang 18 the first version was 0.3-1.2 ns slower than before: Clang did not inline the new
`LevelBook::remove` into `FastBook::apply` (a profile showed it as a separate function;
`-Rpass-missed=inline`: estimated cost 290, threshold 250). The inliner's heuristic, not a
compiler bug: without a profile it cannot know the call is hot. `[[gnu::always_inline]]` on it
gives the row above; GCC is the same with or without it.

`latency_book` on the isolated core, before -> after (ranges over GCC and Clang runs; ns unless
noted):

| | page faults in the run | R p50 | over 1 µs | p99.99 | max |
|---|---|---|---|---|---|
| 2019-12-30 | 18,557 -> 0-14 | 2,510-2,619 -> 20.3 | 10,826-20,335 -> 940-2,479 | 573-928 -> 518-627 | 80-197 µs -> 17-162 µs |
| 2019-01-30 | 17,997 -> 0-1 | 2,728 -> 20.3 | 10,399-10,417 -> 1,110-1,275 | 464-491 -> 464-491 | 26-193 µs -> 12-21 µs |

An R now costs the empty timed interval. p50 to p99.9 do not change. 2019-12-30 is noisy from run
to run: the 162 µs maximum comes from a run with 14 voluntary context switches and 14 page faults,
not examined.

## 2026-11-22: order index without rehash

The order index no longer grows. Its capacity and a limit of live orders come from `BookConfig`;
past the limit `insert` refuses and `FastBook` marks the stock untrusted, as the levels do (the
spec sets no limit on live orders). The limit is below the capacity, so every probe run ends at
an empty slot. Positions from `find` now stay valid across inserts.

Without the rehash the size is free, so it was measured (`bench_book`, ns per message,
interleaved on the isolated core; "rehash" is the previous version, 2^23 slots):

| Slots (memory) | 2019-12-30 GCC | 2019-12-30 Clang | 2019-01-30 GCC | 2019-01-30 Clang |
|---|---|---|---|---|
| rehash, 2^23 (192 MiB) | 33.4-33.5 | 32.3 | 31.7 | 30.6 |
| 2^23 | 33.3-33.5 | 32.5-32.8 | 31.6 | 30.7 |
| 2^24 (384 MiB) | 31.0-31.3 | 30.0-30.3 | 29.5-29.8 | 28.6-28.7 |
| **2^25 (768 MiB)** | **30.4-30.5** | **29.2-29.3** | **29.0-29.3** | **28.0-28.1** |
| 2^26 (1.5 GiB) | 30.3 | 29.6 | 28.8 | 27.7 |

Without the load check nothing changes, as measured before; the gain is the size. With 2^25
slots the peak days are at 6% load instead of 23%: shorter probe runs on `find` and shorter
backward shifts on `erase`. Whole process, 2019-12-30, Clang, 2^25 against 2^23: 15 fewer cycles,
5 fewer instructions and 0.45 fewer mispredicted branches per message, 2.7 million fewer demand
loads from DRAM (construction included). Kept: 2^25 slots, limit 2^23 orders (a quarter of the
slots, about 4.4 times the peak live orders); 2^26 adds at most 0.3 ns for twice the memory.
`itch_compare`: 0 differences on both days, GCC and Clang.

`latency_book` on the isolated core, before -> after (ns):

| Run | p99 | p99.9 | p99.99 |
|---|---|---|---|
| 2019-12-30 GCC | 170.3 -> 163.5 | 381.8 -> 368.1 | 518.2 -> 518.2 |
| 2019-12-30 Clang | 163.5-170.3 -> 143.0 | 381.8 -> 340.9 | 518-627 -> 490.9 |
| 2019-01-30 GCC | 156.7 -> 136.2 | 327.2 -> 286.3 | 463.6 -> 463.6 |
| 2019-01-30 Clang | 143.0 -> 122.6 | 340.9 -> 272.6 | 490.9 -> 463.6 |

Mean per message, after this change (exact, not from the buckets): 41.8-42.0 ns on 2019-12-30
and 40.1-40.6 on 2019-01-30, GCC and Clang; minus the empty interval's mean (15.7), about 26 and
25 ns, if the cost of the fences simply adds up. By type (2019-01-30, Clang): A 36.8, D 38.4,
E 34.1, X 37.6, F 47.2, U 72.7 ns, raw.

D gains the most, as expected from shorter backward shifts on `erase` (2019-01-30 Clang, against
the isolated run of the latency-tail section: D p99 143.0 -> 91.9, p99.9 327.2 -> 211.3).

## 2026-11-23: itch_compare checks every level

Until now `itch_compare` compared, after every message, only the best bid, best ask and trust of
the touched stock, and at the end the number of live orders: the deep levels, where the costly
inserts and erases happen, were never compared on a whole day. Now it also compares:

- after every message, every level the message touched: the reduced order's (its stock, side and
  price looked up in the oracle before the change) and the added order's;
- every 2^24 messages, while the book is full, and at the end: every level of every side of every
  stock, in order, and every live order (stock, side, price, shares), besides their number.

Both days, GCC and Clang: 0 differences; 17 and 22 full comparisons; 105 and 128 s. Two
deliberate bugs, each caught: the total of a level 64 or more from the best off by one on an add
(2.8 million differences on 2019-12-30, none of them visible in the best levels), and one live order
in a thousand reported with a wrong number of shares (found at the first full comparison).

## 2026-11-23: running out of capacity

Nothing grows after construction, so the book can run out of room. That is not an error of the
feed, and the two resources fail differently:

- **order index at `order_limit`**: global. Every stock's next order would be refused too, so the
  feed is marked untrusted and `exhausted(Exhausted::orders)` says why;
- **growth arena of the levels full**: local. Only sides past their fixed block need it (200-285
  a day of 131,072), so only that stock is marked untrusted, and `exhausted(Exhausted::levels)`
  says why.

`OrderIndex::insert` returns `inserted`, `duplicate` or `full`; a duplicate is found by the probe,
so it stays a duplicate (an error of the feed on that stock) when the index is full. The handling
is in two cold, out-of-line functions; in the assembly (GCC and Clang) the normal path falls
through and the refusal is a conditional jump to the end of `apply`. `bench_book`, interleaved:
no difference with Clang, at most 0.1 ns with GCC (2026-11-23).

A wrong configuration (`max_orders` not below the slots, `levels_per_side` 0 or too large) now
throws `std::invalid_argument` at construction, in Release too: it comes from outside.

In a complete system the machine runs a single thread: the one that applies the messages also
trades. It reads the trust before every decision and, on exhaustion, cancels its orders and
reports; a failover to an instance with larger capacities is decided by another machine. The other
cores stay idle, so the book has the L3 and the boost to itself.

## 2026-11-23: the numbers of the README

CPU 2 and its SMT sibling, CPU 8, isolated as above (the program on CPU 2, CPU 8 idle); desktop
applications closed and background services stopped (automatic updates, snap, docker, cron and
others); load average 0.2 at the start. Three runs each, interleaved; one `latency_book` run each.
0 page faults and 0 voluntary context switches in every latency run.

| | 2019-12-30 GCC | 2019-12-30 Clang | 2019-01-30 GCC | 2019-01-30 Clang |
|---|---|---|---|---|
| `bench_book`, fast book, ns per message | 30.0-30.2 | 28.6-29.0 | 28.6-28.9 | 27.6-27.7 |
| `bench_book`, reference book | 173.4 | 172.6 | 159.5 | 162.6 |
| `latency_book` mean, ns | 40.2 | 40.5 | 39.0 | 39.4 |
| p50 / p90 | 40.7 / 61.2 | 40.7 / 61.2 | 30.5 / 50.9 | 40.7 / 50.9 |
| p99 / p99.9 | 136.2 / 299.9 | 136.2 / 299.9 | 122.6 / 231.7 | 122.6 / 204.4 |
| p99.99 / max | 463.6 / 16,962 | 463.6 / 22,963 | 422.7 / 11,532 | 409.1 / 20,138 |

Latency numbers are raw (the empty timed interval, 15.7 ns on average, is included). The same
configuration with the desktop in use, earlier the same day (not interleaved with these): 30.9-31.1
ns per message on 2019-12-30 with GCC; and p99.9 on 2019-01-30 with Clang was 272.6 on 22/11. The
other cores share the L3 and the memory, and their activity shows, most in the tail; not measured
as a controlled experiment. The reference book measured 204-206 ns on 2019-12-30 on 17/11; the
difference was not examined.

## Tried, kept or dropped (measured)

| Idea | Result |
|---|---|
| `reduce(pos, n)` erasing inside the index instead of setting shares from outside | no measurable cost on the book; kept (shares cannot reach 0 from outside) |
| level search counting the levels above the price in the last 8, no loop exit | 0.5 fewer mispredictions per message; GCC within noise, Clang 3 to 6 ns slower (it vectorizes with AVX-512 gathers); dropped |
| binary search only | 45.3-45.6 / 43.7-44.2 ns; dropped |
| linear part + branch-free binary search (`cmov`) | 39.6-39.8 / 38.7-39.0 ns against 38.7-39.4 / 37.3-38.4; dropped |
| branch-free binary search only | 44.5-45.6 / 44.4 ns; dropped |
| linear part + branch-free binary search prefetching both possible next keys at each step | 2019-12-30: 34.6-34.9 / 33.9-34.3 ns against 34.1-34.2 / 32.8-33.0; 2019-01-30: 33.2-33.4 / 31.9-32.0 against 32.9-33.1 / 31.3-31.4; dropped (the sides are small, the lines are often cached already) |
| keys in their own array (16 per line) and the last 16 compared at once with AVX-512, aggregates in a parallel array | 0.8 fewer mispredictions per message, 0.67 more L1 misses; GCC 34.5-34.7 against 34.6-34.9 ns, Clang 34.3-34.7 against 32.9-33.2 (2019-12-30); dropped |
| prefetch of the second reference only for U (a branch) | GCC 0.3-0.6 ns faster, Clang 0.4-1 ns slower; dropped |
| prefetch of the line holding the reference, for slots across two lines | no change in DRAM loads or time; dropped (the line after the slot is what helped) |
| no branch on an empty side in the second stage | no change; kept, simpler |
| both sides' vector headers of a stock aligned to one cache line (`alignas(64)`, 48 to 64 bytes) | 2019-12-30: 34.1 / 32.4-32.5 ns against 34.1-34.4 / 32.4-32.6; 2019-01-30: 31.8-31.9 / 30.1-30.3 against 32.0-32.9 / 30.4-30.5; at most 0.3 ns, within noise; not kept |
| `LevelBook::grow` out of line (`noinline`), Clang | 0.1-0.8 ns faster than inlined, unstable, still slower than before the change; not kept (`always_inline` on `remove` was the cause) |
| no load check in `OrderIndex::insert` (no rehash; the table could fill up and a lookup would never end) | GCC 34.4-34.8 / 33.0-33.1 ns against 34.4-34.5 / 32.8 (2019-12-30 / 2019-01-30), Clang 32.4-32.5 / 30.6-31.2 against 32.8 / 31.0-31.6: at most 0.4 ns with Clang, none with GCC; the rehash moved out of line as a cold function changes nothing either; the check stays |

Four of these (the counting search, the two branch-free binary searches, the separate key array)
removed mispredicted branches without saving time, while each extra cache line cost time: on this
workload the memory, not the branch predictor, sets the pace.

## Open questions

- Why prefetch distances above 16 get slower (more misses in flight than useful is a hypothesis).
- Why the branch-free binary search does not lower the mispredictions IBS gives to the binary part.
- Why the counting level search stays slower with Clang even without the gathers.
- The orders-only benchmark with GCC moved from 32.4 to 37.3 ns when its adapter started calling
  `reduce()`, while the whole book did not change: not examined.
- Specializing `apply` per message type (with one call site GCC inlines it and drops the remove
  part): small expected gain, not tried.
- Whether D and U that empty a level far from the best are slow the same way (the levels behind it
  move): the message does not carry the price, not measured.
- Messages over 2 µs on an isolated core: a mix of deep inserts, sides growing past their block
  and others, not fully attributed.
- Some runs on the isolated core have as many voluntary context switches as page faults (9 and
  9, 14 and 14) and a maximum of 160-195 µs; the others have none. Not examined.
- Latency with only a few stocks' books (the warm-cache case) is not measured.
