#include "forgekv/key_value_engine.hpp"

#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

namespace {

using forgekv::EngineError;
using forgekv::KeyValueEngine;
using forgekv::SnapshotChange;
using forgekv::SnapshotChangeKind;
using Bytes = std::vector<std::byte>;

Bytes bytes(char c) {
    return {std::byte(static_cast<unsigned char>(c))};
}

class SnapshotTest : public testing::Test {
  protected:
    void SetUp() override {
        char name[] = "/tmp/forgekv-snapshot-XXXXXX";
        ASSERT_NE(::mkdtemp(name), nullptr);
        root = name;
        database = root / "database";
        reopen();
    }

    void TearDown() override {
        engine.reset();
        if (!root.empty()) {
            std::filesystem::remove_all(root);
        }
    }

    void reopen() {
        engine.reset();
        auto result = KeyValueEngine::open(database);
        ASSERT_EQ(result.error, EngineError::None);
        ASSERT_NE(result.engine, nullptr);
        engine = std::move(result.engine);
    }

    std::filesystem::path root;
    std::filesystem::path database;
    std::unique_ptr<KeyValueEngine> engine;
};

TEST_F(SnapshotTest, CreatesImmutableSnapshotAndPersistsAcrossRestart) {
    ASSERT_EQ(engine->put(bytes('a'), bytes('1')), EngineError::None);
    ASSERT_EQ(engine->put(bytes('b'), {}), EngineError::None);
    ASSERT_EQ(engine->create_snapshot("first"), EngineError::None);
    EXPECT_EQ(engine->create_snapshot("first"), EngineError::AlreadyExists);
    ASSERT_EQ(engine->put(bytes('a'), bytes('2')), EngineError::None);
    ASSERT_NO_FATAL_FAILURE(reopen());
    const auto compared = engine->compare_snapshots("first", "first");
    EXPECT_EQ(compared.error, EngineError::None);
    EXPECT_TRUE(compared.changes.empty());
    ASSERT_EQ(engine->restore_snapshot("first"), EngineError::None);
    EXPECT_EQ(engine->get(bytes('a')).value, bytes('1'));
    EXPECT_EQ(engine->get(bytes('b')).value, Bytes{});
    ASSERT_NO_FATAL_FAILURE(reopen());
    EXPECT_EQ(engine->get(bytes('a')).value, bytes('1'));
    EXPECT_EQ(engine->get(bytes('b')).error, EngineError::None);
}

TEST_F(SnapshotTest, CompareReportsAddedModifiedAndDeletedKeysInOrder) {
    ASSERT_EQ(engine->put(bytes('a'), bytes('1')), EngineError::None);
    ASSERT_EQ(engine->put(bytes('b'), bytes('1')), EngineError::None);
    ASSERT_EQ(engine->put(bytes('c'), {}), EngineError::None);
    ASSERT_EQ(engine->create_snapshot("before"), EngineError::None);
    ASSERT_EQ(engine->delete_key(bytes('a')).error, EngineError::None);
    ASSERT_EQ(engine->put(bytes('b'), bytes('2')), EngineError::None);
    ASSERT_EQ(engine->put(bytes('d'), bytes('1')), EngineError::None);
    ASSERT_EQ(engine->create_snapshot("after"), EngineError::None);
    const auto compared = engine->compare_snapshots("before", "after");
    ASSERT_EQ(compared.error, EngineError::None);
    EXPECT_EQ(compared.changes,
              (std::vector<SnapshotChange>{{bytes('a'), SnapshotChangeKind::Deleted},
                                           {bytes('b'), SnapshotChangeKind::Modified},
                                           {bytes('d'), SnapshotChangeKind::Added}}));
    const auto reverse = engine->compare_snapshots("after", "before");
    ASSERT_EQ(reverse.error, EngineError::None);
    EXPECT_EQ(reverse.changes,
              (std::vector<SnapshotChange>{{bytes('a'), SnapshotChangeKind::Added},
                                           {bytes('b'), SnapshotChangeKind::Modified},
                                           {bytes('d'), SnapshotChangeKind::Deleted}}));
}

TEST_F(SnapshotTest, RestorePreservesLogHistoryAndTombstones) {
    ASSERT_EQ(engine->put(bytes('a'), bytes('1')), EngineError::None);
    ASSERT_EQ(engine->create_snapshot("old"), EngineError::None);
    ASSERT_EQ(engine->put(bytes('a'), bytes('2')), EngineError::None);
    ASSERT_EQ(engine->put(bytes('b'), bytes('3')), EngineError::None);
    const auto before = std::filesystem::file_size(database / "storage.log");
    ASSERT_EQ(engine->restore_snapshot("old"), EngineError::None);
    EXPECT_GT(std::filesystem::file_size(database / "storage.log"), before);
    EXPECT_EQ(engine->get(bytes('a')).value, bytes('1'));
    EXPECT_EQ(engine->get(bytes('b')).error, EngineError::NotFound);
    EXPECT_FALSE(std::filesystem::exists(database / "RESTORE.intent"));
    ASSERT_NO_FATAL_FAILURE(reopen());
    EXPECT_EQ(engine->get(bytes('a')).value, bytes('1'));
    EXPECT_EQ(engine->get(bytes('b')).error, EngineError::NotFound);
}

TEST_F(SnapshotTest, RestoresEmptySnapshotAndLaterAddsMissingKey) {
    ASSERT_EQ(engine->create_snapshot("empty"), EngineError::None);
    ASSERT_EQ(engine->put(bytes('a'), bytes('1')), EngineError::None);
    ASSERT_EQ(engine->create_snapshot("with_a"), EngineError::None);
    ASSERT_EQ(engine->restore_snapshot("empty"), EngineError::None);
    EXPECT_EQ(engine->get(bytes('a')).error, EngineError::NotFound);
    ASSERT_EQ(engine->restore_snapshot("with_a"), EngineError::None);
    EXPECT_EQ(engine->get(bytes('a')).value, bytes('1'));
    ASSERT_NO_FATAL_FAILURE(reopen());
    EXPECT_EQ(engine->get(bytes('a')).value, bytes('1'));
}

TEST_F(SnapshotTest, RejectsCorruptionBeforeRestoreChangesState) {
    ASSERT_EQ(engine->put(bytes('a'), bytes('1')), EngineError::None);
    ASSERT_EQ(engine->create_snapshot("old"), EngineError::None);
    ASSERT_EQ(engine->put(bytes('a'), bytes('2')), EngineError::None);
    const auto before = std::filesystem::file_size(database / "storage.log");
    {
        std::fstream file(database / "snapshot-old.fks",
                          std::ios::binary | std::ios::in | std::ios::out);
        ASSERT_TRUE(file.seekp(-1, std::ios::end));
        ASSERT_TRUE(file.put('X'));
    }
    EXPECT_EQ(engine->restore_snapshot("old"), EngineError::Corruption);
    EXPECT_EQ(engine->compare_snapshots("old", "old").error, EngineError::Corruption);
    EXPECT_EQ(std::filesystem::file_size(database / "storage.log"), before);
    EXPECT_EQ(engine->get(bytes('a')).value, bytes('2'));
    EXPECT_FALSE(std::filesystem::exists(database / "RESTORE.intent"));
}

TEST_F(SnapshotTest, RejectsInvalidNamesAndSnapshotSymlinks) {
    EXPECT_EQ(engine->create_snapshot("../escape"), EngineError::InvalidArgument);
    EXPECT_EQ(engine->restore_snapshot("missing"), EngineError::NotFound);
    EXPECT_EQ(engine->compare_snapshots("missing", "missing").error, EngineError::NotFound);
    ASSERT_EQ(engine->create_snapshot("real"), EngineError::None);
    std::filesystem::create_symlink("snapshot-real.fks", database / "snapshot-link.fks");
    EXPECT_EQ(engine->restore_snapshot("link"), EngineError::UnsafePath);
}

} // namespace
