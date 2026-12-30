#pragma once

#include "forgekv/key_value_engine.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace forgekv {

struct SnapshotEntry {
    std::vector<std::byte> key;
    std::vector<std::byte> value;
};

bool valid_snapshot_name(const std::string& name);

class SnapshotReader {
  public:
    static std::pair<EngineError, std::unique_ptr<SnapshotReader>> open(int directory_fd,
                                                                        const std::string& name);
    ~SnapshotReader();
    SnapshotReader(const SnapshotReader&) = delete;
    SnapshotReader& operator=(const SnapshotReader&) = delete;

    EngineError next(std::optional<SnapshotEntry>& entry);
    EngineError validate();

  private:
    struct FileInfo {
        int fd;
        std::uint64_t count;
        std::uint64_t size;
    };
    explicit SnapshotReader(FileInfo info);

    int fd_;
    std::uint64_t remaining_;
    std::uint64_t size_;
    std::uint64_t offset_ = 32;
    std::vector<std::byte> previous_key_;
};

class SnapshotWriter {
  public:
    static std::pair<EngineError, std::unique_ptr<SnapshotWriter>>
    open(int directory_fd, const std::string& name, std::uint64_t sequence, std::uint64_t count);
    ~SnapshotWriter();
    SnapshotWriter(const SnapshotWriter&) = delete;
    SnapshotWriter& operator=(const SnapshotWriter&) = delete;

    EngineError append(KeyValueEngine::Bytes key, KeyValueEngine::Bytes value);
    EngineError publish();

  private:
    struct PendingFile {
        int directory_fd;
        int fd;
        std::string temporary;
        std::string final;
        std::uint64_t count;
    };
    explicit SnapshotWriter(PendingFile file);

    int directory_fd_;
    int fd_;
    std::string temporary_;
    std::string final_;
    std::uint64_t remaining_;
    bool published_ = false;
};

EngineError read_restore_intent(int directory_fd, std::optional<std::string>& name);
EngineError publish_restore_intent(int directory_fd, const std::string& name);
EngineError clear_restore_intent(int directory_fd);

} // namespace forgekv
