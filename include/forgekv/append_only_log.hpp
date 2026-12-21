#pragma once

#include "forgekv/record_codec.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <shared_mutex>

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

class AppendOnlyLog;

struct OpenLogResult {
    LogError error;
    std::unique_ptr<AppendOnlyLog> log;
};

class AppendOnlyLog {
  public:
    static OpenLogResult open(const std::filesystem::path& directory);

    AppendOnlyLog(const AppendOnlyLog&) = delete;
    AppendOnlyLog& operator=(const AppendOnlyLog&) = delete;
    ~AppendOnlyLog();

    LogError append(const Record& record);
    LogError scan(const std::function<void(const Record&, std::uint64_t)>& visitor) const;
    std::uint64_t last_sequence() const;

  private:
    struct FileHandles {
        int directory;
        int log;
    };

    explicit AppendOnlyLog(FileHandles handles);
    LogError recover();
    LogError traverse(const std::function<void(const Record&, std::uint64_t)>& visitor,
                      bool truncate_tail) const;

    int directory_fd_;
    int log_fd_;
    mutable std::shared_mutex mutex_;
    std::uint64_t last_sequence_ = 0;
    bool writable_ = true;
};

} // namespace forgekv
