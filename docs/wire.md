# Wire

`include/itch/wire.hpp`.

## What it does

ITCH stores every integer field, and the framer's length prefix, in big-endian order, at any
offset. `read_be<T>` reads one such field: `memcpy` into an integer, then `std::byteswap` on
little-endian hosts only. `T` is one of the unsigned widths ITCH uses (1, 2, 4, 8 bytes), or a
strong type over one.

## Design

**`memcpy`, never a cast.** Fields sit at any offset, so a read is often misaligned:
`*reinterpret_cast<T const*>(p)` would be undefined behaviour. On x86 it still returns the right
value, so only UBSan would show it.

**One instruction per read.** With both compilers `memcpy` + `byteswap` becomes a single `movbe`
for 2, 4 and 8 bytes (setup `pinned`, [setups.md](setups.md), 2026-11-10).

**The 2-byte case leaves one instruction too many.** When the 16-bit value is widened, as the
framer does with the length, both compilers zero-extend it again after the load and the swap
(`movbew` + `movzwl` with MOVBE, `rolw` + `movzwl` without), where `xorl` + `movbew`, or the
extension the load already did, would be enough. In the framer that is one cycle on its critical
chain: an assembly version without it is 11% faster ([framer.md](framer.md)). For LLVM this is
issue [#241363][zext-issue], with two pull requests by the author of this repository
([#242676][zext-movbe] for MOVBE, [#243110][zext-generic] for the generic case).

## Tried and dropped

| Idea | Result |
|---|---|
| a loop building the value byte by byte (`v = (v << 8) \| byte`): `constexpr`, no endianness branch | Clang: 1 instruction at every width. GCC 13: 1 instruction for 2 bytes, 10 for 4 bytes, 22 for 8 bytes |
| `*reinterpret_cast<T const*>(p)` | undefined behaviour on misaligned fields |

[zext-issue]: https://github.com/llvm/llvm-project/issues/241363
[zext-movbe]: https://github.com/llvm/llvm-project/pull/242676
[zext-generic]: https://github.com/llvm/llvm-project/pull/243110
