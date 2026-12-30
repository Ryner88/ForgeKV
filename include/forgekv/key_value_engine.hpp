#pragma once

#include "forgekv/append_only_log.hpp"

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <shared_mutex>
#include <span>
#include <vector>

namespace forgekv {

enum class EngineError {
    None,
    NotFound,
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

class KeyValueEngine {
  public:
    using Bytes = std::span<const std::byte>;

    [[nodiscard]] static OpenEngineResult open(const std::filesystem::path& directory);

    // A write or sync failure, or detected corruption, requires closing and reopening.
    [[nodiscard]] EngineError put(Bytes key, Bytes value);
    [[nodiscard]] DeleteResult delete_key(Bytes key);
    [[nodiscard]] GetResult get(Bytes key) const;

  private:
    KeyValueEngine() = default;

    struct KeyLess {
        using is_transparent = void;
        bool operator()(Bytes left, Bytes right) const;
    };

    // The index owns live keys; DELETE tombstones remain in the durable log.
    std::map<std::vector<std::byte>, RecordLocation, KeyLess> index_;
    std::unique_ptr<AppendOnlyLog> log_;
    mutable std::shared_mutex mutex_;
    mutable std::atomic<bool> needs_recovery_ = false;
};

} // namespace forgekv
