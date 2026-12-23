# ForgeKV

ForgeKV is an approved Computer Science Senior Project
for CS 4760 at Plymouth State University.

ForgeKV is a planned versioned key-value storage engine
using C++20. Its approved scope includes an interactive
terminal interface and three-node Raft consensus.

## Project Status

Approved for development and scheduled for Spring 2027.

Early development is authorized.

## Project Objectives

- Persistent key-value storage
- Custom binary append-only log
- In-memory indexing
- Record checksums and integrity verification
- Crash recovery and durable writes
- Snapshot creation, comparison and restoration
- Command-line interface
- Interactive terminal interface
- Three-node Raft consensus
- Leader election and log replication
- Majority commits and failure recovery
- Automated testing and performance benchmarking

## Potential Use Cases

- API identifiers
- API keys
- Application credentials
- Passwords
- Configuration management
- Historical key-value records

ForgeKV is an experimental storage engine.
Real credentials and secrets should not be stored
until appropriate security controls are implemented
and independently validated.

## Development Stack

- C++20
- GCC and Clang
- CMake and Ninja
- CTest
- Valgrind
- AddressSanitizer
- UndefinedBehaviorSanitizer
- LCOV
- Git and GitHub
- Ubuntu WSL2

## Build and Test

    cmake --preset gcc-debug
    cmake --build --preset gcc-debug
    ctest --preset gcc-debug

GoogleTest is fetched at a pinned release when a compatible local package is unavailable.

## Code Quality

The CI workflow builds and tests with GCC and Clang. It also checks C++ formatting,
runs Clang-Tidy and Cppcheck, and scans commits with Gitleaks. Cppcheck and Gitleaks
are project quality controls, not academic requirements.

Local checks, when the tools are installed:

    git ls-files -z '*.cpp' '*.hpp' '*.h' | xargs -0 -r clang-format --dry-run --Werror
    clang-tidy experiments/cpp20_check.cpp src/serialization/record_codec.cpp src/storage/append_only_log.cpp tests/unit/cpp20_environment_test.cpp tests/unit/record_codec_test.cpp tests/integration/append_only_log_test.cpp -p build/gcc --quiet
    cppcheck --enable=warning,performance,portability --error-exitcode=1 --std=c++20 --suppress=missingIncludeSystem -Iinclude experiments src include

## Development Roadmap

The project follows an approved 12-week roadmap
with authorized pre-semester development.

The Week 1 technical contracts cover the [record format](docs/design/record-format.md),
[storage engine](docs/design/storage-engine.md), [durability](docs/design/durability.md),
and [storage-to-Raft interface](docs/design/storage-raft-interface.md).

## Current Implementation Status

The development environment, foundation experiment, binary
record codec, and append-only storage log have been established.

The key index, GET API, snapshots, terminal interface and
Raft consensus implementation are pending.

## License

Pending selection.
