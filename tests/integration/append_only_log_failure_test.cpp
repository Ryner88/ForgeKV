#include "forgekv/append_only_log.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

namespace {

enum class InjectedFailure : std::uint8_t { None, Sync, NoSpace, PartialWrite };
thread_local InjectedFailure injected_failure = InjectedFailure::None;

} // namespace

// GNU ld requires these reserved symbol names for its --wrap test hooks.
// NOLINTBEGIN(bugprone-reserved-identifier)
extern "C" ssize_t __real_write(int fd, const void* data, size_t size);
extern "C" int __real_fdatasync(int fd);

extern "C" ssize_t __wrap_write(int fd, const void* data, size_t size) {
    if (injected_failure == InjectedFailure::NoSpace) {
        injected_failure = InjectedFailure::None;
        errno = ENOSPC;
        return -1;
    }
    if (injected_failure == InjectedFailure::PartialWrite) {
        injected_failure = InjectedFailure::NoSpace;
        return __real_write(fd, data, 3);
    }
    return __real_write(fd, data, size);
}

extern "C" int __wrap_fdatasync(int fd) {
    if (injected_failure == InjectedFailure::Sync) {
        injected_failure = InjectedFailure::None;
        errno = EIO;
        return -1;
    }
    return __real_fdatasync(fd);
}
// NOLINTEND(bugprone-reserved-identifier)

namespace {

class TempDirectory {
  public:
    TempDirectory() {
        char name[] = "/tmp/forgekv-failure-XXXXXX";
        const char* created = ::mkdtemp(name);
        if (created == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        path_ = created;
    }
    ~TempDirectory() {
        std::filesystem::remove_all(path_);
    }
    const std::filesystem::path& path() const {
        return path_;
    }

  private:
    std::filesystem::path path_;
};

void check_failed_append(InjectedFailure failure, std::uint64_t expected_recovered_sequence) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = forgekv::AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, forgekv::LogError::None);
    const forgekv::Record first{forgekv::Operation::Put, 1, {std::byte{'a'}}, {std::byte{'1'}}};
    const forgekv::Record second{forgekv::Operation::Put, 2, {std::byte{'b'}}, {std::byte{'2'}}};
    ASSERT_EQ(opened.log->append(first), forgekv::LogError::None);

    injected_failure = failure;
    EXPECT_EQ(opened.log->append(second), forgekv::LogError::Io);
    injected_failure = InjectedFailure::None;
    EXPECT_EQ(opened.log->last_sequence(), 1);
    std::vector<forgekv::Record> visible;
    EXPECT_EQ(opened.log->scan(
                  [&](const forgekv::Record& record, std::uint64_t) { visible.push_back(record); }),
              forgekv::LogError::Io);
    EXPECT_TRUE(visible.empty());
    EXPECT_EQ(opened.log->append(second), forgekv::LogError::Io);

    opened.log.reset();
    auto recovered = forgekv::AppendOnlyLog::open(database);
    ASSERT_EQ(recovered.error, forgekv::LogError::None);
    ASSERT_NE(recovered.log, nullptr);
    EXPECT_EQ(recovered.log->last_sequence(), expected_recovered_sequence);
    visible.clear();
    EXPECT_EQ(recovered.log->scan(
                  [&](const forgekv::Record& record, std::uint64_t) { visible.push_back(record); }),
              forgekv::LogError::None);
    if (expected_recovered_sequence == 2) {
        EXPECT_EQ(visible, (std::vector<forgekv::Record>{first, second}));
    } else {
        EXPECT_EQ(visible, (std::vector<forgekv::Record>{first}));
    }
}

TEST(AppendOnlyLogFailure, SyncFailureHidesUnconfirmedRecordUntilRecovery) {
    check_failed_append(InjectedFailure::Sync, 2);
}

TEST(AppendOnlyLogFailure, PartialWriteHidesIncompleteTailUntilRecovery) {
    check_failed_append(InjectedFailure::PartialWrite, 1);
}

TEST(AppendOnlyLogFailure, NoSpaceHidesFailedWriteUntilRecovery) {
    check_failed_append(InjectedFailure::NoSpace, 1);
}

} // namespace
