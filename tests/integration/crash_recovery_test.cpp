#include "forgekv/append_only_log.hpp"
#include "forgekv/key_value_engine.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <vector>

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <gtest/gtest.h>

namespace {

using forgekv::AppendOnlyLog;
using forgekv::EngineError;
using forgekv::KeyValueEngine;
using forgekv::LogError;
using forgekv::Operation;
using forgekv::Record;
using Buffer = std::vector<std::byte>;

class TempDirectory {
  public:
    TempDirectory() {
        char name[] = "/tmp/forgekv-crash-XXXXXX";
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

void expect_child_success(pid_t child) {
    int status = 0;
    ASSERT_EQ(::waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
}

void append_in_child(const std::filesystem::path& log_path, const Buffer& frame,
                     std::size_t count) {
    const pid_t child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        const int fd = ::open(log_path.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC);
        if (fd < 0) {
            ::_exit(10);
        }
        std::size_t written = 0;
        while (written < count) {
            const auto chunk = ::write(fd, frame.data() + written, count - written);
            if (chunk < 0 && errno == EINTR) {
                continue;
            }
            if (chunk <= 0) {
                ::_exit(11);
            }
            written += static_cast<std::size_t>(chunk);
        }
        ::_exit(0);
    }
    expect_child_success(child);
}

void check_interrupted_tail(std::size_t prefix_size) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    const Buffer key{std::byte{'k'}};
    const Buffer original{std::byte{'a'}};
    const Buffer next{std::byte{'b'}, std::byte{'c'}};
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    ASSERT_EQ(opened.engine->put(key, original), EngineError::None);
    opened.engine.reset();

    const auto path = database / "storage.log";
    const auto valid_size = std::filesystem::file_size(path);
    const auto frame = forgekv::encode_record({Operation::Put, 2, key, next}).bytes;
    ASSERT_LT(prefix_size, frame.size());
    append_in_child(path, frame, prefix_size);
    ASSERT_EQ(std::filesystem::file_size(path), valid_size + prefix_size);

    auto recovered = KeyValueEngine::open(database);
    ASSERT_EQ(recovered.error, EngineError::None);
    const auto found = recovered.engine->get(key);
    ASSERT_EQ(found.error, EngineError::None);
    EXPECT_EQ(found.value, original);
    EXPECT_EQ(std::filesystem::file_size(path), valid_size);
    ASSERT_EQ(recovered.engine->put(key, next), EngineError::None);
    recovered.engine.reset();
    auto reopened = KeyValueEngine::open(database);
    ASSERT_EQ(reopened.error, EngineError::None);
    EXPECT_EQ(reopened.engine->get(key).value, next);
}

TEST(CrashRecovery, RemovesInterruptedHeaderBeforeNextWrite) {
    check_interrupted_tail(3);
}

TEST(CrashRecovery, RemovesInterruptedPayloadAfterValidHeader) {
    check_interrupted_tail(forgekv::kRecordHeaderSize + 1);
}

TEST(CrashRecovery, ReplaysSyncedRecordAfterProcessExitWithoutIndexPublication) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    const Buffer key{std::byte{'k'}};
    const Buffer value{std::byte{'v'}};
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    opened.engine.reset();

    const pid_t child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        auto log = AppendOnlyLog::open(database);
        if (log.error != LogError::None ||
            log.log->append({Operation::Put, 1, key, value}) != LogError::None) {
            ::_exit(10);
        }
        ::_exit(0);
    }
    expect_child_success(child);
    auto recovered = KeyValueEngine::open(database);
    ASSERT_EQ(recovered.error, EngineError::None);
    EXPECT_EQ(recovered.engine->get(key).value, value);
}

TEST(CrashRecovery, RetainsCompleteUnacknowledgedFramePresentAfterProcessExit) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    const Buffer key{std::byte{'k'}};
    const Buffer value{std::byte{'v'}};
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    opened.engine.reset();

    const auto frame = forgekv::encode_record({Operation::Put, 1, key, value}).bytes;
    append_in_child(database / "storage.log", frame, frame.size());
    auto recovered = KeyValueEngine::open(database);
    ASSERT_EQ(recovered.error, EngineError::None);
    EXPECT_EQ(recovered.engine->get(key).value, value);
}

TEST(CrashRecovery, RejectsCorruptMiddleFrameWithoutTruncation) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    const Buffer key{std::byte{'k'}};
    const Buffer value{std::byte{'v'}};
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    ASSERT_EQ(opened.engine->put(key, value), EngineError::None);
    ASSERT_EQ(opened.engine->put(key, value), EngineError::None);
    ASSERT_EQ(opened.engine->put(key, value), EngineError::None);
    opened.engine.reset();

    const auto path = database / "storage.log";
    const auto original_size = std::filesystem::file_size(path);
    const auto frame_size = forgekv::encode_record({Operation::Put, 1, key, value}).bytes.size();
    const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    ASSERT_GE(fd, 0);
    const char replacement = 'X';
    ASSERT_EQ(::pwrite(fd, &replacement, 1, static_cast<off_t>(2 * frame_size - 1)), 1);
    ASSERT_EQ(::close(fd), 0);
    const auto failed = KeyValueEngine::open(database);
    EXPECT_EQ(failed.error, EngineError::Corruption);
    EXPECT_EQ(failed.engine, nullptr);
    EXPECT_EQ(std::filesystem::file_size(path), original_size);
}

TEST(CrashRecovery, InvalidHeaderBeforeShortPayloadIsCorruption) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    const Buffer key{std::byte{'k'}};
    const Buffer value{std::byte{'v'}, std::byte{'w'}};
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    ASSERT_EQ(opened.engine->put(key, value), EngineError::None);
    opened.engine.reset();

    auto frame = forgekv::encode_record({Operation::Put, 2, key, value}).bytes;
    frame[28] ^= std::byte{1};
    const auto path = database / "storage.log";
    const auto original_size = std::filesystem::file_size(path);
    append_in_child(path, frame, forgekv::kRecordHeaderSize + 1);
    const auto failed = KeyValueEngine::open(database);
    EXPECT_EQ(failed.error, EngineError::Corruption);
    EXPECT_EQ(failed.engine, nullptr);
    EXPECT_EQ(std::filesystem::file_size(path), original_size + forgekv::kRecordHeaderSize + 1);
}

TEST(CrashRecovery, ValidTailWithSequenceGapIsCorruption) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    const Buffer key{std::byte{'k'}};
    const Buffer value{std::byte{'v'}};
    auto opened = KeyValueEngine::open(database);
    ASSERT_EQ(opened.error, EngineError::None);
    ASSERT_EQ(opened.engine->put(key, value), EngineError::None);
    opened.engine.reset();

    const auto frame = forgekv::encode_record({Operation::Put, 3, key, value}).bytes;
    const auto path = database / "storage.log";
    const auto original_size = std::filesystem::file_size(path);
    append_in_child(path, frame, frame.size());
    const auto failed = KeyValueEngine::open(database);
    EXPECT_EQ(failed.error, EngineError::Corruption);
    EXPECT_EQ(failed.engine, nullptr);
    EXPECT_EQ(std::filesystem::file_size(path), original_size + frame.size());
}

} // namespace
