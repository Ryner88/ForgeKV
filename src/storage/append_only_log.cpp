#include "forgekv/append_only_log.hpp"

#include <array>
#include <cerrno>
#include <limits>
#include <span>
#include <string_view>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace forgekv {
namespace {

constexpr std::string_view kStandaloneMode = "FKV-MODE-1 standalone\n";
constexpr std::string_view kClusterMode = "FKV-MODE-1 cluster\n";

bool read_exact(int fd, std::span<std::byte> bytes, std::uint64_t offset) {
    std::size_t done = 0;
    while (done < bytes.size()) {
        const auto count = ::pread(fd, bytes.data() + done, bytes.size() - done,
                                   static_cast<off_t>(offset + done));
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        done += static_cast<std::size_t>(count);
    }
    return true;
}

bool write_exact(int fd, std::span<const std::byte> bytes) {
    std::size_t done = 0;
    while (done < bytes.size()) {
        const auto count = ::write(fd, bytes.data() + done, bytes.size() - done);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        done += static_cast<std::size_t>(count);
    }
    return true;
}

std::uint32_t read_u32(std::span<const std::byte> bytes, std::size_t offset) {
    std::uint32_t result = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        result |= static_cast<std::uint32_t>(std::to_integer<unsigned char>(bytes[offset + i]))
                  << (i * 8);
    }
    return result;
}

LogError ensure_mode(int directory_fd, bool empty_log) {
    int mode_fd = ::openat(directory_fd, "MODE", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (mode_fd >= 0) {
        std::array<char, 64> buffer{};
        const auto count = ::read(mode_fd, buffer.data(), buffer.size());
        ::close(mode_fd);
        if (count < 0) {
            return LogError::Io;
        }
        const std::string_view content(buffer.data(), static_cast<std::size_t>(count));
        if (content == kClusterMode) {
            return LogError::UnsupportedMode;
        }
        return content == kStandaloneMode ? LogError::None : LogError::Corruption;
    }
    if (errno != ENOENT) {
        return LogError::Io;
    }
    if (!empty_log) {
        return LogError::Corruption;
    }
    mode_fd =
        ::openat(directory_fd, "MODE", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (mode_fd < 0) {
        return LogError::Io;
    }
    const auto* text = reinterpret_cast<const std::byte*>(kStandaloneMode.data());
    const bool good =
        write_exact(mode_fd, {text, kStandaloneMode.size()}) && ::fdatasync(mode_fd) == 0;
    ::close(mode_fd);
    return good ? LogError::None : LogError::Io;
}

} // namespace

AppendOnlyLog::AppendOnlyLog(FileHandles handles)
    : directory_fd_(handles.directory), log_fd_(handles.log) {
}

AppendOnlyLog::~AppendOnlyLog() {
    ::close(log_fd_);
    ::close(directory_fd_);
}

OpenLogResult AppendOnlyLog::open(const std::filesystem::path& directory) {
    std::error_code path_error;
    const auto absolute = std::filesystem::absolute(directory, path_error).lexically_normal();
    if (path_error || absolute.filename().empty()) {
        return {LogError::Io, nullptr};
    }
    const auto parent = absolute.parent_path();
    if (::mkdir(absolute.c_str(), 0700) != 0 && errno != EEXIST) {
        return {LogError::Io, nullptr};
    }
    const int directory_fd = ::open(absolute.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory_fd < 0) {
        return {LogError::Io, nullptr};
    }
    struct stat mode_info = {};
    const bool mode_exists = ::fstatat(directory_fd, "MODE", &mode_info, AT_SYMLINK_NOFOLLOW) == 0;
    if (!mode_exists && errno != ENOENT) {
        ::close(directory_fd);
        return {LogError::Io, nullptr};
    }
    struct stat existing_log = {};
    const bool log_exists =
        ::fstatat(directory_fd, "storage.log", &existing_log, AT_SYMLINK_NOFOLLOW) == 0;
    if (!log_exists && errno != ENOENT) {
        ::close(directory_fd);
        return {LogError::Io, nullptr};
    }
    if (mode_exists && !log_exists) {
        ::close(directory_fd);
        return {LogError::Corruption, nullptr};
    }
    const int log_fd = ::openat(directory_fd, "storage.log",
                                O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (log_fd < 0) {
        ::close(directory_fd);
        return {LogError::Io, nullptr};
    }
    auto log = std::unique_ptr<AppendOnlyLog>(new AppendOnlyLog({directory_fd, log_fd}));
    if (::flock(log_fd, LOCK_EX | LOCK_NB) != 0) {
        return {errno == EWOULDBLOCK ? LogError::LockUnavailable : LogError::Io, nullptr};
    }
    struct stat log_info = {};
    if (::fstat(log_fd, &log_info) != 0) {
        return {LogError::Io, nullptr};
    }
    const LogError mode_error = ensure_mode(directory_fd, log_info.st_size == 0);
    if (mode_error != LogError::None) {
        return {mode_error, nullptr};
    }
    if (::fsync(directory_fd) != 0) {
        return {LogError::Io, nullptr};
    }
    const int parent_fd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (parent_fd < 0) {
        return {LogError::Io, nullptr};
    }
    const bool parent_synced = ::fsync(parent_fd) == 0;
    ::close(parent_fd);
    if (!parent_synced) {
        return {LogError::Io, nullptr};
    }
    const LogError recovered = log->recover();
    if (recovered != LogError::None) {
        return {recovered, nullptr};
    }
    return {LogError::None, std::move(log)};
}

LogError AppendOnlyLog::recover() {
    std::uint64_t count = 0;
    const LogError result =
        traverse([&count](const Record& record, std::uint64_t) { count = record.sequence; }, true);
    if (result == LogError::None) {
        last_sequence_ = count;
    }
    return result;
}

LogError AppendOnlyLog::traverse(const std::function<void(const Record&, std::uint64_t)>& visitor,
                                 bool truncate_tail) const {
    struct stat info = {};
    if (::fstat(log_fd_, &info) != 0 || info.st_size < 0) {
        return LogError::Io;
    }
    const auto file_size = static_cast<std::uint64_t>(info.st_size);
    std::uint64_t offset = 0;
    std::uint64_t sequence = 1;
    while (offset < file_size) {
        const auto remaining = file_size - offset;
        if (remaining < kRecordHeaderSize) {
            break;
        }
        std::array<std::byte, kRecordHeaderSize> header{};
        if (!read_exact(log_fd_, header, offset)) {
            return LogError::Io;
        }
        const auto header_result = decode_record(header, sequence);
        if (header_result.error != CodecError::TruncatedPayload &&
            header_result.error != CodecError::None) {
            return LogError::Corruption;
        }
        const std::uint64_t frame_size = kRecordHeaderSize + read_u32(header, 8) +
                                         static_cast<std::uint64_t>(read_u32(header, 12));
        if (remaining < frame_size) {
            break;
        }
        std::vector<std::byte> frame(static_cast<std::size_t>(frame_size));
        if (!read_exact(log_fd_, frame, offset)) {
            return LogError::Io;
        }
        const auto decoded = decode_record(frame, sequence);
        if (decoded.error != CodecError::None || !decoded.record.has_value()) {
            return LogError::Corruption;
        }
        visitor(*decoded.record, offset);
        offset += frame_size;
        if (sequence == std::numeric_limits<std::uint64_t>::max()) {
            if (offset != file_size) {
                return LogError::Corruption;
            }
            break;
        }
        ++sequence;
    }
    if (offset != file_size) {
        if (!truncate_tail) {
            return LogError::Corruption;
        }
        if (::ftruncate(log_fd_, static_cast<off_t>(offset)) != 0 || ::fdatasync(log_fd_) != 0) {
            return LogError::Io;
        }
    }
    return LogError::None;
}

LogError
AppendOnlyLog::scan(const std::function<void(const Record&, std::uint64_t)>& visitor) const {
    return traverse(visitor, false);
}

LogError AppendOnlyLog::append(const Record& record) {
    if (!writable_) {
        return LogError::Io;
    }
    if (last_sequence_ == std::numeric_limits<std::uint64_t>::max() ||
        record.sequence != last_sequence_ + 1) {
        return LogError::SequenceMismatch;
    }
    const auto encoded = encode_record(record);
    if (encoded.error != CodecError::None) {
        return LogError::InvalidRecord;
    }
    if (!write_exact(log_fd_, encoded.bytes) || ::fdatasync(log_fd_) != 0) {
        writable_ = false;
        return LogError::Io;
    }
    last_sequence_ = record.sequence;
    return LogError::None;
}

} // namespace forgekv
