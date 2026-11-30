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

add_test(
    NAME foundation_cpp20
    COMMAND forgekv_foundation
)
