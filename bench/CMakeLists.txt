FetchContent_Declare(
    googlebenchmark
    URL https://github.com/google/benchmark/archive/refs/tags/v1.9.1.tar.gz
    URL_HASH SHA256=32131c08ee31eeff2c8968d7e874f3cb648034377dfc32a4c377fa8796d84981
    DOWNLOAD_EXTRACT_TIMESTAMP ON
)
set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googlebenchmark)

add_executable(bench_framer bench_framer.cpp)
target_link_libraries(bench_framer PRIVATE itch benchmark::benchmark_main)

add_executable(bench_parser bench_parser.cpp)
target_link_libraries(bench_parser PRIVATE itch benchmark::benchmark_main)

add_executable(bench_order_index bench_order_index.cpp)
target_link_libraries(bench_order_index PRIVATE itch benchmark::benchmark_main)

add_executable(bench_book bench_book.cpp)
target_link_libraries(bench_book PRIVATE itch benchmark::benchmark_main)

# Not a Google Benchmark: one pass over a day, with a histogram of per-message latency.
add_executable(latency_book latency_book.cpp)
target_link_libraries(latency_book PRIVATE itch)
