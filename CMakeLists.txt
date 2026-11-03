cmake_minimum_required(VERSION 3.25)
project(itch_orderbook LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ITCH_BUILD_TESTS "Build the GoogleTest suite" ON)
option(ITCH_BUILD_BENCH "Build the Google Benchmark suite (Release only)" OFF)

# Warnings for our targets only (not for fetched dependencies).
add_library(itch_warnings INTERFACE)
target_compile_options(itch_warnings INTERFACE -Wall -Wextra -Wpedantic)

# The library: header-only for now, under include/itch/.
add_library(itch INTERFACE)
target_include_directories(itch INTERFACE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(itch INTERFACE itch_warnings)

# Programs (file reader, counters, replay) go in src/, e.g.:
# add_executable(itch_count src/itch_count.cpp)
# target_link_libraries(itch_count PRIVATE itch)

include(FetchContent)

if(ITCH_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(ITCH_BUILD_BENCH)
    add_subdirectory(bench)
endif()
