# Parser

`include/itch/types.hpp`, `messages.hpp`, `parser.hpp`.

## What it does

`parse(msg, handler)` takes one message from the framer, starting at its type byte, and makes one
handler call: `on_<type>(decoded struct)` for the 12 decoded types (R, A, F, E, C, X, D, U, S, H, P,
Q), `on_other` for the 11 types of the specification that are recognised but not decoded,
`on_malformed` for a known type of the wrong length, `on_unknown` for a type the specification does
not define.

## Design

**Fields read from a fixed-size span.** Each decoder takes `std::span<std::byte const, N>`, with `N`
the message size, and reads a field with `read_be<T>(bytes.subspan<Offset, sizeof(T)>())`. An offset
past the end, or a span of the wrong size, does not compile; the code is the same as reading
through a pointer.

**Strong types.** Every field has its own type, an empty scoped enum over the wire integer
(`enum class Locate : std::uint16_t {};`), as `std::byte` is. With plain integer aliases, swapping
two fields of the same width compiles silently.

**The header is a member, not a base**, so every decoder can use designated initializers.
Inheritance only where the relation is real: `F : AddOrder` and `C : OrderExecuted`, which the book
handles as A and E. `P` (trade) starts like `A` but does not derive from it: it must never reach the
book.

**Strict lengths.** A known type is decoded only if its length is exactly the specification's: ITCH
does not promise that new fields are appended at the end (lengths changed between 4.1 and 5.0). A
longer message goes to `on_malformed`, with its bytes.

**A `MessageHandler` concept.** A handler missing a method gets one error, at the call, naming the
method.

## Measured

Setup `pinned` ([setups.md](setups.md)), 2026-11-12 and 13, GCC 13.3 and Clang 18.1.

**Checked on a whole day** (`itch_check`, 2019-12-30): the messages per type equal a plain count of
type bytes for all 18 types present; 0 malformed or unknown; timestamps below 24 h and never
decreasing; every add order's side `B` or `S`; no price above 200,000.0000. The closing cross of
AAPL in the file, $291.52, is its reported close for that day.

**Cost** (`bench/bench_parser.cpp`, the first 256 MiB of the file, 7,844,756 messages, in memory):

| ns per message | GCC | Clang |
|---|---|---|
| framer only | 1.39 | 1.39 |
| framer + `parse()`, a handler that counts | 3.73 | 3.73 |
| framer + `parse()`, a handler that reads the book's fields | 4.00 | 4.07 |

**Where the time goes: the branch on the message type.** The same messages grouped by type (all A,
then all D, ...) take 10.6 cycles each instead of 22.7, with no mispredictions instead of 0.48 per
message: about 12 of the 15 extra cycles are mispredicted type branches, about 25 cycles each. The
order flow causes them, not the code: a predictor that knew, in hindsight, the most frequent type
after the last 1 to 4 types would still miss 42-46% of them; the hardware misses 46-48%. Memory is
not a limit: the prefetcher brings every line of the file before it is needed. Over the whole day
the types mix more and the mispredictions rise to 0.55 per message.

## Tried and dropped

| Idea | Why not |
|---|---|
| plain aliases (`using Locate = std::uint16_t`) | swapping locate and tracking number compiled |
| the header as a base class | designated initializers cannot name a base |
| decoding a longer message of a known type as "probably right" | the specification does not promise appended fields |
