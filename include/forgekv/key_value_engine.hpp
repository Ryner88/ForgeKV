#pragma once

#include "forgekv/append_only_log.hpp"

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <shared_mutex>
#include <span>
#include <string>
#include <vector>

namespace forgekv {

enum class EngineError {
    None,
    NotFound,
    AlreadyExists,
    InvalidArgument,
    UnsupportedMode,
    Unavailable,
    Corruption,
    LockUnavailable,
    UnsafePath,
    Io,
};

class KeyValueEngine;

struct OpenEngineResult {
    EngineError error;
    std::unique_ptr<KeyValueEngine> engine;
};

struct GetResult {
    EngineError error;
    std::vector<std::byte> value;
};

struct DeleteResult {
    EngineError error;
    bool existed;
};

enum class SnapshotChangeKind { Added, Modified, Deleted };

struct SnapshotChange {
    std::vector<std::byte> key;
    SnapshotChangeKind kind;

    bool operator==(const SnapshotChange&) const = default;
};

struct CompareSnapshotsResult {
    EngineError error;
    std::vector<SnapshotChange> changes;
};

class KeyValueEngine {
  public:
    using Bytes = std::span<const std::byte>;

    [[nodiscard]] static OpenEngineResult open(const std::filesystem::path& directory);

    // A write or sync failure, or detected corruption, requires closing and reopening.
    [[nodiscard]] EngineError put(Bytes key, Bytes value);
    [[nodiscard]] DeleteResult delete_key(Bytes key);
    [[nodiscard]] GetResult get(Bytes key) const;
    [[nodiscard]] EngineError create_snapshot(const std::string& name);
    [[nodiscard]] CompareSnapshotsResult compare_snapshots(const std::string& from,
                                                           const std::string& to) const;
    [[nodiscard]] EngineError restore_snapshot(const std::string& name);

  private:
    KeyValueEngine() = default;

    struct KeyLess {
        using is_transparent = void;
        bool operator()(Bytes left, Bytes right) const;
    };

    EngineError put_unlocked(Bytes key, Bytes value);
    DeleteResult delete_unlocked(Bytes key);
    EngineError finish_restore_unlocked(const std::string& name);

    // The index owns live keys; DELETE tombstones remain in the durable log.
    std::map<std::vector<std::byte>, RecordLocation, KeyLess> index_;
    std::unique_ptr<AppendOnlyLog> log_;
    mutable std::shared_mutex mutex_;
    mutable std::atomic<bool> needs_recovery_ = false;
};

} // namespace forgekv
