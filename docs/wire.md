# Wire: design notes

Notes on `include/itch/wire.hpp`. Measured on 2026-11-10 (Ryzen 5 7600X, GCC 13.3, Clang 18.1,
`-O3 -march=native`).

## Why `memcpy` + `byteswap`

`read_be` copies the bytes into an integer with `memcpy` and swaps them only on little-endian
hosts. With both compilers each read is a single `movbe`.

Rejected: a loop that builds the value byte by byte (`v = (v << 8) | byte`). It would be
`constexpr` and need no endianness branch, but GCC 13 does not recognise the pattern for 4 and
8 bytes:

| | 2 bytes | 4 bytes | 8 bytes |
|---|---|---|---|
| `memcpy` + `byteswap` (GCC, Clang) | 1 instruction | 1 | 1 |
| shift loop, Clang | 1 | 1 | 1 |
| shift loop, GCC | 1 | 10 | 22 |

Rejected: `*reinterpret_cast<const T*>(p)`. ITCH fields sit at any offset, so the read is often
misaligned, which is undefined behaviour. On x86 it still returns the right value, so only UBSan
shows it. `ReadsAtUnalignedAddress` exists for this: with a cast, it is the only test that fails.
