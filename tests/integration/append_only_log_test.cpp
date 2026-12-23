#include "forgekv/append_only_log.hpp"

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <gtest/gtest.h>

namespace {

using forgekv::AppendOnlyLog;
using forgekv::LogError;
using forgekv::Operation;
using forgekv::Record;

class TempDirectory {
  public:
    TempDirectory() {
        char name[] = "/tmp/forgekv-log-XXXXXX";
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

std::vector<std::byte> bytes(std::initializer_list<unsigned int> values) {
    std::vector<std::byte> result;
    for (unsigned int value : values) {
        result.push_back(std::byte{static_cast<unsigned char>(value)});
    }
    return result;
}

TEST(AppendOnlyLog, PersistsAndReplaysOrderedRecords) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    ASSERT_NE(opened.log, nullptr);
    const Record first{Operation::Put, 1, bytes({'k'}), bytes({0x00, 0xff})};
    const Record second{Operation::Delete, 2, bytes({'k'}), {}};
    EXPECT_EQ(opened.log->append(first), LogError::None);
    EXPECT_EQ(opened.log->append(second), LogError::None);
    EXPECT_EQ(opened.log->last_sequence(), 2);
    opened.log.reset();

    auto reopened = AppendOnlyLog::open(database);
    ASSERT_EQ(reopened.error, LogError::None);
    ASSERT_NE(reopened.log, nullptr);
    EXPECT_EQ(reopened.log->last_sequence(), 2);
    std::vector<Record> records;
    std::vector<std::uint64_t> offsets;
    EXPECT_EQ(reopened.log->scan([&](const Record& record, std::uint64_t offset) {
        records.push_back(record);
        offsets.push_back(offset);
    }),
              LogError::None);
    EXPECT_EQ(records, (std::vector<Record>{first, second}));
    ASSERT_EQ(offsets.size(), 2);
    EXPECT_EQ(offsets[0], 0);
    EXPECT_EQ(offsets[1], forgekv::encode_record(first).bytes.size());
}

TEST(AppendOnlyLog, RequiresExclusiveOwner) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto first = AppendOnlyLog::open(database);
    ASSERT_EQ(first.error, LogError::None);
    EXPECT_EQ(AppendOnlyLog::open(database).error, LogError::LockUnavailable);
    first.log.reset();
    EXPECT_EQ(AppendOnlyLog::open(database).error, LogError::None);
}

TEST(AppendOnlyLog, TruncatesIncompleteTailBeforeNextAppend) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    const Record first{Operation::Put, 1, bytes({'a'}), bytes({'b'})};
    ASSERT_EQ(opened.log->append(first), LogError::None);
    opened.log.reset();
    const auto log_path = database / "storage.log";
    const auto valid_size = std::filesystem::file_size(log_path);
    {
        std::ofstream output(log_path, std::ios::binary | std::ios::app);
        output.write("FKV", 3);
    }
    auto recovered = AppendOnlyLog::open(database);
    ASSERT_EQ(recovered.error, LogError::None);
    ASSERT_NE(recovered.log, nullptr);
    EXPECT_EQ(std::filesystem::file_size(log_path), valid_size);
    EXPECT_EQ(recovered.log->last_sequence(), 1);
    EXPECT_EQ(recovered.log->append({Operation::Put, 2, bytes({'c'}), {}}), LogError::None);
}

TEST(AppendOnlyLog, TruncatesPayloadOnlyAfterValidatingHeader) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    opened.log.reset();
    const auto log_path = database / "storage.log";
    const auto frame =
        forgekv::encode_record({Operation::Put, 1, bytes({'k'}), bytes({'v'})}).bytes;
    {
        std::ofstream output(log_path, std::ios::binary | std::ios::app);
        output.write(reinterpret_cast<const char*>(frame.data()),
                     static_cast<std::streamsize>(forgekv::kRecordHeaderSize + 1));
    }
    auto recovered = AppendOnlyLog::open(database);
    ASSERT_EQ(recovered.error, LogError::None);
    EXPECT_EQ(recovered.log->last_sequence(), 0);
    EXPECT_EQ(std::filesystem::file_size(log_path), 0);
}

TEST(AppendOnlyLog, RejectsCorruptLengthWithoutTruncation) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    ASSERT_EQ(opened.log->append({Operation::Put, 1, bytes({'k'}), bytes({'v'})}), LogError::None);
    opened.log.reset();
    const auto log_path = database / "storage.log";
    const auto original_size = std::filesystem::file_size(log_path);
    const int fd = ::open(log_path.c_str(), O_WRONLY);
    ASSERT_GE(fd, 0);
    const char length = 3;
    ASSERT_EQ(::pwrite(fd, &length, 1, 12), 1);
    ASSERT_EQ(::close(fd), 0);
    EXPECT_EQ(AppendOnlyLog::open(database).error, LogError::Corruption);
    EXPECT_EQ(std::filesystem::file_size(log_path), original_size);
}

TEST(AppendOnlyLog, FailsClosedOnCompleteCorruptRecord) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    ASSERT_EQ(opened.log->append({Operation::Put, 1, bytes({'a'}), bytes({'b'})}), LogError::None);
    opened.log.reset();
    const auto log_path = database / "storage.log";
    const auto original_size = std::filesystem::file_size(log_path);
    const int fd = ::open(log_path.c_str(), O_WRONLY);
    ASSERT_GE(fd, 0);
    const char replacement = 'X';
    ASSERT_EQ(::pwrite(fd, &replacement, 1, static_cast<off_t>(original_size - 1)), 1);
    ASSERT_EQ(::close(fd), 0);
    EXPECT_EQ(AppendOnlyLog::open(database).error, LogError::Corruption);
    EXPECT_EQ(std::filesystem::file_size(log_path), original_size);
}

TEST(AppendOnlyLog, RejectsWrongModeAndInvalidSequence) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    EXPECT_EQ(opened.log->append({Operation::Put, 2, bytes({'a'}), {}}),
              LogError::SequenceMismatch);
    EXPECT_EQ(opened.log->append({Operation::Barrier, 1, {}, {}}), LogError::InvalidRecord);
    opened.log.reset();
    {
        std::ofstream mode(database / "MODE", std::ios::binary | std::ios::trunc);
        mode << "FKV-MODE-1 cluster\n";
    }
    EXPECT_EQ(AppendOnlyLog::open(database).error, LogError::UnsupportedMode);
}

TEST(AppendOnlyLog, RejectsMissingLogForExistingDatabase) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    ASSERT_EQ(opened.log->append({Operation::Put, 1, bytes({'k'}), bytes({'v'})}), LogError::None);
    opened.log.reset();
    ASSERT_TRUE(std::filesystem::remove(database / "storage.log"));
    EXPECT_EQ(AppendOnlyLog::open(database).error, LogError::Corruption);
    EXPECT_FALSE(std::filesystem::exists(database / "storage.log"));
}

TEST(AppendOnlyLog, SerializesConcurrentAppends) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    const Record record{Operation::Put, 1, bytes({'k'}), bytes({'v'})};
    std::atomic<bool> start = false;
    LogError results[2] = {};
    std::thread first([&] {
        while (!start.load()) {
            std::this_thread::yield();
        }
        results[0] = opened.log->append(record);
    });
    std::thread second([&] {
        while (!start.load()) {
            std::this_thread::yield();
        }
        results[1] = opened.log->append(record);
    });
    start.store(true);
    first.join();
    second.join();
    EXPECT_NE(results[0], results[1]);
    EXPECT_EQ(opened.log->last_sequence(), 1);
    opened.log.reset();
    auto reopened = AppendOnlyLog::open(database);
    ASSERT_EQ(reopened.error, LogError::None);
    EXPECT_EQ(reopened.log->last_sequence(), 1);
}

TEST(AppendOnlyLog, RejectsUnsafeDatabasePathsAndFileTypes) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    opened.log.reset();

    const auto alias = temporary.path() / "alias";
    ASSERT_EQ(::symlink(database.c_str(), alias.c_str()), 0);
    EXPECT_EQ(AppendOnlyLog::open(alias).error, LogError::UnsafePath);

    ASSERT_EQ(::chmod(database.c_str(), 0777), 0);
    EXPECT_EQ(AppendOnlyLog::open(database).error, LogError::UnsafePath);
    ASSERT_EQ(::chmod(database.c_str(), 0700), 0);

    const auto log_path = database / "storage.log";
    ASSERT_EQ(::chmod(log_path.c_str(), 0666), 0);
    EXPECT_EQ(AppendOnlyLog::open(database).error, LogError::UnsafePath);
    ASSERT_EQ(::chmod(log_path.c_str(), 0600), 0);

    const auto mode_path = database / "MODE";
    ASSERT_EQ(::chmod(mode_path.c_str(), 0666), 0);
    EXPECT_EQ(AppendOnlyLog::open(database).error, LogError::UnsafePath);
    ASSERT_EQ(::chmod(mode_path.c_str(), 0600), 0);

    ASSERT_TRUE(std::filesystem::remove(mode_path));
    ASSERT_EQ(::mkfifo(mode_path.c_str(), 0600), 0);
    EXPECT_EQ(AppendOnlyLog::open(database).error, LogError::UnsafePath);
    ASSERT_TRUE(std::filesystem::remove(mode_path));
    ASSERT_EQ(AppendOnlyLog::open(database).error, LogError::None);

    ASSERT_TRUE(std::filesystem::remove(log_path));
    ASSERT_EQ(::mkfifo(log_path.c_str(), 0600), 0);
    EXPECT_EQ(AppendOnlyLog::open(database).error, LogError::UnsafePath);
}

TEST(AppendOnlyLog, ReplacesStaleTemporaryModeMarker) {
    TempDirectory temporary;
    const auto database = temporary.path() / "database";
    std::filesystem::create_directory(database);
    ASSERT_EQ(::chmod(database.c_str(), 0700), 0);
    {
        std::ofstream marker(database / "MODE.tmp");
        marker << "partial";
    }
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    EXPECT_FALSE(std::filesystem::exists(database / "MODE.tmp"));
    EXPECT_TRUE(std::filesystem::exists(database / "MODE"));
}

} // namespace
