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
    int exit_code = 0;
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <itch-file>\n", argv[0]);
        return 2;
    }
    const char* const path = argv[1];

    const auto fd = ::open(path, O_RDONLY);
    if (fd == -1) {
        std::fprintf(stderr, "itch_count: %s: open failed (%s)\n", path, std::strerror(errno));
        exit_code = 1;
        return exit_code;
    }
    struct stat st;
    if (::fstat(fd, &st) == -1) {
        std::fprintf(stderr, "itch_count: %s: fstat failed (%s)\n", path, std::strerror(errno));
        ::close(fd);
        exit_code = 1;
        return exit_code;
    }
    const std::size_t size = st.st_size;
    auto* const data = static_cast<std::byte const *>(::mmap(nullptr, size, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0));
    if (data == MAP_FAILED) {
        std::fprintf(stderr, "itch_count: %s: mmap failed (%s)\n", path, std::strerror(errno));
        ::close(fd);
        exit_code = 1;
        return exit_code;
    }
    ::close(fd);

    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    std::array<std::size_t, 256> counts{};
    const auto messages = itch::framer::messages(std::span<const std::byte>(data, size));
    auto it = messages.begin();
    for (; it != itch::framer::MessageSentinel{}; ++it) {
        const auto& message = *it;

        ++counts[static_cast<std::uint8_t>(message[0])];


    }
    const std::chrono::steady_clock::time_point finish = std::chrono::steady_clock::now();
    const std::chrono::duration<double> elapsed_seconds = finish - start;

    const std::size_t remaining = size - it.position(); // <-- Mystery if this is int much slower on GCC it changes the cycle above
    if (remaining > 0) {
        std::fprintf(stderr, "itch_count: %s: %zu bytes remaining after last complete message\n", path, remaining);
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
    std::fprintf(stdout, "messages/s: %.0f\n", total / elapsed_seconds.count());
    std::fprintf(stdout, "bytes/s: %.0f\n", it.position() / elapsed_seconds.count());
    return exit_code;
}
