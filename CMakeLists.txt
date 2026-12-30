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

add_library(forgekv_record_codec src/serialization/record_codec.cpp)
target_include_directories(forgekv_record_codec PUBLIC include)
target_compile_options(forgekv_record_codec PRIVATE -Wall -Wextra -Wpedantic)

add_library(forgekv_append_only_log src/storage/append_only_log.cpp)
target_link_libraries(forgekv_append_only_log PUBLIC forgekv_record_codec)
target_compile_options(forgekv_append_only_log PRIVATE -Wall -Wextra -Wpedantic)

add_library(forgekv_key_value_engine src/storage/key_value_engine.cpp src/storage/snapshot_store.cpp)
target_link_libraries(forgekv_key_value_engine PUBLIC forgekv_append_only_log)
target_compile_options(forgekv_key_value_engine PRIVATE -Wall -Wextra -Wpedantic)

include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
find_package(GTest 1.18 CONFIG QUIET)
if(NOT GTest_FOUND)
    set(BUILD_GMOCK OFF CACHE BOOL "Build GoogleMock" FORCE)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.tar.gz
        URL_HASH SHA256=6e3191c1455468b3fc35a417fb565c1c5071aee1b7e7f85e30cf48a98d37d8b5
    )
    FetchContent_MakeAvailable(googletest)
endif()

add_executable(forgekv_tests tests/unit/cpp20_environment_test.cpp tests/unit/record_codec_test.cpp
                           tests/integration/append_only_log_test.cpp
                           tests/integration/append_only_log_failure_test.cpp
                           tests/integration/crash_recovery_test.cpp
                           tests/integration/key_value_engine_test.cpp)
target_sources(forgekv_tests PRIVATE tests/integration/snapshot_management_test.cpp)
target_link_libraries(forgekv_tests PRIVATE GTest::gtest_main forgekv_key_value_engine)
target_link_options(forgekv_tests PRIVATE "LINKER:--wrap=write" "LINKER:--wrap=fdatasync"
                                         "LINKER:--wrap=ftruncate")
# GCC and Clang on 64-bit Linux use _Znwm for operator new(std::size_t).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    target_link_options(forgekv_tests PRIVATE "LINKER:--wrap=_Znwm")
    target_compile_definitions(forgekv_tests PRIVATE FORGEKV_WRAP_NEW)
endif()
include(GoogleTest)
gtest_discover_tests(forgekv_tests)

add_test(
    NAME foundation_cpp20
    COMMAND forgekv_foundation
)
