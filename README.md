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
    clang-tidy experiments/cpp20_check.cpp src/serialization/record_codec.cpp src/storage/append_only_log.cpp src/storage/key_value_engine.cpp src/storage/snapshot_store.cpp tests/unit/cpp20_environment_test.cpp tests/unit/record_codec_test.cpp tests/integration/append_only_log_test.cpp tests/integration/append_only_log_failure_test.cpp tests/integration/crash_recovery_test.cpp tests/integration/key_value_engine_test.cpp tests/integration/snapshot_management_test.cpp -p build/gcc --quiet
    cppcheck --enable=warning,performance,portability --error-exitcode=1 --std=c++20 --suppress=missingIncludeSystem -Iinclude experiments src include

## Development Roadmap

The project follows an approved 12-week roadmap
with authorized pre-semester development.

The Week 1 technical contracts cover the [record format](docs/design/record-format.md),
[storage engine](docs/design/storage-engine.md), [durability](docs/design/durability.md),
and [storage-to-Raft interface](docs/design/storage-raft-interface.md).

## Current Implementation Status

The standalone engine supports durable PUT and DELETE, and indexed GET.
It rebuilds the in-memory index from the binary log when opened.
Open trims any incomplete final record and syncs the log before accepting
writes, even on a retry that finds no remaining tail. A damaged complete
record makes open fail without changing the log.
Standalone snapshot creation, comparison and restoration are implemented.
Terminal interfaces and Raft are pending.

### Standalone PUT, GET and DELETE

Link `forgekv_key_value_engine` and include `forgekv/key_value_engine.hpp`.
Call `KeyValueEngine::open(path)` once per database. The directory must
be private and its parent must already exist.

```cpp
#include "forgekv/key_value_engine.hpp"

#include <array>
#include <cstddef>

forgekv::EngineError example() {
    auto db = forgekv::KeyValueEngine::open("example-db");
    if (db.error != forgekv::EngineError::None) {
        return db.error;
    }
    const std::array key{std::byte{'k'}};
    const std::array value{std::byte{0}, std::byte{0xff}};
    const auto status = db.engine->put(key, value);
    if (status != forgekv::EngineError::None) {
        return status;
    }
    auto result = db.engine->get(key);
    // On success, result.value owns the bytes and can be empty.
    if (result.error != forgekv::EngineError::None) {
        return result.error;
    }
    const auto removed = db.engine->delete_key(key);
    // removed.existed is true if a value was visible before this tombstone.
    return removed.error;
}
```

A missing key returns `EngineError::NotFound`. DELETE appends a durable
tombstone even for a missing key; `DeleteResult::existed` reports whether
a value was visible immediately before it, and is false on error.
After a write or sync failure, or a GET that detects corruption,
close and reopen the database
before reading or writing. The call that detects corruption returns
`EngineError::Corruption`; subsequent calls return `EngineError::Io`.
Recovery can retain a complete record even if the caller saw an error.

### Standalone snapshots

`create_snapshot(name)` saves the live keys and values at one committed log
sequence. `compare_snapshots(from, to)` returns keys added, modified or deleted
between two saved states. `restore_snapshot(name)` appends the changes needed to
recover that state while keeping earlier log records. Snapshot names contain 1 to
64 ASCII letters, digits, underscores or hyphens. A name cannot be reused.
An interrupted restore resumes before the next open returns a usable engine.
See the [snapshot format and restore contract](docs/design/snapshots.md).

## License

Pending selection.
