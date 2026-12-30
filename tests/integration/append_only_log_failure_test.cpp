#include "forgekv/append_only_log.hpp"
#include "forgekv/key_value_engine.hpp"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <new>
#include <stdexcept>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

#include <gtest/gtest.h>

namespace {

enum class InjectedFailure : std::uint8_t {
    None,
    Sync,
    NoSpace,
    PartialWrite,
    InterruptedWrite,
    ShortWrite,
    Truncate,
    ExitBeforeSync
};
constexpr int kExitBeforeSync = 73;
thread_local InjectedFailure injected_failure = InjectedFailure::None;
thread_local int fail_write_on_call = 0;
thread_local int exit_write_on_call = 0;
#ifdef FORGEKV_WRAP_NEW
thread_local std::size_t fail_allocation_size = 0;
#endif

} // namespace

// GNU ld requires these reserved symbol names for its --wrap test hooks.
// NOLINTBEGIN(bugprone-reserved-identifier)
extern "C" ssize_t __real_write(int fd, const void* data, size_t size);
extern "C" int __real_fdatasync(int fd);
extern "C" int __real_ftruncate(int fd, off_t length);

#ifdef FORGEKV_WRAP_NEW
extern "C" void* __real__Znwm(std::size_t size);

extern "C" void* __wrap__Znwm(std::size_t size) {
    if (fail_allocation_size != 0 && size == fail_allocation_size) {
        fail_allocation_size = 0;
        throw std::bad_alloc();
    }
    return __real__Znwm(size);
}
#endif

extern "C" ssize_t __wrap_write(int fd, const void* data, size_t size) {
    if (exit_write_on_call > 0) {
        --exit_write_on_call;
        if (exit_write_on_call == 0) {
            ::_exit(74);
        }
    }
    if (fail_write_on_call > 0) {
        --fail_write_on_call;
        if (fail_write_on_call == 0) {
            errno = ENOSPC;
            return -1;
        }
    }
    if (injected_failure == InjectedFailure::InterruptedWrite) {
        injected_failure = InjectedFailure::None;
        errno = EINTR;
        return -1;
    }
    if (injected_failure == InjectedFailure::ShortWrite) {
        injected_failure = InjectedFailure::None;
        return __real_write(fd, data, std::min(size, std::size_t{3}));
    }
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
    if (injected_failure == InjectedFailure::ExitBeforeSync) {
        ::_exit(kExitBeforeSync);
    }
    if (injected_failure == InjectedFailure::Sync) {
        injected_failure = InjectedFailure::None;
        errno = EIO;
        return -1;
    }
    return __real_fdatasync(fd);
}

extern "C" int __wrap_ftruncate(int fd, off_t length) {
    if (injected_failure == InjectedFailure::Truncate) {
        injected_failure = InjectedFailure::None;
        errno = EIO;
        return -1;
    }
    return __real_ftruncate(fd, length);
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
    forgekv::RecordLocation location{};
    ASSERT_EQ(opened.log->append(first, &location), forgekv::LogError::None);

    injected_failure = failure;
    EXPECT_EQ(opened.log->append(second, &location), forgekv::LogError::Io);
    injected_failure = InjectedFailure::None;
    EXPECT_EQ(opened.log->last_sequence(), 1);
    EXPECT_EQ(location.sequence, 1);
    EXPECT_EQ(opened.log->read_put(location, first.key).error, forgekv::LogError::Io);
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

void check_retried_write(InjectedFailure failure) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = forgekv::AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, forgekv::LogError::None);
    const forgekv::Record record{forgekv::Operation::Put, 1, {std::byte{'k'}}, {std::byte{'v'}}};
    injected_failure = failure;
    const auto result = opened.log->append(record);
    const bool injected = injected_failure == InjectedFailure::None;
    injected_failure = InjectedFailure::None;
    ASSERT_TRUE(injected);
    ASSERT_EQ(result, forgekv::LogError::None);
    opened.log.reset();
    auto recovered = forgekv::AppendOnlyLog::open(database);
    ASSERT_EQ(recovered.error, forgekv::LogError::None);
    EXPECT_EQ(recovered.log->last_sequence(), 1);
    std::vector<forgekv::Record> records;
    ASSERT_EQ(recovered.log->scan(
                  [&](const forgekv::Record& found, std::uint64_t) { records.push_back(found); }),
              forgekv::LogError::None);
    EXPECT_EQ(records, (std::vector<forgekv::Record>{record}));
}

TEST(AppendOnlyLogFailure, RetriesInterruptedWrite) {
    check_retried_write(InjectedFailure::InterruptedWrite);
}

TEST(AppendOnlyLogFailure, CompletesShortWrite) {
    check_retried_write(InjectedFailure::ShortWrite);
}

void expect_failed_recovery(const std::filesystem::path& database, InjectedFailure failure) {
    injected_failure = failure;
    const auto failed = forgekv::KeyValueEngine::open(database);
    const bool injected = injected_failure == InjectedFailure::None;
    injected_failure = InjectedFailure::None;
    EXPECT_TRUE(injected);
    EXPECT_EQ(failed.error, forgekv::EngineError::Io);
    EXPECT_EQ(failed.engine, nullptr);
}

void check_failed_tail_recovery(InjectedFailure failure) {
    using forgekv::EngineError;
    using forgekv::KeyValueEngine;
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    const std::vector<std::byte> key{std::byte{'k'}};
    const std::vector<std::byte> value{std::byte{'v'}};
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    ASSERT_EQ(opened.engine->put(key, value), EngineError::None);
    opened.engine.reset();
    const auto path = database / "storage.log";
    const auto valid_size = std::filesystem::file_size(path);
    {
        std::ofstream tail(path, std::ios::binary | std::ios::app);
        ASSERT_TRUE(tail.write("FKV", 3));
    }

    // A failed sync leaves a complete-looking log. Reopening must still retry the sync.
    const auto expected_size = failure == InjectedFailure::Truncate ? valid_size + 3 : valid_size;
    for (int attempt = 0; attempt < 2; ++attempt) {
        SCOPED_TRACE(attempt);
        expect_failed_recovery(database, failure);
        ASSERT_EQ(std::filesystem::file_size(path), expected_size);
    }

    auto recovered = KeyValueEngine::open(database);
    ASSERT_EQ(recovered.error, EngineError::None);
    EXPECT_EQ(std::filesystem::file_size(path), valid_size);
    const auto found = recovered.engine->get(key);
    ASSERT_EQ(found.error, EngineError::None);
    EXPECT_EQ(found.value, value);
    EXPECT_EQ(recovered.engine->put(key, {}), EngineError::None);
}

TEST(KeyValueFailure, FailedTailTruncationBlocksOpenUntilRecoverySucceeds) {
    check_failed_tail_recovery(InjectedFailure::Truncate);
}

TEST(KeyValueFailure, FailedTailSyncBlocksOpenUntilRecoverySucceeds) {
    check_failed_tail_recovery(InjectedFailure::Sync);
}

TEST(KeyValueFailure, InterruptedRestoreResumesBeforeOpenReturns) {
    using forgekv::EngineError;
    using forgekv::KeyValueEngine;
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    const std::vector<std::byte> a{std::byte{'a'}};
    const std::vector<std::byte> b{std::byte{'b'}};
    const std::vector<std::byte> old_value{std::byte{'1'}};
    const std::vector<std::byte> new_value{std::byte{'2'}};
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    ASSERT_EQ(opened.engine->put(a, old_value), EngineError::None);
    ASSERT_EQ(opened.engine->put(b, old_value), EngineError::None);
    ASSERT_EQ(opened.engine->create_snapshot("old"), EngineError::None);
    ASSERT_EQ(opened.engine->put(a, new_value), EngineError::None);
    ASSERT_EQ(opened.engine->put(b, new_value), EngineError::None);

    fail_write_on_call = 3;
    EXPECT_EQ(opened.engine->restore_snapshot("old"), EngineError::Io);
    EXPECT_EQ(fail_write_on_call, 0);
    EXPECT_EQ(opened.engine->get(a).error, EngineError::Io);
    EXPECT_EQ(opened.engine->put(b, new_value), EngineError::Io);
    opened.engine.reset();

    auto recovered = KeyValueEngine::open(database);
    ASSERT_EQ(recovered.error, EngineError::None);
    ASSERT_NE(recovered.engine, nullptr);
    EXPECT_EQ(recovered.engine->get(a).value, old_value);
    EXPECT_EQ(recovered.engine->get(b).value, old_value);
    EXPECT_FALSE(std::filesystem::exists(database / "RESTORE.intent"));
    EXPECT_EQ(recovered.engine->put(a, new_value), EngineError::None);
    recovered.engine.reset();
    auto reopened = KeyValueEngine::open(database);
    ASSERT_EQ(reopened.error, EngineError::None);
    EXPECT_EQ(reopened.engine->get(a).value, new_value);
}

TEST(KeyValueFailure, ProcessExitDuringRestoreResumesOnNextOpen) {
    using forgekv::EngineError;
    using forgekv::KeyValueEngine;
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    const std::vector<std::byte> a{std::byte{'a'}};
    const std::vector<std::byte> b{std::byte{'b'}};
    const std::vector<std::byte> old_value{std::byte{'1'}};
    const std::vector<std::byte> new_value{std::byte{'2'}};
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    ASSERT_EQ(opened.engine->put(a, old_value), EngineError::None);
    ASSERT_EQ(opened.engine->put(b, old_value), EngineError::None);
    ASSERT_EQ(opened.engine->create_snapshot("old"), EngineError::None);
    ASSERT_EQ(opened.engine->put(a, new_value), EngineError::None);
    ASSERT_EQ(opened.engine->put(b, new_value), EngineError::None);
    opened.engine.reset();

    const auto child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        auto restoring = KeyValueEngine::open(database);
        if (restoring.error != EngineError::None) {
            ::_exit(75);
        }
        exit_write_on_call = 3;
        (void)restoring.engine->restore_snapshot("old");
        ::_exit(76);
    }
    int status = 0;
    ASSERT_EQ(::waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    ASSERT_EQ(WEXITSTATUS(status), 74);
    auto recovered = KeyValueEngine::open(database);
    ASSERT_EQ(recovered.error, EngineError::None);
    ASSERT_NE(recovered.engine, nullptr);
    EXPECT_EQ(recovered.engine->get(a).value, old_value);
    EXPECT_EQ(recovered.engine->get(b).value, old_value);
    EXPECT_FALSE(std::filesystem::exists(database / "RESTORE.intent"));
}

TEST(KeyValueFailure, ReopenAfterExitBetweenTruncateAndSyncRequiresSync) {
    using forgekv::EngineError;
    using forgekv::KeyValueEngine;
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    const auto path = database / "storage.log";
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    opened.engine.reset();
    {
        std::ofstream tail(path, std::ios::binary | std::ios::app);
        ASSERT_TRUE(tail.write("FKV", 3));
    }
    ASSERT_EQ(std::filesystem::file_size(path), 3U);

    const pid_t child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        injected_failure = InjectedFailure::ExitBeforeSync;
        static_cast<void>(KeyValueEngine::open(database));
        ::_exit(1);
    }
    int status = 0;
    ASSERT_EQ(::waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    ASSERT_EQ(WEXITSTATUS(status), kExitBeforeSync);
    ASSERT_EQ(std::filesystem::file_size(path), 0U);

    expect_failed_recovery(database, InjectedFailure::Sync);
    auto recovered = KeyValueEngine::open(database);
    ASSERT_EQ(recovered.error, EngineError::None);
    const std::vector<std::byte> key{std::byte{'k'}};
    ASSERT_EQ(recovered.engine->put(key, {}), EngineError::None);
    recovered.engine.reset();
    auto reopened = KeyValueEngine::open(database);
    ASSERT_EQ(reopened.error, EngineError::None);
    EXPECT_EQ(reopened.engine->get(key).error, EngineError::None);
}

void check_failed_put(InjectedFailure failure, bool complete_frame) {
    using forgekv::EngineError;
    using forgekv::KeyValueEngine;
    const std::vector<std::byte> key{std::byte{'k'}};
    const std::vector<std::byte> first{std::byte{1}};
    const std::vector<std::byte> second{std::byte{2}};
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    ASSERT_EQ(opened.engine->put(key, first), EngineError::None);

    injected_failure = failure;
    const auto error = opened.engine->put(key, second);
    injected_failure = InjectedFailure::None;
    ASSERT_EQ(error, EngineError::Io);
    const auto found = opened.engine->get(key);
    EXPECT_EQ(found.error, EngineError::Io);
    EXPECT_TRUE(found.value.empty());
    EXPECT_EQ(opened.engine->get(second).error, EngineError::Io);
    EXPECT_EQ(opened.engine->put(key, first), EngineError::Io);

    opened.engine.reset();
    auto recovered = KeyValueEngine::open(database);
    ASSERT_EQ(recovered.error, EngineError::None);
    const auto value = recovered.engine->get(key);
    ASSERT_EQ(value.error, EngineError::None);
    EXPECT_EQ(value.value, complete_frame ? second : first);
    EXPECT_EQ(recovered.engine->put(key, {}), EngineError::None);
}

TEST(KeyValueFailure, RejectsNewKeyWhenDiskIsFull) {
    using forgekv::EngineError;
    using forgekv::KeyValueEngine;
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    const std::vector<std::byte> key{std::byte{'k'}};
    injected_failure = InjectedFailure::NoSpace;
    const auto error = opened.engine->put(key, {});
    injected_failure = InjectedFailure::None;
    EXPECT_EQ(error, EngineError::Io);
    EXPECT_EQ(opened.engine->get(key).error, EngineError::Io);
    opened.engine.reset();
    auto recovered = KeyValueEngine::open(database);
    ASSERT_EQ(recovered.error, EngineError::None);
    EXPECT_EQ(recovered.engine->get(key).error, EngineError::NotFound);
    EXPECT_EQ(recovered.engine->put(key, {}), EngineError::None);
}

TEST(KeyValueFailure, FailedSyncRequiresRecoveryBeforeReading) {
    check_failed_put(InjectedFailure::Sync, true);
}

TEST(KeyValueFailure, PartialOverwriteRecoversPreviousValue) {
    check_failed_put(InjectedFailure::PartialWrite, false);
}

TEST(KeyValueFailure, DiskFullRecoversPreviousValue) {
    check_failed_put(InjectedFailure::NoSpace, false);
}

#ifdef FORGEKV_WRAP_NEW
TEST(KeyValueFailure, FailedFrameAllocationPreservesLiveIndex) {
    using forgekv::EngineError;
    using forgekv::KeyValueEngine;
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    const std::vector<std::byte> live{std::byte{'a'}};
    const std::vector<std::byte> missing{std::byte{'b'}};
    const std::vector<std::byte> old_value{std::byte{42}};
    const std::vector<std::byte> value(2048, std::byte{1});
    ASSERT_EQ(opened.engine->put(live, old_value), EngineError::None);

    const auto fail_put = [&](const std::vector<std::byte>& key) {
        const auto before = std::filesystem::file_size(database / "storage.log");
        // Fail the encoded frame allocation after the index reservation.
        fail_allocation_size = forgekv::kRecordHeaderSize + key.size() + value.size();
        EXPECT_THROW(static_cast<void>(opened.engine->put(key, value)), std::bad_alloc);
        fail_allocation_size = 0;
        EXPECT_EQ(std::filesystem::file_size(database / "storage.log"), before);
    };

    fail_put(live);
    EXPECT_EQ(opened.engine->get(live).value, old_value);
    fail_put(missing);
    const auto removed = opened.engine->delete_key(missing);
    EXPECT_EQ(removed.error, EngineError::None);
    EXPECT_FALSE(removed.existed);
    fail_put(missing);
    EXPECT_EQ(opened.engine->get(missing).error, EngineError::NotFound);
    EXPECT_EQ(opened.engine->get(live).value, old_value);
    EXPECT_EQ(opened.engine->put(missing, value), EngineError::None);
}
#endif

void check_failed_delete(InjectedFailure failure, bool complete_frame) {
    using forgekv::EngineError;
    using forgekv::KeyValueEngine;
    const std::vector<std::byte> key{std::byte{'k'}};
    const std::vector<std::byte> value{std::byte{'v'}};
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    ASSERT_EQ(opened.engine->put(key, value), EngineError::None);

    injected_failure = failure;
    const auto removed = opened.engine->delete_key(key);
    injected_failure = InjectedFailure::None;
    EXPECT_EQ(removed.error, EngineError::Io);
    EXPECT_FALSE(removed.existed);
    EXPECT_EQ(opened.engine->get(key).error, EngineError::Io);
    EXPECT_EQ(opened.engine->delete_key(key).error, EngineError::Io);
    EXPECT_EQ(opened.engine->put(key, value), EngineError::Io);

    opened.engine.reset();
    auto recovered = KeyValueEngine::open(database);
    ASSERT_EQ(recovered.error, EngineError::None);
    const auto found = recovered.engine->get(key);
    if (complete_frame) {
        EXPECT_EQ(found.error, EngineError::NotFound);
    } else {
        EXPECT_EQ(found.error, EngineError::None);
        EXPECT_EQ(found.value, value);
    }
    const auto next = recovered.engine->delete_key(key);
    EXPECT_EQ(next.error, EngineError::None);
    EXPECT_EQ(next.existed, !complete_frame);
}

TEST(KeyValueFailure, FailedDeleteSyncCanRecoverCompleteTombstone) {
    check_failed_delete(InjectedFailure::Sync, true);
}

TEST(KeyValueFailure, PartialDeleteRecoversPreviousValue) {
    check_failed_delete(InjectedFailure::PartialWrite, false);
}

TEST(KeyValueFailure, DiskFullDeleteRecoversPreviousValue) {
    check_failed_delete(InjectedFailure::NoSpace, false);
}

TEST(KeyValueFailure, FailedMissingKeyDeleteRequiresRecovery) {
    using forgekv::EngineError;
    using forgekv::KeyValueEngine;
    const std::vector<std::byte> key{std::byte{'k'}};
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    injected_failure = InjectedFailure::NoSpace;
    const auto removed = opened.engine->delete_key(key);
    injected_failure = InjectedFailure::None;
    EXPECT_EQ(removed.error, EngineError::Io);
    EXPECT_FALSE(removed.existed);
    EXPECT_EQ(opened.engine->get(key).error, EngineError::Io);
    opened.engine.reset();
    auto recovered = KeyValueEngine::open(database);
    ASSERT_EQ(recovered.error, EngineError::None);
    EXPECT_EQ(recovered.engine->get(key).error, EngineError::NotFound);
    const auto next = recovered.engine->delete_key(key);
    EXPECT_EQ(next.error, EngineError::None);
    EXPECT_FALSE(next.existed);
}

} // namespace
