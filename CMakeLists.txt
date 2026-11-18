cmake_minimum_required(VERSION 3.25)
project(itch_orderbook LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# C++23 features we rely on: std::byteswap (GCC 12) and static_assert(false) in a discarded
# if constexpr branch (P2593: GCC 13, Clang 17). Fail early instead of mid-build.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 13)
    message(FATAL_ERROR "GCC 13 or newer is required (found ${CMAKE_CXX_COMPILER_VERSION})")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 17)
    message(FATAL_ERROR "Clang 17 or newer is required (found ${CMAKE_CXX_COMPILER_VERSION})")
endif()

option(ITCH_BUILD_TESTS "Build the GoogleTest suite" ON)
option(ITCH_BUILD_BENCH "Build the Google Benchmark suite (Release only)" OFF)
option(ITCH_CLANG_TIDY "Run clang-tidy (.clang-tidy) on our targets while building" OFF)

# Warnings for our targets only (not for fetched dependencies).
add_library(itch_warnings INTERFACE)
target_compile_options(itch_warnings INTERFACE -Wall -Wextra -Wpedantic)

# The library: header-only for now, under include/itch/.
add_library(itch INTERFACE)
target_include_directories(itch INTERFACE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(itch INTERFACE itch_warnings)

# Programs (file reader, counters, replay) go in src/.
add_executable(itch_count src/itch_count.cpp)
target_link_libraries(itch_count PRIVATE itch)
add_executable(itch_check src/itch_check.cpp)
target_link_libraries(itch_check PRIVATE itch)
add_executable(itch_book src/itch_book.cpp)
target_link_libraries(itch_book PRIVATE itch)
add_executable(itch_compare src/itch_compare.cpp)
target_link_libraries(itch_compare PRIVATE itch)

include(FetchContent)

if(ITCH_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(ITCH_BUILD_BENCH)
    add_subdirectory(bench)
endif()

# Only our targets: fetched dependencies are not checked.
if(ITCH_CLANG_TIDY)
    find_program(ITCH_CLANG_TIDY_EXE NAMES clang-tidy-18 clang-tidy REQUIRED)
    foreach(target itch_count itch_check itch_book itch_compare itch_tests bench_framer bench_parser
                   bench_order_index bench_book
                   latency_book)
        if(TARGET ${target})
            set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY ${ITCH_CLANG_TIDY_EXE})
        endif()
    endforeach()
endif()
