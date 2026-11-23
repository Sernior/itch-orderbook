# itch-orderbook

Rebuilds the NASDAQ order book from a full trading day of TotalView-ITCH 5.0 messages, correctly
and fast, and measures both. C++23, GCC and Clang, Linux.

Status: the message framer and the parser are done (`include/itch/framer.hpp`, `parser.hpp`; notes
in `docs/framer.md` and `docs/parser.md`); the order book is next.

## Build and test

Requirements: Linux, CMake 3.25+, GCC 13+ or Clang 17+. GoogleTest and Google Benchmark are
downloaded by CMake. Optional: `clang-tidy-18`, `perf`.

```
cmake --preset gcc-asan && cmake --build --preset gcc-asan && ctest --preset gcc-asan
```

| Preset | Use |
|---|---|
| `gcc-asan`, `clang-asan` | Debug, AddressSanitizer + UBSan, tests |
| `gcc-release`, `clang-release` | `-O3 -march=native`, `itch_count` and benchmarks |
| `clang-tidy` | fails on the rules in `.clang-tidy`; after changing that file, build with `--clean-first` |

## Data

```
scripts/fetch_data.sh                                    # 3.5 GB download, 8.25 GB on disk, in data/
scripts/fetch_data.sh 01302019                           # optional second day: 4.8 GB, 11.2 GB
build/gcc-release/itch_count data/12302019.NASDAQ_ITCH50  # 268,744,780 messages
build/gcc-release/itch_check data/12302019.NASDAQ_ITCH50  # parser checks, prints OK
ITCH_FILE=data/12302019.NASDAQ_ITCH50 build/gcc-release/bench/bench_framer
```

The file is NASDAQ's public sample of 2019-12-30. The tests do not need it.

## Results

Work in progress: the order book does not exist yet.

| | Full day (12302019, 268,744,780 messages, 8.25 GB) |
|---|---|
| Framer, counting messages by type | 0.37 s, about 1.4 ns and 7.6 cycles per message |
| Parser, checked with `itch_check` | 0 malformed or unknown; counts equal to the type bytes |

| | Benchmark (first 256 MiB, 7.8 million messages) |
|---|---|
| Framer + parser, every message dispatched | about 3.7 ns per message, 2.7 times the framer |

Most of the parser's cost is branch mispredictions on the message type, which the order flow
makes hard to predict. Ryzen 5 7600X (Zen 4), GCC 13.3 and Clang 18.1, `-O3 -march=native`, data
already in RAM, one core. How it was measured, and what was tried: [docs/framer.md](docs/framer.md),
[docs/parser.md](docs/parser.md).

## Coding conventions

**Includes**
- Order: the project's own headers first, then the standard library, then third-party libraries
  (GoogleTest, Google Benchmark), then system headers (`<sys/mman.h>`). A blank line between groups,
  alphabetical order inside each group.
- Include what you use: every header includes what it names directly, never relying on what
  another header happens to include.

**Names and namespaces**
- Types and concepts in `PascalCase` (`MessageIterator`, `WireUnsigned`); functions and variables in
  `snake_case` (`read_be`, `position`); private members end with `_` (`current_`).
- One namespace per component (`itch::framer`); building blocks shared by several components live
  directly in `itch` (`itch::read_be`).
- Inside a namespace, names from an enclosing namespace are used unqualified: `read_be`, not
  `itch::read_be`, inside `itch::framer`.
- Reference implementations kept for benchmarks and tests go in a nested `baseline` namespace.

**Code**
- Template constraints go in a `requires` clause, not in the template parameter list, without
  parentheses when the constraint is a single concept: `requires WireUnsigned<T>`.
- Functions whose result must not be ignored are `[[nodiscard]]`.
- `noexcept` only on functions without preconditions (`read_be` on a fixed-size span, not on a
  pointer; not on `operator++` of an iterator). Types kept in containers check a nothrow move
  with `static_assert(std::is_nothrow_move_constructible_v<T>)`.
- `const` on everything that does not change, except parameters passed by value, always to the
  right of what it makes constant (east const): `std::size_t const n`, `std::byte const* p`.
- Lines of at most 100 columns.
- Wire fields are read with `read_be` (`memcpy`, swap only on little-endian hosts). No
  `reinterpret_cast` and no C-style casts.
- The `clang-tidy` preset fails the build on the rules it can check (`.clang-tidy`): casts,
  `const`, includes, common bugs.
- Prices are integers with 4 implied decimals, never floating point. Identifiers and quantities
  get strong types.
- Components are connected with templates, not virtual functions.

**Checks**
- Data from outside (file, network): always checked, also in Release.
- Violations of our own contracts: `assert(cond && "message")` plus a death test; no Release cost.

**Comments and docs**
- Comments describe the current code only. History, dated measurements and rejected alternatives
  go in `docs/<component>.md`, and the header points there.

**Tests**
- GoogleTest, run under AddressSanitizer + UBSan with `-D_GLIBCXX_ASSERTIONS` (presets `gcc-asan`,
  `clang-asan`).
- Byte buffers have the exact size, so a read past the end is caught. Expected values of byte
  tests are written in hex.
- Death tests go in a suite whose name ends in `DeathTest` and are skipped when `NDEBUG` is
  defined.

**Measurements**
- Benchmarks in Release only (`-O3 -march=native`). The measured code sits in a `noinline`
  function, is built with GCC and Clang, and variants are run interleaved on a pinned core.
- Every number in `docs/` says when and how it was measured.
- Before committing changes to hot code, run `scripts/perf_check.sh` (x86-64): it compares the
  code with a fixed assembly reference in the same run. The first run records the ratio for your
  CPU and compiler in `build/perf_baseline.json`; later runs fail if it grows by more than 5%.

**Git**
- Commit messages in English, imperative mood. Data files are never committed.

---

Copyright (c) 2026 Federico Abrignani. Source-available under the PolyForm Noncommercial License
1.0.0 (see LICENSE): free for noncommercial purposes, including personal study, research and
education. Commercial use requires a separate agreement.
