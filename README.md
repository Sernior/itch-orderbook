# itch-orderbook

Rebuilds the aggregated order book of every NASDAQ stock (market by price: for each side and
price, the total shares and the number of orders) from a full trading day of TotalView-ITCH 5.0
messages, and checks it message by message against a simple reference book. C++23, Linux, GCC and
Clang.

It follows every order to keep the levels exact, but not the queue of orders at each price. It
reads a recorded day from a file. There is no logging or monitoring, and no recovery path: a
stock, or the whole feed, that becomes untrusted stays untrusted until the end of the day.

Two books take the same messages: the **fast book**, built for speed (an open-addressing table of
orders, sorted arrays of price levels, all memory taken before the open), and the **reference
book**, the same rules on `std::map` and `std::unordered_map`, built to be obviously right. On one
core the fast book applies a whole day of 268 million messages at 28-30 ns per message, about six
times faster than the reference, with no difference from it on any message.

## Results

| | 2019-12-30 | 2019-01-30 |
|---|---|---|
| Messages | 268,744,780 | 368,366,634 |
| Fast book, ns per message (GCC / Clang) | 30.0-30.2 / 28.6-29.0 | 28.6-28.9 / 27.6-27.7 |
| Reference book, ns per message (GCC / Clang) | 173 / 173 | 159 / 163 |
| One message alone: p99 / p99.9 / p99.99 | 136 / 300 / 464 ns | 123 / 204-232 / 409-423 ns |
| Differences from the reference book | 0 in 263,241,937 changes | 0 in 363,118,215 changes |

Setup `quiet` ([docs/setups.md](docs/setups.md)), 2026-11-23. How each number was measured:
[docs/book.md](docs/book.md).

## How it works

```
file (mmap) -> framer -> parser -> Translator -> Change -> book
               length    one        one message    "remove n shares from an order,
               prefix    message    = one Change     then add an order"
```

- **Framer** ([docs/framer.md](docs/framer.md)): splits the stream at each 2-byte length, a lazy
  range of messages.
- **Parser** ([docs/parser.md](docs/parser.md), [docs/wire.md](docs/wire.md)): one message in, a
  typed struct out to a handler; no I/O, no allocation. Fields are read at their specification
  offsets with `memcpy` and a byte swap, never by casting the buffer.
- **Translator**: the seven messages that change a book (add, add with attribution, execute,
  execute at a price, cancel, delete, replace) become one uniform `Change`. The book has a single
  operation and a single code path.
- **Book** ([docs/book.md](docs/book.md)): the fast book is `FastBook`, the reference book
  `baseline::Books`; both take the same `Change`s.

Framing and parsing cost a few ns per message. The rest is the book, and in the book, the memory.

## Design choices

Each one was measured against its alternatives; the numbers, and the ideas that were dropped, are
in [docs/book.md](docs/book.md).

- **Memory sets the pace, not branches.** A day touches about two million live orders spread over
  hundreds of MiB, so most lookups miss the cache. Experiments that removed mispredicted branches
  saved nothing when they cost one more cache line; the design counts cache lines per message.
- **Prefetch from the future.** The memory a message needs is requested eight messages before it
  is applied: from about 70 to about 35 ns per message. Live, this needs messages waiting in a
  queue, as in a burst.
- **The order inside its slot.** An open-addressing table: Fibonacci hashing, linear probing,
  deletion by shifting back (no tombstones). Sized once: 2^25 slots, at most 6% full on these
  days; the shorter probes are worth about 3 ns per message over a quarter full.
- **The best price at the back.** Per stock and side, a sorted array of levels where most changes
  happen at the end; bids are keyed by price and asks by its complement, so both sides share one
  comparison and one code path.
- **No allocation after the open.** All memory, about 1.3 GiB, is taken and touched at
  construction, on huge pages. Nothing is allocated during the day: when a configured capacity
  runs out the book says so instead of pausing to allocate.
- **Distrust instead of crashing.** A malformed message makes the whole feed untrusted, an
  inconsistent one (an unknown order, too many shares) only its stock, a full order table the feed
  and a full level arena the stock, each with its reason. Untrusted means "do not use its
  prices": the book says so, instead of silently giving a wrong one.
- **Only the specification is a guarantee.** Constraints in the code come from the ITCH
  specification; the two days of data only evaluate designs and choose defaults.

## Correctness

- `itch_compare` applies every message of a whole day to both books, one after the other, then
  compares them: the best prices, the trust and every price level the message touched; every 2^24
  messages and at the end, every level of every stock and every live order. Two deliberate bugs
  were both caught.
- Unit and differential tests (random operations against standard-container models, themselves
  checked with deliberate bugs) run under AddressSanitizer and UBSan with GCC and Clang;
  `clang-tidy` is part of the build.

## The latency tail

On a core that was pinned but shared with the kernel, most messages slower than 1 µs were the
1 kHz timer tick and preemption; isolating the core removed them. Taking all memory before the open
removed the page faults. What is left is the book's own memory traffic: cache misses, and the rare
price level inserted far from the best, which moves the levels behind it.
Details: [docs/book.md](docs/book.md).

## Build and reproduce

Requirements: Linux, CMake 3.25+, GCC 13+ or Clang 17+. GoogleTest and Google Benchmark are
downloaded by CMake (offline: `-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=<path>` and
`-DFETCHCONTENT_SOURCE_DIR_GOOGLEBENCHMARK=<path>`). Optional: `clang-tidy-18`, `perf`.

```
# tests
cmake --preset gcc-asan && cmake --build --preset gcc-asan && ctest --preset gcc-asan
# tools and benchmarks
cmake --preset gcc-release && cmake --build --preset gcc-release

scripts/fetch_data.sh             # 2019-12-30: 3.5 GB download, 8.25 GB on disk, in data/
scripts/fetch_data.sh 01302019    # optional second day: 4.8 GB, 11.2 GB

# every message to both books, compared after each one; about 2 minutes
build/gcc-release/itch_compare data/12302019.NASDAQ_ITCH50
# ns per message, the book as configured (without the filter: every variant and the reference)
ITCH_FILE=data/12302019.NASDAQ_ITCH50 build/gcc-release/bench/bench_book \
    --benchmark_filter=BM_FastPrefetch2/8/
# one message at a time, on core 2
taskset -c 2 build/gcc-release/bench/latency_book data/12302019.NASDAQ_ITCH50 ahead2
```

| Preset | Use |
|---|---|
| `gcc-asan`, `clang-asan` | Debug, AddressSanitizer + UBSan, tests |
| `gcc-release`, `clang-release` | `-O3 -march=native`, tools and benchmarks |
| `clang-tidy` | fails on the rules in `.clang-tidy` |

The tests do not need the data. For stable numbers, the setups the measurements were taken in are
described in [docs/setups.md](docs/setups.md).

## Layout

```
include/itch/   framer, parser, books, configuration (header-only)
src/            itch_count, itch_check, itch_book, itch_compare
bench/          Google Benchmark suites, latency_book
tests/          GoogleTest suites; tests/asm checks generated code
docs/           design notes and measurements; setups.md, conventions.md
scripts/        fetch_data.sh, perf_check.sh
```

Coding conventions: [docs/conventions.md](docs/conventions.md).

## Acknowledgements

- Donald E. Knuth, *The Art of Computer Programming*, Volume 3, Section 6.4 (Hashing): Fibonacci
  hashing, and deletion with linear probing (Algorithm R), the backward shift of the order table.
- Sergey Slotin, the "Binary Search" chapter of *Algorithms for Modern Hardware*
  (en.algorithmica.org/hpc) and his CppCon 2022 talk on optimizing binary search: the branch-free
  and prefetching searches tried on the price levels, and the way of thinking about memory behind
  many of the experiments.
- Claude, Anthropic's AI assistant (Claude Opus), used throughout. Under the author's design and
  review it wrote much of the fast book's code, of the tests and of the benchmarks, and rewrote it
  several times after reviews and measurements; it ran and recorded the measurements, kept track
  of the work, and helped rewrite the documents. The framer and the parser were written by the
  author; the ideas, the decisions and the responsibility for every line are his.

---

Copyright (c) 2026 Federico Abrignani. Source-available under the PolyForm Noncommercial License
1.0.0 (see LICENSE): free for noncommercial purposes, including personal study, research and
education. Commercial use requires a separate agreement: contact me through GitHub
(github.com/Sernior).
