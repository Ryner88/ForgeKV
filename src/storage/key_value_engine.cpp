#include "forgekv/key_value_engine.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <mutex>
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
        auto& entry = engine->index_[record.key];
        if (record.operation == Operation::Delete) {
            entry.reset();
        } else {
            entry = RecordLocation{offset, record.sequence, record.value.size()};
        }
    });
    if (replayed != LogError::None) {
        return {engine_error(replayed), nullptr};
    }
    return {EngineError::None, std::move(engine)};
}

EngineError KeyValueEngine::put(Bytes key, Bytes value) {
    const std::unique_lock lock(mutex_);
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
    RecordLocation location{};
    const auto error = log_->append(record, &location);
    if (error != LogError::None) {
        if (inserted) {
            index_.erase(entry);
        }
        needs_recovery_ = error == LogError::Io;
        return engine_error(error);
    }
    entry->second = location;
    return EngineError::None;
}

DeleteResult KeyValueEngine::delete_key(Bytes key) {
    const std::unique_lock lock(mutex_);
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

    // Reserve the tombstone entry before syncing so publication cannot allocate.
    const auto [entry, inserted] = index_.try_emplace(record.key);
    const bool existed = !inserted && entry->second.has_value();
    const auto error = log_->append(record);
    if (error != LogError::None) {
        if (inserted) {
            index_.erase(entry);
        }
        needs_recovery_ = error == LogError::Io;
        return {engine_error(error), false};
    }
    entry->second.reset();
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
    if (!entry->second.has_value()) {
        return {EngineError::NotFound, {}};
    }
    auto result = log_->read_put(entry->second.value_or(RecordLocation{}), key);
    if (result.error == LogError::Corruption) {
        needs_recovery_.store(true);
    }
    return {engine_error(result.error), std::move(result.value)};
}

} // namespace forgekv
