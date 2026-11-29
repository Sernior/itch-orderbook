# Parser: design and measurements

Notes on `include/itch/types.hpp`, `messages.hpp` and `parser.hpp`: why the parser looks the way it
does, how it was checked, and what it costs. Setup `pinned` ([setups.md](setups.md)) for
everything in this file; other conditions as in [framer.md](framer.md#measurement-conditions)
unless stated otherwise.

## The job

`parse(msg, handler)` takes one message from the framer, starting at the type byte, and calls one
handler method: `on_<type>(decoded struct)` for the 12 decoded types (R, A, F, E, C, X, D, U, S,
H, P, Q), `on_other` for the 11 types of the spec that are recognised but not decoded,
`on_malformed` for a known type of the wrong length, `on_unknown` for a type the spec does not
define. Sans-I/O: it reads nothing but `msg`.

## 2026-11-11/12: design

**Fields are read from a fixed-size span.** Each decoder takes `std::span<std::byte const, N>`,
with `N` the message size, and reads each field with `read_be<T>(bytes.subspan<Offset,
sizeof(T)>())`. An offset past the end, or a span of the wrong size, does not compile (checked
with GCC and Clang). The generated code is the same as reading through a pointer.

**Strong types.** Every field has its own type, an empty scoped enum over the wire integer
(`enum class Locate : std::uint16_t {};`), the same idea as `std::byte`. `read_be<Locate>` reads
the integer and wraps it. A `using Locate = std::uint16_t` alias was rejected: swapping locate and
tracking number compiled silently. Types shared with the book are in `itch`, the others in
`itch::parser`.

**Header as a member, not a base.** Designated initializers cannot name a base class, so with a
base every decoder would list its fields by position. Inheritance is used where the derived part
is small and the relation is real: `F : AddOrder` and `C : OrderExecuted`, so the book handles them
with the code for A and E. `P` (Trade) has the same first fields as `A` but does not derive from
it: it must never be added to the book. `U` has two `OrderReference` fields; only the designated
initializers and the tests keep them apart (swapping them makes three tests fail).

**Timestamp.** It has 6 bytes at offset 5: the decoder reads 8 bytes from offset 3 (tracking number
and timestamp) and masks off the tracking number. Reading 2 + 4 bytes was the alternative; the two
were not compared.

**Strict lengths.** A known type is decoded only if its length is exactly the spec's. ITCH does not
promise that new fields are appended at the end (lengths changed between 4.1 and 5.0), so a longer
message is not decoded as "probably right": it goes to `on_malformed`, with its bytes, and the
handler decides what to do. An empty message is a precondition (the framer never produces one):
`assert` and a death test, no Release cost.

**`MessageHandler` concept.** `parse()` requires it. A handler missing a method gets one error at
the call, naming the method, instead of one error per `case` inside `parse()`. The arguments are
written with `std::declval` as `parse()` passes them: each struct as a temporary, the type and the
message as lvalues.

## Tests

For every decoded type: a real message from 12302019 with every field checked, and a message whose
every byte holds its own offset (`00 01 02 ...`), so each field reads back as the offsets it spans:
a wrong offset, width or byte order fails, and a field type too narrow for its expected value does
not compile. Errors inserted on purpose in copies of the decoders (32-bit timestamp mask, no mask,
price or shares at the wrong offset, the two references of `U` swapped) each failed at least one
test. Without the mask only the header test failed: real messages have tracking number 0.

`parse()` is tested with a handler that records its calls: dispatch per type, one byte more or less
for each decoded type, an unknown type followed by a valid message through the framer, and the
empty-message assert.

## 2026-11-12: full day with itch_check

`itch_check` parses the whole file with a checking handler. On 12302019, with GCC, Clang and the
AddressSanitizer + UBSan build:

| Check | Result |
|---|---|
| Messages per type, parser vs a plain count of type bytes | equal for all 18 types present |
| Malformed / unknown | 0 / 0 |
| Timestamps of 24 h or more / decreasing | 0 / 0 over the whole day |
| Add Order side other than `B` or `S` | 0 |
| Price above 200,000.0000 | 0 |

On a small file built with one violation of each kind it reports all six and exits with 1.

The closing cross of AAPL in the file (`Q`, type `C`) is 1,335,177 shares at $291.52; the reported
close of AAPL on 2019-12-30 is $291.52 (Nasdaq-listed: its official close is the Nasdaq closing
cross).

## 2026-11-13: what parse() costs

`bench/bench_parser.cpp`, interleaved, 15 repetitions, medians (coefficient of variation at most
1%), first 256 MiB of the file (7,844,756 messages):

| | GCC 13 | Clang 18 |
|---|---|---|
| Framer only | 10.9 ms (1.39 ns per message) | 10.9 ms |
| `parse()`, handler that counts | 29.2 ms (+2.34 ns) | 29.3 ms (+2.34 ns) |
| `parse()`, handler that reads the book's fields | 31.3 ms (+2.61 ns) | 32.0 ms (+2.68 ns) |

Reading the fields adds little; the cost is in the dispatch. A first version of the counting
handler did the same thing in every method, and Clang removed the whole `switch`: the benchmark
measured the framer alone. Each outcome now counts in its own place.

`perf stat`, per message:

| | Cycles | Instructions | Branch misses |
|---|---|---|---|
| Framer only | 7.6 | 14-16 | 0 |
| `parse()`, counting | 20.1 | 25-26 | 0.46 |
| `parse()`, fields | 21.6-22.0 | 33-36 | 0.46 |

**The cause, isolated.** The same messages with the same bytes, grouped by type (all `A`, then all
`D`, ...), in an experiment not kept in the repo. The instructions are the same (33.3 per
message); only the order of the types changes. The framer alone takes the same time in both orders,
so memory is not the difference.

| `parse()`, counting | Original order | Grouped by type |
|---|---|---|
| GCC | 22.7 cycles, 0.48 misses, 33.4 ms | 10.6 cycles, 0 misses, 15.6 ms |
| Clang | 22.2 cycles | 10.4 cycles |

About 12 of the 15 extra cycles are mispredictions of the branch on the message type, about 25
cycles each; the rest are the extra instructions.

**How predictable the type is.** On the same 256 MiB, a predictor that knows in hindsight the most
frequent next type after the last k types would miss 46% (k = 1), 44% (k = 2), 42% (k = 4). The
hardware misses 46-48%. The mispredictions come from the order flow, where adds, deletes and
replaces of many stocks interleave, not from the code.

**Full day** (whole file mapped, the same handlers, `perf stat` user-space events):

| Per message | Framer only | `parse()`, counting | `parse()`, fields |
|---|---|---|---|
| Time, GCC / Clang | 0.367 / 0.371 s | 1.137 / 1.235 s | 1.296 / 1.234 s |
| Cycles, GCC / Clang | 7.45 / 7.49 | 23.0 / 24.9 | 25.8 / 24.8 |
| Branch misses | 0 | 0.55 | 0.55 |
| Demand loads served from DRAM | about 0 | about 0 | about 0 |
| Lines brought into L1 by the hardware prefetcher | 0.48 | 0.48 | 0.48 |

The full day mixes types more evenly than its first hours (A and D are 44% and 43% of the day,
32.6% and 28.4% of the first 256 MiB), and misses rise from 0.46 to 0.55 per message. 0.48 lines
per message is one 64-byte line per 64 bytes of file: the prefetcher brings every line before it is
needed, so memory limits neither the framer nor the parser. (The cache events were counted 83% of
the time and scaled by perf.)

These numbers describe one day of 2019. The mechanism (an unpredictable type per message) is likely
general; the proportions are not, so no optimisation here relies on them.

## Open questions

- Reading the next message's position and type before dispatching the current one (or framing a
  batch first and dispatching it afterwards) should not change how often the type branch is
  mispredicted, but might lower the cost of each miss: today the work that finds the next type comes
  after the branch and is thrown away with it. Hypothesis, not measured; to be measured with the
  book, on the whole pipeline.
- How the type mix of other days compares.
