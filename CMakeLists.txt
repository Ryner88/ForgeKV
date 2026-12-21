cmake_minimum_required(VERSION 3.20)

project(
    ForgeKV
    VERSION 0.1.0
    DESCRIPTION "Version-controlled key-value storage engine"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_executable(
    forgekv_foundation
    experiments/cpp20_check.cpp
)

target_compile_options(
    forgekv_foundation PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

enable_testing()

include(FetchContent)
find_package(GTest 1.18 CONFIG QUIET)
if(NOT GTest_FOUND)
    set(BUILD_GMOCK OFF CACHE BOOL "Build GoogleMock" FORCE)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(googletest)
endif()

add_executable(forgekv_tests tests/unit/cpp20_environment_test.cpp)
target_link_libraries(forgekv_tests PRIVATE GTest::gtest_main)
include(GoogleTest)
gtest_discover_tests(forgekv_tests)

add_test(
    NAME foundation_cpp20
    COMMAND forgekv_foundation
)
