#include "snapshot_store.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace forgekv {
namespace {

void put_u32(std::span<std::byte> bytes, std::size_t offset, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) {
        bytes[offset + i] = std::byte((value >> (8 * i)) & 0xff);
    }
}

void put_u64(std::span<std::byte> bytes, std::size_t offset, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        bytes[offset + i] = std::byte((value >> (8 * i)) & 0xff);
    }
}

std::uint32_t get_u32(std::span<const std::byte> bytes, std::size_t offset) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        value |= std::uint32_t(std::to_integer<unsigned char>(bytes[offset + i])) << (8 * i);
    }
    return value;
}

std::uint64_t get_u64(std::span<const std::byte> bytes, std::size_t offset) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value |= std::uint64_t(std::to_integer<unsigned char>(bytes[offset + i])) << (8 * i);
    }
    return value;
}

EngineError read_exact(int fd, std::span<std::byte> bytes, std::uint64_t offset) {
    std::size_t done = 0;
    while (done < bytes.size()) {
        const auto count = ::pread(fd, bytes.data() + done, bytes.size() - done,
                                   static_cast<off_t>(offset + done));
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return count == 0 ? EngineError::Corruption : EngineError::Io;
        }
        done += static_cast<std::size_t>(count);
    }
    return EngineError::None;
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

EngineError private_file(int fd, std::uint64_t& size) {
    struct stat info = {};
    if (::fstat(fd, &info) != 0) {
        return EngineError::Io;
    }
    if (!S_ISREG(info.st_mode) || info.st_uid != ::geteuid() || (info.st_mode & 0077) != 0) {
        return EngineError::UnsafePath;
    }
    if (info.st_size < 0) {
        return EngineError::Corruption;
    }
    size = static_cast<std::uint64_t>(info.st_size);
    return EngineError::None;
}

std::string filename(const std::string& name) {
    return "snapshot-" + name + ".fks";
}

constexpr std::array<std::byte, 4> kSnapshotMagic{std::byte{'F'}, std::byte{'K'}, std::byte{'V'},
                                                  std::byte{'S'}};
constexpr std::array<std::byte, 4> kIntentMagic{std::byte{'F'}, std::byte{'K'}, std::byte{'V'},
                                                std::byte{'R'}};

} // namespace

bool valid_snapshot_name(const std::string& name) {
    if (name.empty() || name.size() > 64) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_' || c == '-';
    });
}

SnapshotReader::SnapshotReader(FileInfo info)
    : fd_(info.fd), remaining_(info.count), size_(info.size) {
}

SnapshotReader::~SnapshotReader() {
    ::close(fd_);
}

std::pair<EngineError, std::unique_ptr<SnapshotReader>>
SnapshotReader::open(int directory_fd, const std::string& name) {
    if (!valid_snapshot_name(name)) {
        return {EngineError::InvalidArgument, nullptr};
    }
    const auto path = filename(name);
    const int fd =
        ::openat(directory_fd, path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (errno == ENOENT) {
            return {EngineError::NotFound, nullptr};
        }
        return {errno == ELOOP ? EngineError::UnsafePath : EngineError::Io, nullptr};
    }
    std::uint64_t size = 0;
    auto error = private_file(fd, size);
    if (error == EngineError::None && size < 32) {
        error = EngineError::Corruption;
    }
    std::array<std::byte, 32> header{};
    if (error == EngineError::None) {
        error = read_exact(fd, header, 0);
    }
    if (error == EngineError::None &&
        (!std::equal(kSnapshotMagic.begin(), kSnapshotMagic.end(), header.begin()) ||
         get_u32(header, 4) != 1 || get_u32(header, 24) != crc32c({header.data(), 24}) ||
         get_u32(header, 28) != 0)) {
        error = EngineError::Corruption;
    }
    if (error != EngineError::None) {
        ::close(fd);
        return {error, nullptr};
    }
    try {
        return {EngineError::None, std::unique_ptr<SnapshotReader>(new SnapshotReader(
                                       FileInfo{fd, get_u64(header, 16), size}))};
    } catch (...) {
        ::close(fd);
        throw;
    }
}

EngineError SnapshotReader::next(std::optional<SnapshotEntry>& entry) {
    entry.reset();
    if (remaining_ == 0) {
        return offset_ == size_ ? EngineError::None : EngineError::Corruption;
    }
    if (offset_ > size_ || size_ - offset_ < 12) {
        return EngineError::Corruption;
    }
    std::array<std::byte, 12> prefix{};
    auto error = read_exact(fd_, prefix, offset_);
    if (error != EngineError::None) {
        return error;
    }
    const auto key_size = get_u32(prefix, 0);
    const auto value_size = get_u32(prefix, 4);
    if (key_size == 0 || key_size > kMaxKeySize || value_size > kMaxValueSize ||
        size_ - offset_ - 12 < std::uint64_t(key_size) + value_size) {
        return EngineError::Corruption;
    }
    std::vector<std::byte> encoded(8 + std::size_t(key_size) + value_size);
    std::copy_n(prefix.begin(), 8, encoded.begin());
    error = read_exact(fd_, {encoded.data() + 8, encoded.size() - 8}, offset_ + 12);
    if (error != EngineError::None) {
        return error;
    }
    if (get_u32(prefix, 8) != crc32c(encoded)) {
        return EngineError::Corruption;
    }
    SnapshotEntry result;
    result.key.assign(encoded.begin() + 8, encoded.begin() + 8 + key_size);
    result.value.assign(encoded.begin() + 8 + key_size, encoded.end());
    if (!previous_key_.empty() &&
        !std::ranges::lexicographical_compare(previous_key_, result.key)) {
        return EngineError::Corruption;
    }
    previous_key_ = result.key;
    offset_ += 12 + std::uint64_t(key_size) + value_size;
    --remaining_;
    if (remaining_ == 0 && offset_ != size_) {
        return EngineError::Corruption;
    }
    entry = std::move(result);
    return EngineError::None;
}

EngineError SnapshotReader::validate() {
    std::optional<SnapshotEntry> entry;
    do {
        const auto error = next(entry);
        if (error != EngineError::None) {
            return error;
        }
    } while (entry);
    return EngineError::None;
}

SnapshotWriter::SnapshotWriter(PendingFile file)
    : directory_fd_(file.directory_fd), fd_(file.fd), temporary_(std::move(file.temporary)),
      final_(std::move(file.final)), remaining_(file.count) {
}

SnapshotWriter::~SnapshotWriter() {
    ::close(fd_);
    if (!published_) {
        ::unlinkat(directory_fd_, temporary_.c_str(), 0);
    }
}

std::pair<EngineError, std::unique_ptr<SnapshotWriter>>
SnapshotWriter::open(int directory_fd, const std::string& name, std::uint64_t sequence,
                     std::uint64_t count) {
    if (!valid_snapshot_name(name)) {
        return {EngineError::InvalidArgument, nullptr};
    }
    const auto final = filename(name);
    const auto temporary = final + ".tmp";
    struct stat info = {};
    if (::fstatat(directory_fd, final.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0) {
        return {EngineError::AlreadyExists, nullptr};
    }
    if (errno != ENOENT ||
        (::unlinkat(directory_fd, temporary.c_str(), 0) != 0 && errno != ENOENT)) {
        return {EngineError::Io, nullptr};
    }
    const int fd = ::openat(directory_fd, temporary.c_str(),
                            O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return {EngineError::Io, nullptr};
    }
    std::unique_ptr<SnapshotWriter> writer;
    try {
        writer.reset(new SnapshotWriter(PendingFile{directory_fd, fd, temporary, final, count}));
    } catch (...) {
        ::close(fd);
        ::unlinkat(directory_fd, temporary.c_str(), 0);
        throw;
    }
    std::array<std::byte, 32> header{};
    std::copy(kSnapshotMagic.begin(), kSnapshotMagic.end(), header.begin());
    put_u32(header, 4, 1);
    put_u64(header, 8, sequence);
    put_u64(header, 16, count);
    put_u32(header, 24, crc32c({header.data(), 24}));
    if (!write_exact(fd, header)) {
        return {EngineError::Io, nullptr};
    }
    return {EngineError::None, std::move(writer)};
}

EngineError SnapshotWriter::append(KeyValueEngine::Bytes key, KeyValueEngine::Bytes value) {
    if (remaining_ == 0 || key.empty() || key.size() > kMaxKeySize ||
        value.size() > kMaxValueSize) {
        return EngineError::InvalidArgument;
    }
    std::vector<std::byte> encoded(12 + key.size() + value.size());
    put_u32(encoded, 0, static_cast<std::uint32_t>(key.size()));
    put_u32(encoded, 4, static_cast<std::uint32_t>(value.size()));
    std::copy(key.begin(), key.end(), encoded.begin() + 12);
    std::copy(value.begin(), value.end(), encoded.data() + 12 + key.size());
    std::vector<std::byte> checked;
    checked.reserve(encoded.size() - 4);
    checked.insert(checked.end(), encoded.begin(), encoded.begin() + 8);
    checked.insert(checked.end(), encoded.begin() + 12, encoded.end());
    put_u32(encoded, 8, crc32c(checked));
    if (!write_exact(fd_, encoded)) {
        return EngineError::Io;
    }
    --remaining_;
    return EngineError::None;
}

EngineError SnapshotWriter::publish() {
    if (remaining_ != 0) {
        return EngineError::InvalidArgument;
    }
    if (::fdatasync(fd_) != 0) {
        return EngineError::Io;
    }
    if (::linkat(directory_fd_, temporary_.c_str(), directory_fd_, final_.c_str(), 0) != 0) {
        return errno == EEXIST ? EngineError::AlreadyExists : EngineError::Io;
    }
    if (::unlinkat(directory_fd_, temporary_.c_str(), 0) != 0 || ::fsync(directory_fd_) != 0) {
        return EngineError::Io;
    }
    published_ = true;
    return EngineError::None;
}

EngineError read_restore_intent(int directory_fd, std::optional<std::string>& name) {
    name.reset();
    const int fd =
        ::openat(directory_fd, "RESTORE.intent", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (errno == ENOENT) {
            return EngineError::None;
        }
        return errno == ELOOP ? EngineError::UnsafePath : EngineError::Io;
    }
    std::uint64_t size = 0;
    auto error = private_file(fd, size);
    if (error == EngineError::None && size != 80) {
        error = EngineError::Corruption;
    }
    std::array<std::byte, 80> data{};
    if (error == EngineError::None) {
        error = read_exact(fd, data, 0);
    }
    ::close(fd);
    if (error != EngineError::None) {
        return error;
    }
    const auto length = get_u32(data, 8);
    if (!std::equal(kIntentMagic.begin(), kIntentMagic.end(), data.begin()) ||
        get_u32(data, 4) != 1 || length == 0 || length > 64 ||
        get_u32(data, 76) != crc32c({data.data(), 76})) {
        return EngineError::Corruption;
    }
    for (std::size_t i = 12 + length; i < 76; ++i) {
        if (data[i] != std::byte{0}) {
            return EngineError::Corruption;
        }
    }
    std::string parsed;
    for (std::size_t i = 0; i < length; ++i) {
        parsed.push_back(static_cast<char>(std::to_integer<unsigned char>(data[12 + i])));
    }
    if (!valid_snapshot_name(parsed)) {
        return EngineError::Corruption;
    }
    name = std::move(parsed);
    return EngineError::None;
}

EngineError publish_restore_intent(int directory_fd, const std::string& name) {
    if (!valid_snapshot_name(name)) {
        return EngineError::InvalidArgument;
    }
    if (::unlinkat(directory_fd, "RESTORE.intent.tmp", 0) != 0 && errno != ENOENT) {
        return EngineError::Io;
    }
    const int fd = ::openat(directory_fd, "RESTORE.intent.tmp",
                            O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return EngineError::Io;
    }
    std::array<std::byte, 80> data{};
    std::copy(kIntentMagic.begin(), kIntentMagic.end(), data.begin());
    put_u32(data, 4, 1);
    put_u32(data, 8, static_cast<std::uint32_t>(name.size()));
    for (std::size_t i = 0; i < name.size(); ++i) {
        data[12 + i] = std::byte(static_cast<unsigned char>(name[i]));
    }
    put_u32(data, 76, crc32c({data.data(), 76}));
    const bool synced = write_exact(fd, data) && ::fdatasync(fd) == 0;
    ::close(fd);
    if (!synced) {
        ::unlinkat(directory_fd, "RESTORE.intent.tmp", 0);
        return EngineError::Io;
    }
    if (::linkat(directory_fd, "RESTORE.intent.tmp", directory_fd, "RESTORE.intent", 0) != 0) {
        const auto error = errno == EEXIST ? EngineError::Corruption : EngineError::Io;
        ::unlinkat(directory_fd, "RESTORE.intent.tmp", 0);
        return error;
    }
    if (::unlinkat(directory_fd, "RESTORE.intent.tmp", 0) != 0 || ::fsync(directory_fd) != 0) {
        return EngineError::Io;
    }
    return EngineError::None;
}

EngineError clear_restore_intent(int directory_fd) {
    if (::unlinkat(directory_fd, "RESTORE.intent", 0) != 0 || ::fsync(directory_fd) != 0) {
        return EngineError::Io;
    }
    return EngineError::None;
}

} // namespace forgekv
