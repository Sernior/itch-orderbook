// Walks a whole ITCH 5.0 file with itch::framer::messages() and prints the count per
// message type, total messages, bytes consumed, elapsed time and messages per second.
// Usage: itch_count <itch-file>
#include "itch/framer.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <itch-file>\n", argv[0]);
        return 2;
    }
    char const* const path = argv[1];

    auto const fd = ::open(path, O_RDONLY);
    if (fd == -1) {
        std::fprintf(stderr, "itch_count: %s: open failed (%s)\n", path, std::strerror(errno));
        return 1;
    }
    struct stat st{};
    if (::fstat(fd, &st) == -1) {
        std::fprintf(stderr, "itch_count: %s: fstat failed (%s)\n", path, std::strerror(errno));
        ::close(fd);
        return 1;
    }
    auto const size = static_cast<std::size_t>(st.st_size);
    if (size == 0) { // mmap rejects a zero length with a vague EINVAL
        std::fprintf(stderr, "itch_count: %s: file is empty\n", path);
        ::close(fd);
        return 1;
    }
    auto const* const data = static_cast<std::byte const*>(
        ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0));
    if (data == MAP_FAILED) {
        std::fprintf(stderr, "itch_count: %s: mmap failed (%s)\n", path, std::strerror(errno));
        ::close(fd);
        return 1;
    }
    ::close(fd); // the mapping keeps its own reference to the file

    auto const start = std::chrono::steady_clock::now();
    std::array<std::size_t, 256> counts{};
    auto const messages = itch::framer::messages(std::span<std::byte const>(data, size));
    auto it = messages.begin();
    for (; it != itch::framer::MessageSentinel{}; ++it) {
        ++counts[static_cast<std::uint8_t>((*it)[0])];
    }
    auto const finish = std::chrono::steady_clock::now();
    std::chrono::duration<double> const elapsed_seconds = finish - start;

    // std::size_t, not int: size alone is ~8.25e9 on a full day, which overflows int and would
    // turn a real error into a negative number.
    int exit_code = 0;
    std::size_t const remaining = size - it.position();
    if (remaining > 0) {
        std::fprintf(stderr, "itch_count: %s: %zu bytes remaining after last complete message\n",
                     path, remaining);
        exit_code = 1;
    }

    std::size_t total = 0;
    for (std::size_t i = 0; i < counts.size(); ++i) {
        if (counts[i] > 0) {
            std::fprintf(stdout, "%c: %zu\n", static_cast<char>(i), counts[i]);
            total += counts[i];
        }
    }
    std::fprintf(stdout, "total: %zu\n", total);
    std::fprintf(stdout, "bytes consumed: %zu\n", it.position());
    std::fprintf(stdout, "elapsed seconds: %.6f\n", elapsed_seconds.count());
    std::fprintf(stdout, "messages/s: %.0f\n",
                 static_cast<double>(total) / elapsed_seconds.count());
    std::fprintf(stdout, "bytes/s: %.0f\n",
                 static_cast<double>(it.position()) / elapsed_seconds.count());
    return exit_code;
}
