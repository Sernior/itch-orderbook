// Compiled to assembly by check_prefetch.cmake: the prefetch must survive in a non-inlined
// function whose only effect is the prefetch, the case GCC 13 and 14 delete for
// __builtin_prefetch (GCC PR 109985).
#include "itch/order_index.hpp"
#include "itch/types.hpp"

#include <cstdint>

// Tells the CPU "start loading the slot of `ref`": the load runs while the caller does other
// work, and the line is then found in the cache (prefetcht0: every level, L1 included) instead
// of waiting for memory. It changes no value, so to the compiler it looks like a call with no
// effect: the case that gets deleted. noinline keeps it a separate function, as in the bug.
[[gnu::noinline]] void touch(itch::book::OrderIndex const& index, std::uint64_t ref) {
    index.prefetch(itch::OrderReference{ref});
}

int sum(itch::book::OrderIndex const& index, std::uint64_t const* refs, int n) {
    int s = 0;
    for (int i = 0; i < n; ++i) {
        touch(index, refs[i]);
        s += static_cast<int>(refs[i]);
    }
    return s;
}
