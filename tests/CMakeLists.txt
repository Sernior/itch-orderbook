FetchContent_Declare(
    googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP ON
)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

include(GoogleTest)

add_executable(itch_tests
    smoke_test.cpp
    framer_test.cpp
    wire_test.cpp
)
target_link_libraries(itch_tests PRIVATE itch GTest::gtest_main)
gtest_discover_tests(itch_tests)
