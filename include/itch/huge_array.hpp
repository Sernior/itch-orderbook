// A fixed-size array for large tables of the book, allocated before the open.
//
// - Memory comes from mmap. From 2 MiB up, the block is aligned to 2 MiB and the kernel is asked
//   for transparent huge pages (madvise(MADV_HUGEPAGE)): fewer TLB misses on random access (with
//   them the fast book was about 1 ns per message faster, 2026-11-18). It is a request: if the
//   kernel gives 4 KiB pages, everything works the same, only slower.
// - Every element is value-initialized (zero bytes) at construction, which also touches every
//   page: no page fault later, while messages are being applied.
// - Movable, not copyable. Linux only (mmap, madvise).
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <new>
#include <type_traits>
#include <utility>

#include <sys/mman.h>

namespace itch {

template <typename T>
class HugeArray {
    static_assert(std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T>);

public:
    HugeArray() = default;

    explicit HugeArray(std::size_t size) : size_{size} {
        if (size == 0) {
            return;
        }
        std::size_t const bytes = size * sizeof(T);
        bool const huge = bytes >= huge_page;
        std::size_t const align = huge ? huge_page : small_page;
        // One huge page more than needed, to place the start on a 2 MiB boundary.
        mapped_ = round_up(bytes, align) + (huge ? huge_page : 0);
        void* const base = ::mmap(nullptr, mapped_, PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (base == MAP_FAILED) {
            throw std::bad_alloc{};
        }
        base_ = static_cast<std::byte*>(base);
        std::byte* const start = huge ? align_up(base_, huge_page) : base_;
#if defined(MADV_HUGEPAGE)
        if (huge) {
            ::madvise(start, round_up(bytes, huge_page), MADV_HUGEPAGE); // a request only
        }
#endif
        // Creates the elements (zero bytes) and touches every page. The pointer comes from the
        // placement new of the first element, not from a cast of the raw memory.
        data_ = ::new (static_cast<void*>(start)) T{};
        for (std::size_t i = 1; i < size; ++i) {
            ::new (static_cast<void*>(start + (i * sizeof(T)))) T{};
        }
    }

    HugeArray(HugeArray&& other) noexcept { swap(other); }
    HugeArray& operator=(HugeArray&& other) noexcept {
        HugeArray(std::move(other)).swap(*this);
        return *this;
    }
    HugeArray(HugeArray const&) = delete;
    HugeArray& operator=(HugeArray const&) = delete;
    ~HugeArray() {
        if (base_ != nullptr) {
            ::munmap(base_, mapped_);
        }
    }

    [[nodiscard]] T* data() noexcept { return data_; }
    [[nodiscard]] T const* data() const noexcept { return data_; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] T& operator[](std::size_t i) noexcept { return data_[i]; }
    [[nodiscard]] T const& operator[](std::size_t i) const noexcept { return data_[i]; }
    [[nodiscard]] T const* begin() const noexcept { return data_; }
    [[nodiscard]] T const* end() const noexcept { return data_ + size_; }

private:
    static constexpr std::size_t small_page = std::size_t{1} << 12;
    static constexpr std::size_t huge_page = std::size_t{1} << 21;

    static constexpr std::size_t round_up(std::size_t n, std::size_t a) {
        return (n + a - 1) & ~(a - 1);
    }
    static std::byte* align_up(std::byte* p, std::size_t a) {
        auto const addr = std::bit_cast<std::uintptr_t>(p);
        return p + (round_up(addr, a) - addr);
    }

    void swap(HugeArray& other) noexcept {
        std::swap(base_, other.base_);
        std::swap(mapped_, other.mapped_);
        std::swap(data_, other.data_);
        std::swap(size_, other.size_);
    }

    std::byte* base_ = nullptr; // what mmap returned
    std::size_t mapped_ = 0;    // bytes mapped
    T* data_ = nullptr;
    std::size_t size_ = 0;
};

} // namespace itch
