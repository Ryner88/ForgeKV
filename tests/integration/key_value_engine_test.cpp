#include "forgekv/key_value_engine.hpp"

#include <array>
#include <atomic>
#include <barrier>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace {

using forgekv::AppendOnlyLog;
using forgekv::EngineError;
using forgekv::KeyValueEngine;
using forgekv::LogError;
using forgekv::Operation;
using Buffer = std::vector<std::byte>;

class KeyValueTest : public testing::Test {
  protected:
    void SetUp() override {
        char name[] = "/tmp/forgekv-engine-XXXXXX";
        ASSERT_NE(::mkdtemp(name), nullptr);
        directory = name;
        database = directory / "database";
        reopen();
    }

    void TearDown() override {
        engine.reset();
        if (!directory.empty()) {
            std::filesystem::remove_all(directory);
        }
    }

    void reopen() {
        engine.reset();
        auto opened = KeyValueEngine::open(database);
        ASSERT_EQ(opened.error, EngineError::None);
        ASSERT_NE(opened.engine, nullptr);
        engine = std::move(opened.engine);
    }

    void expect_value(KeyValueEngine::Bytes name, const Buffer& expected) {
        const auto found = engine->get(name);
        ASSERT_EQ(found.error, EngineError::None);
        EXPECT_EQ(found.value, expected);
    }

    std::filesystem::path directory;
    std::filesystem::path database;
    std::unique_ptr<KeyValueEngine> engine;
    const Buffer key{std::byte{'k'}};
    const Buffer first{std::byte{0}, std::byte{0xff}};
    const Buffer second{std::byte{'v'}};
};

TEST_F(KeyValueTest, DistinguishesEmptyValuesMissingKeysAndBinaryPrefixes) {
    const Buffer binary{std::byte{'k'}, std::byte{0}, std::byte{0xff}};
    EXPECT_EQ(engine->get(binary).error, EngineError::NotFound);
    ASSERT_EQ(engine->put(binary, {}), EngineError::None);
    EXPECT_EQ(engine->get(key).error, EngineError::NotFound);
    ASSERT_EQ(engine->put(key, first), EngineError::None);
    expect_value(binary, {});
    expect_value(key, first);
    ASSERT_NO_FATAL_FAILURE(reopen());
    expect_value(binary, {});
    expect_value(key, first);
}

TEST_F(KeyValueTest, OverwritesByAppendingAndRebuildsLatestLocations) {
    const Buffer other{std::byte{'z'}};
    ASSERT_EQ(engine->put(key, first), EngineError::None);
    ASSERT_EQ(engine->put(other, first), EngineError::None);
    ASSERT_EQ(engine->put(key, second), EngineError::None);
    expect_value(key, second);
    ASSERT_NO_FATAL_FAILURE(reopen());
    expect_value(key, second);
    expect_value(other, first);
    engine.reset();
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    std::vector<Buffer> history;
    ASSERT_EQ(opened.log->scan([&](const forgekv::Record& record, std::uint64_t) {
        history.push_back(record.value);
    }),
              LogError::None);
    EXPECT_EQ(history, (std::vector<Buffer>{first, first, second}));
}

TEST_F(KeyValueTest, ReplayedTombstoneHidesEarlierValueUntilNewPut) {
    ASSERT_EQ(engine->put(key, first), EngineError::None);
    engine.reset();
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    ASSERT_EQ(opened.log->append({Operation::Delete, 2, key, {}}), LogError::None);
    opened.log.reset();

    ASSERT_NO_FATAL_FAILURE(reopen());
    EXPECT_EQ(engine->get(key).error, EngineError::NotFound);
    ASSERT_EQ(engine->put(key, second), EngineError::None);
    ASSERT_NO_FATAL_FAILURE(reopen());
    expect_value(key, second);
}

TEST_F(KeyValueTest, DeletePersistsTombstonesAndReportsPriorValue) {
    const Buffer binary{std::byte{'k'}, std::byte{0}, std::byte{0xff}};
    ASSERT_EQ(engine->put(binary, {}), EngineError::None);
    const auto removed = engine->delete_key(binary);
    EXPECT_EQ(removed.error, EngineError::None);
    EXPECT_TRUE(removed.existed);
    EXPECT_EQ(engine->get(binary).error, EngineError::NotFound);
    ASSERT_NO_FATAL_FAILURE(reopen());
    EXPECT_EQ(engine->get(binary).error, EngineError::NotFound);

    const auto repeated = engine->delete_key(binary);
    EXPECT_EQ(repeated.error, EngineError::None);
    EXPECT_FALSE(repeated.existed);
    ASSERT_EQ(engine->put(binary, second), EngineError::None);
    expect_value(binary, second);
    ASSERT_NO_FATAL_FAILURE(reopen());
    expect_value(binary, second);

    engine.reset();
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    std::vector<Operation> operations;
    ASSERT_EQ(opened.log->scan([&](const forgekv::Record& record, std::uint64_t) {
        operations.push_back(record.operation);
        if (record.operation == Operation::Delete) {
            EXPECT_TRUE(record.value.empty());
        }
    }),
              LogError::None);
    EXPECT_EQ(operations, (std::vector<Operation>{Operation::Put, Operation::Delete,
                                                  Operation::Delete, Operation::Put}));
    EXPECT_EQ(opened.log->last_sequence(), 4);
}

TEST_F(KeyValueTest, DeleteMissingKeyStillAppendsDurableTombstone) {
    const auto path = database / "storage.log";
    const auto before = std::filesystem::file_size(path);
    const auto removed = engine->delete_key(key);
    EXPECT_EQ(removed.error, EngineError::None);
    EXPECT_FALSE(removed.existed);
    EXPECT_GT(std::filesystem::file_size(path), before);
    engine.reset();
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    std::vector<forgekv::Record> records;
    ASSERT_EQ(opened.log->scan(
                  [&](const forgekv::Record& record, std::uint64_t) { records.push_back(record); }),
              LogError::None);
    ASSERT_EQ(records.size(), 1);
    EXPECT_EQ(records.front().operation, Operation::Delete);
    EXPECT_EQ(records.front().key, key);
    EXPECT_TRUE(records.front().value.empty());
    opened.log.reset();
    ASSERT_NO_FATAL_FAILURE(reopen());
    EXPECT_EQ(engine->get(key).error, EngineError::NotFound);
    ASSERT_EQ(engine->put(key, first), EngineError::None);
    EXPECT_TRUE(engine->delete_key(key).existed);
    ASSERT_NO_FATAL_FAILURE(reopen());
    EXPECT_EQ(engine->get(key).error, EngineError::NotFound);
}

TEST_F(KeyValueTest, CorruptTombstoneCannotResurrectPreviousValue) {
    ASSERT_EQ(engine->put(key, first), EngineError::None);
    const auto removed = engine->delete_key(key);
    ASSERT_EQ(removed.error, EngineError::None);
    engine.reset();
    const auto path = database / "storage.log";
    const auto size = std::filesystem::file_size(path);
    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(file.seekp(-1, std::ios::end));
        ASSERT_TRUE(file.put('X'));
    }
    const auto opened = KeyValueEngine::open(database);
    EXPECT_EQ(opened.error, EngineError::Corruption);
    EXPECT_EQ(opened.engine, nullptr);
    EXPECT_EQ(std::filesystem::file_size(path), size);
}

TEST_F(KeyValueTest, InvalidArgumentsLeaveTheLogAndIndexIntact) {
    ASSERT_EQ(engine->put(key, first), EngineError::None);
    const auto path = database / "storage.log";
    const auto before = std::filesystem::file_size(path);
    const Buffer large_key(forgekv::kMaxKeySize + 1);
    const Buffer large_value(forgekv::kMaxValueSize + 1);
    EXPECT_EQ(engine->put({}, first), EngineError::InvalidArgument);
    EXPECT_EQ(engine->get({}).error, EngineError::InvalidArgument);
    EXPECT_EQ(engine->put(large_key, first), EngineError::InvalidArgument);
    EXPECT_EQ(engine->get(large_key).error, EngineError::InvalidArgument);
    EXPECT_EQ(engine->put(key, large_value), EngineError::InvalidArgument);
    EXPECT_EQ(engine->delete_key({}).error, EngineError::InvalidArgument);
    EXPECT_EQ(engine->delete_key(large_key).error, EngineError::InvalidArgument);
    EXPECT_EQ(std::filesystem::file_size(path), before);
    expect_value(key, first);
    EXPECT_EQ(engine->put(key, second), EngineError::None);
}

TEST_F(KeyValueTest, ConcurrentDeleteAndPutExposeCompleteStates) {
    ASSERT_EQ(engine->put(key, first), EngineError::None);
    std::atomic<bool> ok = true;
    std::barrier start(3);
    constexpr int operations = 32;
    std::thread writer([&] {
        start.arrive_and_wait();
        for (int i = 0; i < operations; ++i) {
            const auto removed = engine->delete_key(key);
            if (removed.error != EngineError::None || !removed.existed ||
                engine->put(key, second) != EngineError::None) {
                ok.store(false);
            }
        }
    });
    std::thread reader([&] {
        start.arrive_and_wait();
        for (int i = 0; i < operations * 8; ++i) {
            const auto found = engine->get(key);
            if (found.error != EngineError::NotFound &&
                (found.error != EngineError::None ||
                 (found.value != first && found.value != second))) {
                ok.store(false);
            }
        }
    });
    start.arrive_and_wait();
    writer.join();
    reader.join();
    ASSERT_TRUE(ok.load());
    expect_value(key, second);
    ASSERT_NO_FATAL_FAILURE(reopen());
    expect_value(key, second);
}

TEST_F(KeyValueTest, ResumesAtLastCompleteFrameAfterTailRecovery) {
    ASSERT_EQ(engine->put(key, first), EngineError::None);
    engine.reset();
    {
        std::ofstream tail(database / "storage.log", std::ios::binary | std::ios::app);
        ASSERT_TRUE(tail.write("FKV", 3));
    }
    ASSERT_NO_FATAL_FAILURE(reopen());
    expect_value(key, first);
    ASSERT_EQ(engine->put(key, second), EngineError::None);
    expect_value(key, second);
    ASSERT_NO_FATAL_FAILURE(reopen());
    expect_value(key, second);
}

TEST_F(KeyValueTest, GetRejectsChangedPayloadAndOpenDiscardsPartialIndex) {
    ASSERT_EQ(engine->put(key, first), EngineError::None);
    ASSERT_EQ(engine->put(key, second), EngineError::None);
    {
        std::fstream file(database / "storage.log",
                          std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(file.seekp(-1, std::ios::end));
        ASSERT_TRUE(file.put('X'));
    }
    const auto result = engine->get(key);
    EXPECT_EQ(result.error, EngineError::Corruption);
    EXPECT_TRUE(result.value.empty());
    EXPECT_EQ(engine->get(key).error, EngineError::Io);
    EXPECT_EQ(engine->put(key, first), EngineError::Io);
    engine.reset();
    const auto opened = KeyValueEngine::open(database);
    EXPECT_EQ(opened.error, EngineError::Corruption);
    EXPECT_EQ(opened.engine, nullptr);
}

TEST_F(KeyValueTest, ConcurrentCorruptReadsRequireRecoveryBeforeWrites) {
    ASSERT_EQ(engine->put(key, first), EngineError::None);
    const auto path = database / "storage.log";
    const auto size = std::filesystem::file_size(path);
    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(file.seekp(-1, std::ios::end));
        ASSERT_TRUE(file.put('X'));
    }

    std::barrier start(3);
    std::array<EngineError, 2> errors{};
    auto reader = [&](std::size_t index) {
        start.arrive_and_wait();
        errors[index] = engine->get(key).error;
    };
    std::thread left(reader, 0);
    std::thread right(reader, 1);
    start.arrive_and_wait();
    left.join();
    right.join();
    for (const auto error : errors) {
        EXPECT_TRUE(error == EngineError::Corruption || error == EngineError::Io);
    }
    EXPECT_EQ(engine->put(key, second), EngineError::Io);
    EXPECT_EQ(std::filesystem::file_size(path), size);
}

TEST_F(KeyValueTest, FailedReplayDoesNotExposeEarlierRecords) {
    const Buffer other{std::byte{'z'}};
    ASSERT_EQ(engine->put(key, first), EngineError::None);
    ASSERT_EQ(engine->put(other, second), EngineError::None);
    engine.reset();
    const auto path = database / "storage.log";
    const auto size = std::filesystem::file_size(path);
    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(file.seekp(-1, std::ios::end));
        ASSERT_TRUE(file.put('X'));
    }
    auto failed = KeyValueEngine::open(database);
    EXPECT_EQ(failed.error, EngineError::Corruption);
    EXPECT_EQ(failed.engine, nullptr);
    EXPECT_EQ(std::filesystem::file_size(path), size);
    {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(file.seekp(-1, std::ios::end));
        ASSERT_TRUE(file.put('v'));
    }
    ASSERT_NO_FATAL_FAILURE(reopen());
    expect_value(key, first);
    expect_value(other, second);
}

TEST_F(KeyValueTest, RejectsValidFrameForDifferentKeyAndStaleSequence) {
    engine.reset();
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    forgekv::RecordLocation location{};
    ASSERT_EQ(opened.log->append({Operation::Put, 1, key, first}, &location), LogError::None);
    ASSERT_EQ(opened.log->append({Operation::Put, 2, key, second}, &location), LogError::None);
    EXPECT_EQ(location.offset, forgekv::kRecordHeaderSize + key.size() + first.size());
    EXPECT_EQ(location.sequence, 2);
    EXPECT_EQ(location.value_size, second.size());
    EXPECT_EQ(opened.log->read_put(location, second).error, LogError::Corruption);
    location.sequence = 1;
    EXPECT_EQ(opened.log->read_put(location, key).error, LogError::Corruption);
}

TEST_F(KeyValueTest, PreservesOwnershipAndModeErrors) {
    EXPECT_EQ(KeyValueEngine::open(database).error, EngineError::LockUnavailable);
    engine.reset();
    {
        std::ofstream marker(database / "MODE");
        marker << "FKV-MODE-1 cluster\n";
        ASSERT_TRUE(marker);
    }
    EXPECT_EQ(KeyValueEngine::open(database).error, EngineError::UnsupportedMode);
}

TEST_F(KeyValueTest, ConcurrentReadsObserveWholeWritesThatReplayInOrder) {
    const Buffer a(127, std::byte{0x11});
    const Buffer b(1024, std::byte{0x22});
    ASSERT_EQ(engine->put(key, a), EngineError::None);
    std::atomic<bool> ok = true;
    std::barrier start(3);
    constexpr int writes = 16;
    auto writer = [&](const Buffer& value) {
        start.arrive_and_wait();
        for (int i = 0; i < writes; ++i) {
            if (engine->put(key, value) != EngineError::None) {
                ok.store(false);
            }
        }
    };
    std::thread left(writer, std::cref(a));
    std::thread right(writer, std::cref(b));
    start.arrive_and_wait();
    for (int i = 0; i < 128; ++i) {
        const auto result = engine->get(key);
        if (result.error != EngineError::None || (result.value != a && result.value != b)) {
            ok.store(false);
        }
    }
    left.join();
    right.join();
    ASSERT_TRUE(ok.load());
    const auto last = engine->get(key);
    ASSERT_EQ(last.error, EngineError::None);
    engine.reset();
    auto opened = AppendOnlyLog::open(database);
    ASSERT_EQ(opened.error, LogError::None);
    EXPECT_EQ(opened.log->last_sequence(), 1 + 2 * writes);
    opened.log.reset();
    ASSERT_NO_FATAL_FAILURE(reopen());
    expect_value(key, last.value);
}

} // namespace
