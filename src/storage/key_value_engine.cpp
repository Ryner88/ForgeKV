#include "forgekv/key_value_engine.hpp"
#include "snapshot_store.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <mutex>
#include <tuple>
#include <utility>

namespace forgekv {
namespace {

EngineError engine_error(LogError error) {
    switch (error) {
    case LogError::None:
        return EngineError::None;
    case LogError::Io:
        return EngineError::Io;
    case LogError::LockUnavailable:
        return EngineError::LockUnavailable;
    case LogError::UnsafePath:
        return EngineError::UnsafePath;
    case LogError::UnsupportedMode:
        return EngineError::UnsupportedMode;
    case LogError::Corruption:
    case LogError::SequenceMismatch:
        return EngineError::Corruption;
    case LogError::InvalidRecord:
        return EngineError::InvalidArgument;
    }
    return EngineError::Io;
}

bool valid_key(KeyValueEngine::Bytes key) {
    return !key.empty() && key.size() <= kMaxKeySize;
}

} // namespace

bool KeyValueEngine::KeyLess::operator()(Bytes left, Bytes right) const {
    return std::ranges::lexicographical_compare(left, right);
}

OpenEngineResult KeyValueEngine::open(const std::filesystem::path& directory) {
    auto engine = std::unique_ptr<KeyValueEngine>(new KeyValueEngine());
    auto opened = AppendOnlyLog::open(directory);
    if (opened.error != LogError::None) {
        return {engine_error(opened.error), nullptr};
    }
    engine->log_ = std::move(opened.log);
    const auto replayed = engine->log_->scan([&](const Record& record, std::uint64_t offset) {
        if (record.operation == Operation::Delete) {
            engine->index_.erase(record.key);
        } else {
            engine->index_.insert_or_assign(
                record.key, RecordLocation{offset, record.sequence, record.value.size()});
        }
    });
    if (replayed != LogError::None) {
        return {engine_error(replayed), nullptr};
    }
    std::optional<std::string> pending;
    const auto intent_error = read_restore_intent(engine->log_->directory_fd_, pending);
    if (intent_error != EngineError::None) {
        return {intent_error, nullptr};
    }
    if (pending) {
        const auto restored = engine->finish_restore_unlocked(*pending);
        if (restored != EngineError::None) {
            return {restored, nullptr};
        }
    }
    return {EngineError::None, std::move(engine)};
}

EngineError KeyValueEngine::put(Bytes key, Bytes value) {
    const std::unique_lock lock(mutex_);
    return put_unlocked(key, value);
}

EngineError KeyValueEngine::put_unlocked(Bytes key, Bytes value) {
    if (needs_recovery_) {
        return EngineError::Io;
    }
    if (!valid_key(key) || value.size() > kMaxValueSize) {
        return EngineError::InvalidArgument;
    }
    const auto last = log_->last_sequence();
    if (last == std::numeric_limits<std::uint64_t>::max()) {
        return EngineError::Unavailable;
    }
    const Record record{
        Operation::Put, last + 1, {key.begin(), key.end()}, {value.begin(), value.end()}};

    // Reserve space under the write lock so publication after sync cannot allocate.
    const auto [entry, inserted] = index_.try_emplace(record.key);
    const auto discard_reservation = [&] {
        if (inserted) {
            index_.erase(entry);
        }
    };
    RecordLocation location{};
    LogError error{};
    try {
        error = log_->append(record, &location);
    } catch (...) {
        // Encoding the frame can throw before the first write.
        discard_reservation();
        throw;
    }
    if (error != LogError::None) {
        discard_reservation();
        needs_recovery_ = error == LogError::Io;
        return engine_error(error);
    }
    entry->second = location;
    return EngineError::None;
}

DeleteResult KeyValueEngine::delete_key(Bytes key) {
    const std::unique_lock lock(mutex_);
    return delete_unlocked(key);
}

DeleteResult KeyValueEngine::delete_unlocked(Bytes key) {
    if (needs_recovery_) {
        return {EngineError::Io, false};
    }
    if (!valid_key(key)) {
        return {EngineError::InvalidArgument, false};
    }
    const auto last = log_->last_sequence();
    if (last == std::numeric_limits<std::uint64_t>::max()) {
        return {EngineError::Unavailable, false};
    }
    const Record record{Operation::Delete, last + 1, {key.begin(), key.end()}, {}};

    const auto entry = index_.find(key);
    const bool existed = entry != index_.end();
    const auto error = log_->append(record);
    if (error != LogError::None) {
        needs_recovery_ = error == LogError::Io;
        return {engine_error(error), false};
    }
    if (existed) {
        index_.erase(entry);
    }
    return {EngineError::None, existed};
}

GetResult KeyValueEngine::get(Bytes key) const {
    const std::shared_lock lock(mutex_);
    if (needs_recovery_) {
        return {EngineError::Io, {}};
    }
    if (!valid_key(key)) {
        return {EngineError::InvalidArgument, {}};
    }
    const auto entry = index_.find(key);
    if (entry == index_.end()) {
        return {EngineError::NotFound, {}};
    }
    auto result = log_->read_put(entry->second, key);
    if (result.error == LogError::Corruption) {
        needs_recovery_.store(true);
    }
    return {engine_error(result.error), std::move(result.value)};
}

EngineError KeyValueEngine::create_snapshot(const std::string& name) {
    const std::unique_lock lock(mutex_);
    if (needs_recovery_) {
        return EngineError::Io;
    }
    auto [error, writer] =
        SnapshotWriter::open(log_->directory_fd_, name, log_->last_sequence(), index_.size());
    if (error != EngineError::None) {
        return error;
    }
    for (const auto& [key, location] : index_) {
        auto read = log_->read_put(location, key);
        if (read.error != LogError::None) {
            if (read.error == LogError::Corruption) {
                needs_recovery_ = true;
            }
            return engine_error(read.error);
        }
        error = writer->append(key, read.value);
        if (error != EngineError::None) {
            return error;
        }
    }
    error = writer->publish();
    if (error == EngineError::Io) {
        needs_recovery_ = true;
    }
    return error;
}

CompareSnapshotsResult KeyValueEngine::compare_snapshots(const std::string& from,
                                                         const std::string& to) const {
    const std::shared_lock lock(mutex_);
    if (needs_recovery_) {
        return {EngineError::Io, {}};
    }
    if (!valid_snapshot_name(from) || !valid_snapshot_name(to)) {
        return {EngineError::InvalidArgument, {}};
    }
    const auto directory = log_->directory_fd_;
    for (const auto& name : {from, to}) {
        auto [error, reader] = SnapshotReader::open(directory, name);
        if (error != EngineError::None) {
            return {error, {}};
        }
        error = reader->validate();
        if (error != EngineError::None) {
            return {error, {}};
        }
    }
    auto [left_error, left] = SnapshotReader::open(directory, from);
    if (left_error != EngineError::None) {
        return {left_error, {}};
    }
    auto [right_error, right] = SnapshotReader::open(directory, to);
    if (right_error != EngineError::None) {
        return {right_error, {}};
    }
    std::optional<SnapshotEntry> a;
    std::optional<SnapshotEntry> b;
    std::vector<SnapshotChange> changes;
    left_error = left->next(a);
    right_error = right->next(b);
    if (left_error != EngineError::None || right_error != EngineError::None) {
        return {left_error != EngineError::None ? left_error : right_error, {}};
    }
    const KeyLess less;
    // Each loop checks the optional before accessing its entry.
    // NOLINTBEGIN(bugprone-unchecked-optional-access)
    while (a.has_value() && b.has_value()) {
        if (less(a.value().key, b.value().key)) {
            changes.push_back({a.value().key, SnapshotChangeKind::Deleted});
            left_error = left->next(a);
        } else if (less(b.value().key, a.value().key)) {
            changes.push_back({b.value().key, SnapshotChangeKind::Added});
            right_error = right->next(b);
        } else {
            if (a.value().value != b.value().value) {
                changes.push_back({a.value().key, SnapshotChangeKind::Modified});
            }
            left_error = left->next(a);
            right_error = right->next(b);
        }
        if (left_error != EngineError::None || right_error != EngineError::None) {
            return {left_error != EngineError::None ? left_error : right_error, {}};
        }
    }
    while (a.has_value()) {
        changes.push_back({a.value().key, SnapshotChangeKind::Deleted});
        left_error = left->next(a);
        if (left_error != EngineError::None) {
            return {left_error, {}};
        }
    }
    while (b.has_value()) {
        changes.push_back({b.value().key, SnapshotChangeKind::Added});
        right_error = right->next(b);
        if (right_error != EngineError::None) {
            return {right_error, {}};
        }
    }
    // NOLINTEND(bugprone-unchecked-optional-access)
    return {EngineError::None, std::move(changes)};
}

EngineError KeyValueEngine::restore_snapshot(const std::string& name) {
    const std::unique_lock lock(mutex_);
    if (needs_recovery_) {
        return EngineError::Io;
    }
    auto [error, reader] = SnapshotReader::open(log_->directory_fd_, name);
    if (error != EngineError::None) {
        return error;
    }
    error = reader->validate();
    if (error != EngineError::None) {
        return error;
    }
    error = publish_restore_intent(log_->directory_fd_, name);
    if (error != EngineError::None) {
        needs_recovery_ = true;
        return error;
    }
    try {
        error = finish_restore_unlocked(name);
    } catch (...) {
        needs_recovery_ = true;
        throw;
    }
    if (error != EngineError::None) {
        needs_recovery_ = true;
    }
    return error;
}

EngineError KeyValueEngine::finish_restore_unlocked(const std::string& name) {
    auto [error, reader] = SnapshotReader::open(log_->directory_fd_, name);
    if (error != EngineError::None) {
        return error;
    }
    error = reader->validate();
    if (error != EngineError::None) {
        return error;
    }
    std::tie(error, reader) = SnapshotReader::open(log_->directory_fd_, name);
    if (error != EngineError::None) {
        return error;
    }
    auto current = index_.begin();
    std::optional<SnapshotEntry> target;
    error = reader->next(target);
    const KeyLess less;
    while (error == EngineError::None && target) {
        while (current != index_.end() && less(current->first, target->key)) {
            const auto key = current++->first;
            error = delete_unlocked(key).error;
            if (error != EngineError::None) {
                return error;
            }
        }
        if (current == index_.end() || less(target->key, current->first)) {
            error = put_unlocked(target->key, target->value);
            if (error != EngineError::None) {
                return error;
            }
            current = index_.upper_bound(target->key);
        } else {
            auto existing = log_->read_put(current->second, current->first);
            if (existing.error != LogError::None) {
                return engine_error(existing.error);
            }
            if (existing.value != target->value) {
                error = put_unlocked(target->key, target->value);
                if (error != EngineError::None) {
                    return error;
                }
            }
            ++current;
        }
        error = reader->next(target);
    }
    if (error != EngineError::None) {
        return error;
    }
    while (current != index_.end()) {
        const auto key = current++->first;
        error = delete_unlocked(key).error;
        if (error != EngineError::None) {
            return error;
        }
    }
    return clear_restore_intent(log_->directory_fd_);
}

} // namespace forgekv
