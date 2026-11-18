FetchContent_Declare(
    googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
    URL_HASH SHA256=7b42b4d6ed48810c5362c265a17faebe90dc2373c885e5216439d37927f02926
    DOWNLOAD_EXTRACT_TIMESTAMP ON
)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

include(GoogleTest)

add_executable(itch_tests
    smoke_test.cpp
    book_test.cpp
    fast_book_test.cpp
    framer_test.cpp
    huge_array_test.cpp
    level_book_test.cpp
    order_index_test.cpp
    parser_test.cpp
    wire_test.cpp
)
target_link_libraries(itch_tests PRIVATE itch GTest::gtest_main)
gtest_discover_tests(itch_tests)

# The prefetch must reach the assembly (x86-64 only: it is an asm statement there).
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    add_test(NAME OrderIndex.PrefetchInAssembly
             COMMAND ${CMAKE_COMMAND} -DCXX=${CMAKE_CXX_COMPILER}
                     -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/asm/prefetch.cpp
                     -DINC=${PROJECT_SOURCE_DIR}/include
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/asm/check_prefetch.cmake)
endif()
