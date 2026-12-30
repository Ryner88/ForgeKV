#include "forgekv/append_only_log.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <limits>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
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

class ScopedFd {
  public:
    explicit ScopedFd(int fd) : fd_(fd) {
    }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    ~ScopedFd() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    int get() const {
        return fd_;
    }

  private:
    int fd_;
};

LogError validate_private_file(int fd, bool directory) {
    struct stat info = {};
    if (::fstat(fd, &info) != 0) {
        return LogError::Io;
    }
    if ((directory ? !S_ISDIR(info.st_mode) : !S_ISREG(info.st_mode)) ||
        info.st_uid != ::geteuid() || (info.st_mode & 0077) != 0) {
        return LogError::UnsafePath;
    }
    return LogError::None;
}

int open_parent_without_symlinks(const std::filesystem::path& parent) {
    int current = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (current < 0) {
        return -1;
    }
    for (const auto& component : parent) {
        if (component == "/" || component == ".") {
            continue;
        }
        const int next =
            ::openat(current, component.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        ::close(current);
        if (next < 0) {
            return -1;
        }
        current = next;
    }
    return current;
}

LogError read_exact(int fd, std::span<std::byte> bytes, std::uint64_t offset) {
    std::size_t done = 0;
    while (done < bytes.size()) {
        const auto count = ::pread(fd, bytes.data() + done, bytes.size() - done,
                                   static_cast<off_t>(offset + done));
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return count == 0 ? LogError::Corruption : LogError::Io;
        }
        done += static_cast<std::size_t>(count);
    }
    return LogError::None;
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
    int mode_fd = ::openat(directory_fd, "MODE", O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (mode_fd >= 0) {
        const LogError safe = validate_private_file(mode_fd, false);
        if (safe != LogError::None) {
            ::close(mode_fd);
            return safe;
        }
        std::string content;
        std::array<char, 64> buffer{};
        while (true) {
            const auto count = ::read(mode_fd, buffer.data(), buffer.size());
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count < 0) {
                ::close(mode_fd);
                return LogError::Io;
            }
            if (count == 0) {
                break;
            }
            content.append(buffer.data(), static_cast<std::size_t>(count));
            if (content.size() > buffer.size()) {
                ::close(mode_fd);
                return LogError::Corruption;
            }
        }
        ::close(mode_fd);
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
    if (::unlinkat(directory_fd, "MODE.tmp", 0) != 0 && errno != ENOENT) {
        return LogError::Io;
    }
    mode_fd = ::openat(directory_fd, "MODE.tmp",
                       O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (mode_fd < 0) {
        return LogError::Io;
    }
    const auto* text = reinterpret_cast<const std::byte*>(kStandaloneMode.data());
    const bool good =
        write_exact(mode_fd, {text, kStandaloneMode.size()}) && ::fdatasync(mode_fd) == 0;
    ::close(mode_fd);
    if (!good || ::renameat(directory_fd, "MODE.tmp", directory_fd, "MODE") != 0) {
        ::unlinkat(directory_fd, "MODE.tmp", 0);
        return LogError::Io;
    }
    return LogError::None;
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
    ScopedFd parent_fd(open_parent_without_symlinks(parent));
    if (parent_fd.get() < 0) {
        return {LogError::UnsafePath, nullptr};
    }
    if (::mkdirat(parent_fd.get(), absolute.filename().c_str(), 0700) != 0 && errno != EEXIST) {
        return {LogError::Io, nullptr};
    }
    const int directory_fd = ::openat(parent_fd.get(), absolute.filename().c_str(),
                                      O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (directory_fd < 0) {
        return {LogError::UnsafePath, nullptr};
    }
    const LogError directory_safe = validate_private_file(directory_fd, true);
    if (directory_safe != LogError::None) {
        ::close(directory_fd);
        return {directory_safe, nullptr};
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
    const int log_fd =
        ::openat(directory_fd, "storage.log",
                 O_RDWR | O_CREAT | O_APPEND | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (log_fd < 0) {
        ::close(directory_fd);
        return {LogError::Io, nullptr};
    }
    auto log = std::unique_ptr<AppendOnlyLog>(new AppendOnlyLog({directory_fd, log_fd}));
    const LogError log_safe = validate_private_file(log_fd, false);
    if (log_safe != LogError::None) {
        return {log_safe, nullptr};
    }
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
    if (::fsync(parent_fd.get()) != 0) {
        return {LogError::Io, nullptr};
    }
    const LogError recovered = log->recover();
    if (recovered != LogError::None) {
        return {recovered, nullptr};
    }
    return {LogError::None, std::move(log)};
}

LogError AppendOnlyLog::recover() {
    const auto result = traverse(
        [&](const Record& record, std::uint64_t offset) {
            last_sequence_ = record.sequence;
            end_offset_ = offset + kRecordHeaderSize + record.key.size() + record.value.size();
        },
        true);
    if (result != LogError::None) {
        return result;
    }
    // A previous open may have truncated the tail but failed or exited before syncing it.
    // A clean-looking EOF cannot distinguish that case from a durable truncation.
    return ::fdatasync(log_fd_) == 0 ? LogError::None : LogError::Io;
}

LogError AppendOnlyLog::traverse(const Visitor& visitor, bool truncate_tail) const {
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
        const auto header_error = read_exact(log_fd_, header, offset);
        if (header_error != LogError::None) {
            return header_error;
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
        const auto frame_error = read_exact(log_fd_, frame, offset);
        if (frame_error != LogError::None) {
            return frame_error;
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
        if (::ftruncate(log_fd_, static_cast<off_t>(offset)) != 0) {
            return LogError::Io;
        }
    }
    return LogError::None;
}

LogError AppendOnlyLog::scan(const Visitor& visitor) const {
    const std::shared_lock lock(mutex_);
    if (!writable_) {
        return LogError::Io;
    }
    return traverse(visitor, false);
}

std::uint64_t AppendOnlyLog::last_sequence() const {
    const std::shared_lock lock(mutex_);
    return last_sequence_;
}

LogValueResult AppendOnlyLog::read_put(const RecordLocation& location,
                                       std::span<const std::byte> key) const {
    const std::shared_lock lock(mutex_);
    if (!writable_) {
        return {LogError::Io, {}};
    }
    if (key.empty() || key.size() > kMaxKeySize || location.value_size > kMaxValueSize) {
        return {LogError::InvalidRecord, {}};
    }
    // Size the read from bounded index metadata, never from unverified disk bytes.
    const auto size = kRecordHeaderSize + key.size() + location.value_size;
    if (location.offset > end_offset_ || size > end_offset_ - location.offset) {
        return {LogError::Corruption, {}};
    }
    std::vector<std::byte> frame(size);
    const auto error = read_exact(log_fd_, frame, location.offset);
    if (error != LogError::None) {
        return {error, {}};
    }
    auto decoded = decode_record(frame, location.sequence);
    if (decoded.error != CodecError::None || !decoded.record || decoded.consumed != size ||
        decoded.record->operation != Operation::Put ||
        decoded.record->value.size() != location.value_size ||
        !std::ranges::equal(decoded.record->key, key)) {
        return {LogError::Corruption, {}};
    }
    return {LogError::None, std::move(decoded.record->value)};
}

LogError AppendOnlyLog::append(const Record& record, RecordLocation* location) {
    const std::unique_lock lock(mutex_);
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
    if (location != nullptr) {
        *location = {end_offset_, record.sequence, record.value.size()};
    }
    end_offset_ += encoded.bytes.size();
    last_sequence_ = record.sequence;
    return LogError::None;
}

} // namespace forgekv
