# Framer: history and measurements

This is the lab notebook of `include/itch/framer.hpp`: how the framer got to its current form,
what was measured on the way, and what was tried and rejected. The header describes only the
current code. Every number here has a date, and later numbers replace earlier ones only when
they were measured again under the same conditions.

## The problem

A NASDAQ TotalView-ITCH 5.0 file is a sequence of messages, each preceded by a 2-byte big-endian
length:

```
[00 24][A ...36 bytes...][00 13][D ...19 bytes...][00 23][U ...35 bytes...] ...
```

The length prefix belongs to the transport (the file, or a MoldUDP64 block), not to the ITCH
spec. The framer's job is to split a buffer into messages without copying them, and to stop
cleanly at a truncated message or at a zero length (no ITCH message is empty).

The next message's position depends on the current message's length. Every step is a chain:
load the 2-byte length, byteswap it, add it to the position. This chain sets the speed limit.

## Measurement conditions

Unless stated otherwise:

- Ryzen 5 7600X (Zen 4), 30 GB RAM, Linux. GCC 13.3 and Clang 18.1.
- `-O3 -g -DNDEBUG -march=native`.
- Process pinned to core 2 with `taskset -c 2`.
- Variants compared in the same session, interleaved (A, B, A, B, ...), medians reported.
- Data: `12302019.NASDAQ_ITCH50`, 8,251,407,909 bytes, 268,744,780 messages.
- "Benchmark" means `bench/bench_framer.cpp`: the first 256 MiB of the file (about 7.85 million
  messages), copied into RAM before timing, counting messages by type byte.
- "Full day" means `itch_count`: the whole file mapped with `mmap` + `MAP_POPULATE`, the timer
  around the counting loop only.

## 2026-11-03: push vs pull

Two shapes for the same loop:

- **Push:** `frame(input, callable)` calls `callable` once per message and returns the bytes
  consumed.
- **Pull:** `messages(input)` returns a `std::ranges::subrange` of `MessageIterator` +
  `MessageSentinel`. It is a view and a borrowed range, so it composes with `std::views`
  (`messages(in) | std::views::take(n)`). The iterator stored the input span and an offset
  (`input_`, `pos_`, `len_`).

Benchmark, 256 MiB:

| Compiler | `frame` | `messages()` |
|---|---|---|
| GCC 13 | 12.8 ms (8.8 cycles/msg) | 11.3 ms (7.9 cycles/msg) |
| Clang 18 | 11.3 ms | 11.3 ms |

GCC's `frame` loop ran fewer instructions per message but took one more cycle (lower IPC).
Investigated with `perf stat`, `perf annotate`, the top-down pipeline breakdown and `llvm-mca`.
Ruled out:

- benchmark order and cache warm-up;
- loop alignment;
- branch misses (0.3%);
- front-end stalls (2%);
- `movbe` (same result with `-mno-movbe`);
- the counter store (same result with a register-only sum).

Both loops had the same data flow. GCC only rotated them differently: `frame` closed the loop
on `len != 0`, `messages()` on the bounds check. Both were back-end bound, waiting on the length
load, and `frame` waited one cycle more. `llvm-mca`'s Zen 4 model predicted the opposite result,
so the cause is a hardware detail the model does not capture. Not resolved further.

Decision: `messages()` is the API. `frame()` stays only as the benchmark baseline.

### Performance floor (same day)

- `messages()`: about 7.85 cycles per message counting by type into memory, 7.5 cycles with a
  register-only body.
- Loads hit L1 about 97% of the time: the prefetcher follows the sequential reads.
- Estimated floor: about 6-7 cycles per message, from typical Zen 4 latencies (L1 load about
  4-5 cycles, plus byteswap and add). Not demonstrated.
- Hand-written assembly might gain 1-2 cycles. Not done: once the book exists, the framer is about
  1.4 ns of a 50-100 ns per-message budget.
- Independent streams (separate UDP packets) could be interleaved to overlap their chains.

### Tests

15 tests in `tests/framer_test.cpp` (A: splitting, B: stopping without reading past the end,
C: iterator and view properties, D: `frame` agrees with `messages()`), plus one toolchain smoke
test. Buffers are exact-size so ASan catches any read past the end. A manual mutation test
survived the first test list: no test had a body exactly one byte shorter than its length.
That led to `BodyOneByteShortStops`.

## 2026-11-06: full day with itch_count

`itch_count` maps the whole file and counts messages by type. It validates the framer on the full
file, not just the 256 MiB of the benchmark. The counts match two other open-source projects run
on the same file: [matching-engine-rs](https://github.com/amankrx/matching-engine-rs) (total
268,744,780; add 118,631,456 = A + F; execute 5,822,741 = E + C; cancel, delete and replace equal to
X, D, U below) and [itch-book](https://pypi.org/project/itch-book/) (268,744,780 messages, 8.25 GB).
All 18 types present in the file:

| Type | Count | Group |
|---|---|---|
| A (add order) | 117,145,568 | book |
| D (order delete) | 114,360,997 | book |
| U (order replace) | 21,639,067 | book |
| E (order executed) | 5,722,824 | book |
| I (net order imbalance indicator, NOII) | 4,024,315 | auctions |
| X (order cancel) | 2,787,676 | book |
| F (add order with MPID) | 1,485,888 | book |
| P (trade, non-cross) | 1,218,602 | trades |
| L (market participant position) | 215,161 | stock related |
| C (order executed with price) | 99,917 | book |
| Q (cross trade) | 17,836 | trades |
| Y (Reg SHO short sale restriction) | 9,013 | stock related |
| H (stock trading action) | 8,966 | stock related |
| R (stock directory) | 8,906 | stock related |
| J (LULD auction collar) | 34 | stock related |
| S (system event) | 6 | system |
| K (IPO quoting period update) | 3 | stock related |
| V (MWCB decline level) | 1 | stock related |
| **Total** | **268,744,780** | |

The 7 book types (A, F, E, C, X, D, U) are 263,241,937 messages, 98.0% of the total. A and D
alone are 86%. Types defined by the spec but absent on this day: W, h, B, N, O.

Bytes consumed: 8,251,407,909, the whole file.

Correction (2026-11-10): the first version of this table listed only the book types and S, under
the total of all types, so its rows did not sum to the total. Found in review; fixed by
re-running `itch_count` (same counts as on 2026-11-06).

A bug found in review on the way: `remaining` (bytes left after the last message) was first an
`int`. On this file `size - position()` is 8.25 billion, which does not fit: it became
-338,526,683, and a check `remaining > 0` would have hidden a real error.

### Loop variants

Full day, medians:

| Variant | GCC in `main` | GCC `noinline` | Clang in `main` | Clang `noinline` |
|---|---|---|---|---|
| Span + offset (current at the time) | 0.376 s | 0.429 s | 0.382 s | 0.382 s |
| Without the `len != 0` check | 0.379 s | 0.429 s | 0.382 s | 0.382 s |
| Three pointers | 0.367 s | 0.368 s | 0.369 s | 0.370 s |
| No body bounds check (UB, 4 tests fail) | 0.367 s | 0.416 s | 0.373 s | 0.374 s |

### The same loop, different surrounding code

Only the code around the loop in `main` changed. GCC / Clang:

| `main` | Time |
|---|---|
| `std::size_t remaining` | 0.376 s / 0.381 s |
| `int remaining` | 0.441 s / 0.410 s |
| A second, independently written `main` | 0.482 s / 0.383 s |

With `int`, `perf` shows 3 more instructions and 1 more branch per message. Which instruction
costs most was not isolated (on 2026-11-12: the operand order of one `lea`, see below). With the
loop in a `noinline` function, the loop body was identical byte for byte across 3 versions of
`main`, and the time did not change.

So with GCC the same loop source varied by up to 28% only because of the surrounding code.
Rule adopted for every later comparison: the measured code lives in a `noinline` function, it is
built with both GCC and Clang, and it is run with repetitions.

### Incrementing the end iterator

Found in review. `operator++` on the end iterator added 2 to `pos_`. If that passed the input
size, `size - pos_` wrapped around (unsigned), the bounds check passed, and `memcpy` read 1-2
bytes past the input. ASan reports a heap-buffer-overflow. Without ASan nothing crashes: the
iterator can come back to life on garbage, and `position()` lies.

Bounds-check forms in `load()`, full day, 15 interleaved runs, GCC / Clang:

| Form | Time | Notes |
|---|---|---|
| `size - pos < 2` | 0.376 s / 0.382 s | wraps if `pos > size` |
| `pos + 2 > size` | 0.437 s / 0.407 s | no wrap, +16% / +7% |
| no check at all | 0.368 s / 0.412 s | 8 of 15 tests fail |

Without the check, a file of exactly 4096 bytes gets `SIGBUS`. The full day only works because
the tail of the last page happens to be zero.

Decision: the same model as the STL. `++` on the end iterator is undefined behaviour, written as
a contract. Debug builds `assert(len_ != 0)` in `operator++`; Release does not check. A range-for
never does this. The general rule, applied since:

- data from outside (file, network) is always checked, also in Release;
- our own contract violations get an `assert` and tests;
- values made impossible by their type get no check (`counts[std::uint8_t]`).

### Other measurements (same day)

- Compiler fences around the loop: no effect on whole-loop timing.
- `noinline` on `load()`: +4% GCC, +17% Clang.
- Page faults: 2,051 per 256 MiB with a warm page cache, about 32 pages per fault (why 32 was
  not verified). Cold cache with `MAP_POPULATE`: 16.6 s of setup, outside the timer.
- Debugging the full day: the `gcc-asan` build takes 21 s. A conditional breakpoint in the loop
  costs about 650 µs per message, about 2 days for the file. Use a breakpoint after the loop, a
  prefix of the file, or `raise(SIGTRAP)` in the code.

## 2026-11-07: three pointers

`MessageIterator` was rewritten to store `begin_`, `current_`, `end_` and `len_` instead of
`input_`, `pos_` and `len_`. Same interface, same tests. The `len != 0` check was dropped: with
`len == 0` the body check `left - 2 >= len` passes and sets `len_ = 0`, which already means end.
`end_ - current_` is a signed `std::ptrdiff_t`, so it is converted to `std::size_t` only after the
`< 2` check, where it cannot be negative.

All 16 tests pass under `gcc-asan` and `clang-asan`. All 8 builds below give the same full-day
output.

Full day, 15 interleaved runs, median (min-max). Old = commit `9e4c383`. The `itch_count.cpp`
source is the same for both; the `noinline` build moves the loop into a `noinline` function:

| | GCC in `main` | GCC `noinline` | Clang in `main` | Clang `noinline` |
|---|---|---|---|---|
| Span + offset | 0.375 (0.374-0.380) | 0.383 (0.382-0.392) | 0.383 (0.381-0.386) | 0.426 (0.424-0.431) |
| Three pointers | 0.368 (0.366-0.373) | 0.370 (0.367-0.374) | 0.370 (0.369-0.372) | 0.368 (0.367-0.372) |

- The pointer version takes 0.368-0.370 s in all four builds. The old one takes 0.375-0.426 s
  depending on compiler and surrounding code.
- The old `noinline` numbers differ from 2026-11-06 (GCC 0.429 then, 0.383 now; Clang 0.382
  then, 0.426 now). The `noinline` wrapper was written differently on the two days. This is the
  same sensitivity to surrounding code seen above.
- 0.368 s is about 22 GB/s and 730 M messages/s.
- Why pointers are faster was not examined in the assembly.

The `int remaining` experiment of 2026-11-06, repeated with the pointer version (15 interleaved
runs, loop in `main`, GCC / Clang): `std::size_t` 0.368 / 0.371 s, `int` 0.372 / 0.370 s. The
+17% GCC slowdown is gone; what is left (about 1% with GCC) is within the run-to-run spread.
`remaining` stays `std::size_t` anyway, for the overflow.

Why (checked 2026-11-12, GCC 13, `-O3 -march=native`, full day, 15 interleaved runs): it was the
same `lea` as in `frame()` (see 2026-11-11). In the span + offset version, `int` made GCC put `len`
in the base of `lea 2(base,index)`, the slow form; `std::size_t` put it in the index. Swapping only
base and index in the `int` build's assembly: 0.444 -> 0.377 s (`std::size_t`: 0.379 s), same
counts. With pointers the loop body is the same for both types.

Benchmark, 256 MiB, 5 interleaved rounds of 5 repetitions each, medians:

| | GCC 13 | Clang 18 |
|---|---|---|
| `frame` (unchanged) | 12.8 ms | 11.4 ms |
| `messages()`, span + offset | 11.4 ms | 11.4 ms |
| `messages()`, three pointers | 11.0 ms | 11.0 ms |
| `messages() \| views::take(n)`, span + offset | 13.0 ms | 12.3 ms |
| `messages() \| views::take(n)`, three pointers | 12.2 ms | 11.1 ms |

Cycles per message: the core clock was measured with `perf stat` (cycles divided by task clock:
5.44 GHz) and multiplied by the time per message. `messages()`: 7.6 cycles with both compilers.
`frame`: 8.9 cycles with GCC, 7.8 with Clang.

### Incrementing the end iterator, again

Same experiment as on 2026-11-06 (1-byte input, three `++` on the end iterator, built without the
assert):

| | Release | ASan |
|---|---|---|
| Span + offset | `position()` 2, 4, 6 | heap-buffer-overflow |
| Three pointers | `position()` 2, 4, 6 | no error |

With pointers, `end_ - current_` becomes negative and the signed `< 2` check stops `load()`, so
nothing is read past the input. But `position()` still reports more bytes than the input has,
and moving a pointer past `end_` is already undefined behaviour. The contract and the assert stay.

### frame() becomes a baseline

`frame()` moved to `itch::framer::baseline`, at the bottom of the header, without
`[[deprecated]]`: the namespace already says it is not for production code. It stays because the
benchmark compares against it and `FrameMatchesMessages` checks that both agree.

## 2026-11-10: read_be

The length prefix is now read with `itch::read_be<std::uint16_t>` (`include/itch/wire.hpp`), which
swaps bytes only on little-endian hosts. Before, the framer swapped unconditionally: wrong on a
big-endian host.

Cost for `messages()`: none. Full day, 15 interleaved runs, 0.368-0.370 s before and after, GCC and
Clang. With GCC the `noinline` loop is identical byte for byte.

Side effect on `baseline::frame()` with GCC (benchmark, 5 interleaved rounds):

| `frame()` | Time |
|---|---|
| before (`const std::size_t len`) | 12.84 ms |
| `read_be`, `const std::size_t len` | 12.84 ms |
| `read_be`, `std::uint16_t len` | 11.35 ms |

The type of `len` alone closes the GCC gap investigated on 2026-11-03: `frame()` now matches Clang
(11.4 ms).

## 2026-11-11: the cause is one lea

The next position is computed with one `lea` on the critical chain: `pos = pos + len + 2`. On Zen 4 a
three-part `lea` (base + index + displacement) is not symmetric. Measured with a chain of `lea`
instructions:

| `lea` | Latency |
|---|---|
| `lea (base,index)` | 1 cycle from either register |
| `lea 2(base,index)`, chain through the index | 1 cycle |
| `lea 2(base,index)`, chain through the base | 2 cycles |

In the framer `len` arrives last (it comes from the load), so it matters which register holds it.
The type of `len` only changes GCC's register choice:

- slow: `lea 0x2(%rax,%rcx),%rcx`, `len` is the base: 12.8 ms;
- fast: `lea 0x2(%rcx,%rax),%rcx`, `len` is the index: 11.4 ms.

Proof: in GCC's assembly of the slow version, swapping only base and index in that `lea` gives
12.81 -> 11.44 ms, same output. Ruled out on the way: `movbe` (same time with `-mno-movbe`), where
`len == 0` is tested, `movzx` elimination (1 cycle in both forms). All seven builds measured fit the
rule. `messages()` and the old span + offset iterator use the fast form with both compilers, so this
does not explain why the pointer version is faster.

The same `std::uint16_t` source can also produce a store and reload through the stack (seen in a
`noinline` build: 19.2 ms). The type is not what makes code fast; the instructions on the chain are.
Before writing down why a timing moved, find that instruction and check it is on the chain.

### A known-fast reference

`BM_ReferenceAsm` in `bench/bench_framer.cpp` is the `messages()` loop written in assembly, with
the fast `lea` form; it checks that it gives the same counts. It is 11% faster than `messages()`
(9.8 vs 11.0 ms, GCC and Clang, about 6.8 cycles per message, inside the estimated 6-7 cycle floor):
both compilers zero-extend the swapped length again, one more cycle on the chain, while
`movzwl` + `rolw` already leaves the upper bits at zero. Not pursued for now.

`scripts/perf_check.sh` runs both, interleaved, and fails if `messages()` / reference grows by
more than 5% over the ratio recorded for the same CPU and compiler (on the 7600X: 1.12 with GCC 13
and Clang 18). A slow `lea` would bring it to about 1.26. The ratio depends on the CPU, so each
machine keeps its own baseline.

### The chain floor, and why it does not matter (2026-11-11)

Latency per step of the chain, microbenchmark with the data in L1:

| Chain | Cycles |
|---|---|
| load + swap + extend + `lea` (what compilers emit) | 7 |
| load + swap + `lea` (the reference above) | 6 |
| load `2(pos, len)` + swap, `pos` updated off the chain | 5 |

A load with base + index costs the same 4 cycles as a plain one on Zen 4, so the next load can
compute its own address and the `lea` leaves the chain. Tried in the full loop, it gains nothing
(cycles per message, the reference vs this "lookahead", by hand in assembly):

| Data in | Reference | Lookahead |
|---|---|---|
| L2 (256 KiB) | 6.34 | 6.38 |
| RAM (256 MiB) | 6.79 | 6.85 |

Once the extra extension is gone, the chain is no longer the limit: something else holds the loop
at about 6.3 cycles from cache and 6.8 from RAM (the counter `++counts[type]` is worth about 0.4).
Stopped here: not identified, and not worth it for the framer. In C++, Clang does fold the address
into the load for the lookahead form; GCC merges the two `cur + 2 + len` back into one `lea`.

## Open questions

- Why the pointer version is faster and more stable (not the `lea` above: both use the fast form).
- What holds the loop at about 6.3 cycles per message once the chain is 5 or 6.
- Whether C++ source can make GCC and Clang drop the second zero-extension (about 11%).
- Why a page fault maps about 32 pages.
