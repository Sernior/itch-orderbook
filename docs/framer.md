# Framer

`include/itch/framer.hpp`.

## What it does

The file is a sequence of messages, each preceded by a 2-byte big-endian length (the prefix
belongs to the transport, the file or a MoldUDP64 block, not to ITCH):

```
[00 24][A ...36 bytes...][00 13][D ...19 bytes...][00 23][U ...35 bytes...] ...
```

`messages(input)` is a lazy view of the messages, as spans into the input: nothing is copied. It
stops at a truncated message or at a zero length (no ITCH message is empty), and the iterator's
`position()` gives the bytes consumed.

## Design

**Pull, not push.** `MessageIterator` and `MessageSentinel` make a forward, borrowed view that
composes with `std::views`. The push version, `frame(input, callback)`, was never faster and stays
only as the benchmark's baseline (`itch::framer::baseline`).

**Three pointers.** The iterator keeps `begin_`, `current_`, `end_` and the current length. With a
span and an offset instead, the same loop took 0.375 to 0.426 s depending on the compiler and on
the code around it; with pointers, 0.368-0.370 s in every build.

**The chain.** Each step loads the length, swaps its bytes and adds it to the position, and the
next step needs that position: this chain sets the speed. On Zen 4 a three-part `lea`
(base + index + 2) takes 1 cycle through the index and 2 through the base, so the length, which
arrives last, must be the index. Neither compiler chooses the order by latency: both happen to
emit the fast form for `messages()`, while GCC's `frame()` got the slow one (12.8 against 11.4 ms).
For LLVM this is issue [llvm/llvm-project#245627][lea-issue], which the author of this
repository is working on.

**The length is read with `read_be`** ([wire.md](wire.md)). Both compilers zero-extend it once
more than needed, one extra cycle on the chain.

## Measured

Setup `pinned` ([setups.md](setups.md)), 2026-11-07 to 2026-11-11, GCC 13.3 and Clang 18.1.

- Whole day (`itch_count`, file mapped with `mmap`): 0.368-0.370 s for 268,744,780 messages, about
  1.4 ns per message, 22 GB/s.
- Benchmark (`bench/bench_framer.cpp`, the first 256 MiB in memory): 11.0 ms with both compilers,
  7.6 cycles per message.
- The same loop in assembly, without that extra extension (`BM_ReferenceAsm`): 9.8 ms, 11% faster.
  `scripts/perf_check.sh` fails if `messages()` falls more than 5% further behind it than recorded
  for the machine (1.12 here).

Messages on 2019-12-30, all 18 types present (the counts match those reported by two other
projects on the same file):

| Type | Count | | Type | Count |
|---|---|---|---|---|
| A (add order) | 117,145,568 | | Q (cross trade) | 17,836 |
| D (order delete) | 114,360,997 | | Y (Reg SHO restriction) | 9,013 |
| U (order replace) | 21,639,067 | | H (trading action) | 8,966 |
| E (order executed) | 5,722,824 | | R (stock directory) | 8,906 |
| I (imbalance indicator) | 4,024,315 | | J (LULD auction collar) | 34 |
| X (order cancel) | 2,787,676 | | S (system event) | 6 |
| F (add order with MPID) | 1,485,888 | | K (IPO quoting period) | 3 |
| P (trade, non-cross) | 1,218,602 | | V (MWCB decline level) | 1 |
| L (participant position) | 215,161 | | | |
| C (executed with price) | 99,917 | | **Total** | **268,744,780** |

The 7 book types are 98.0% of the messages; A and D alone 86%.

## Tried and dropped

| Idea | Result |
|---|---|
| push, `frame(input, callback)` | GCC 12.8 ms against 11.3 (a slow `lea` form), Clang equal |
| span + offset in the iterator | 0.375-0.426 s depending on compiler and surrounding code |
| `noinline` on the length load | 4% slower with GCC, 17% with Clang |
| the next load computing its own address, the `lea` off the chain | no gain in the whole loop (6.34 against 6.38 cycles from L2) |

[lea-issue]: https://github.com/llvm/llvm-project/issues/245627
