#pragma once

#include "forgekv/record_codec.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <shared_mutex>
#include <span>
#include <vector>

namespace forgekv {

enum class LogError {
    None,
    Io,
    LockUnavailable,
    UnsafePath,
    UnsupportedMode,
    Corruption,
    InvalidRecord,
    SequenceMismatch,
};

struct RecordLocation {
    std::uint64_t offset;
    std::uint64_t sequence;
    std::size_t value_size;
};

struct LogValueResult {
    LogError error;
    std::vector<std::byte> value;
};

class AppendOnlyLog;

struct OpenLogResult {
    LogError error;
    std::unique_ptr<AppendOnlyLog> log;
};

class AppendOnlyLog {
  public:
    using Visitor = std::function<void(const Record&, std::uint64_t)>;

    // Discard any state built by replay if opening the log fails.
    static OpenLogResult open(const std::filesystem::path& directory, const Visitor& replay = {});

    AppendOnlyLog(const AppendOnlyLog&) = delete;
    AppendOnlyLog& operator=(const AppendOnlyLog&) = delete;
    ~AppendOnlyLog();

    // A location is returned only after the complete frame has been synced.
    LogError append(const Record& record, RecordLocation* location = nullptr);
    LogValueResult read_put(const RecordLocation& location, std::span<const std::byte> key) const;
    LogError scan(const Visitor& visitor) const;
    std::uint64_t last_sequence() const;

  private:
    struct FileHandles {
        int directory;
        int log;
    };

    explicit AppendOnlyLog(FileHandles handles);
    LogError recover(const Visitor& replay);
    LogError traverse(const Visitor& visitor, bool truncate_tail) const;

    int directory_fd_;
    int log_fd_;
    mutable std::shared_mutex mutex_;
    std::uint64_t last_sequence_ = 0;
    std::uint64_t end_offset_ = 0;
    bool writable_ = true;
};

} // namespace forgekv
