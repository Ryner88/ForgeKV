#include "forgekv/record_codec.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace forgekv {
namespace {

constexpr std::array<std::byte, 4> kMagic{std::byte{'F'}, std::byte{'K'}, std::byte{'V'},
                                          std::byte{'1'}};
constexpr std::uint32_t kCrcPolynomial = 0x82f63b78;

std::uint32_t crc_step(std::uint32_t crc, std::span<const std::byte> bytes) {
    for (std::byte byte : bytes) {
        crc ^= std::to_integer<std::uint8_t>(byte);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1U) != 0U ? kCrcPolynomial : 0U);
        }
    }
    return crc;
}

template <typename T> void write_le(std::span<std::byte> bytes, std::size_t offset, T value) {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        bytes[offset + i] = std::byte{static_cast<std::uint8_t>(value & 0xffU)};
        value >>= 8;
    }
}

template <typename T> T read_le(std::span<const std::byte> bytes, std::size_t offset) {
    T result = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        result |= static_cast<T>(std::to_integer<std::uint8_t>(bytes[offset + i])) << (i * 8);
    }
    return result;
}

std::uint32_t frame_crc(std::span<const std::byte> frame, std::size_t total) {
    std::uint32_t crc = crc_step(0xffffffffU, frame.first(32));
    crc = crc_step(crc, frame.subspan(kRecordHeaderSize, total - kRecordHeaderSize));
    return crc ^ 0xffffffffU;
}

struct FieldSizes {
    std::size_t key;
    std::size_t value;
};

CodecError validate_fields(Operation operation, FieldSizes sizes, std::uint64_t sequence,
                           bool allow_barrier) {
    if (sequence == 0) {
        return CodecError::InvalidSequence;
    }
    if (sizes.key > kMaxKeySize || sizes.value > kMaxValueSize) {
        return CodecError::InvalidLength;
    }
    switch (operation) {
    case Operation::Put:
        return sizes.key == 0 ? CodecError::InvalidLength : CodecError::None;
    case Operation::Delete:
        return sizes.key == 0 || sizes.value != 0 ? CodecError::InvalidLength : CodecError::None;
    case Operation::Barrier:
        if (!allow_barrier) {
            return CodecError::InvalidOperation;
        }
        return sizes.key != 0 || sizes.value != 0 ? CodecError::InvalidLength : CodecError::None;
    }
    return CodecError::InvalidOperation;
}

} // namespace

std::uint32_t crc32c(std::span<const std::byte> bytes) {
    return crc_step(0xffffffffU, bytes) ^ 0xffffffffU;
}

EncodeResult encode_record(const Record& record, bool allow_barrier) {
    const CodecError error = validate_fields(
        record.operation, {record.key.size(), record.value.size()}, record.sequence, allow_barrier);
    if (error != CodecError::None) {
        return {error, {}};
    }

    const std::size_t total = kRecordHeaderSize + record.key.size() + record.value.size();
    std::vector<std::byte> frame(total);
    std::span<std::byte> bytes(frame);
    for (std::size_t i = 0; i < kMagic.size(); ++i) {
        bytes[i] = kMagic[i];
    }
    write_le<std::uint16_t>(bytes, 4, 1);
    bytes[6] = std::byte{static_cast<std::uint8_t>(record.operation)};
    write_le<std::uint32_t>(bytes, 8, static_cast<std::uint32_t>(record.key.size()));
    write_le<std::uint32_t>(bytes, 12, static_cast<std::uint32_t>(record.value.size()));
    write_le<std::uint64_t>(bytes, 16, record.sequence);
    const auto header_crc = crc32c(std::span<const std::byte>(frame).first(28));
    write_le<std::uint32_t>(bytes, 28, header_crc);
    std::copy(record.key.begin(), record.key.end(), bytes.subspan(kRecordHeaderSize).begin());
    std::copy(record.value.begin(), record.value.end(),
              bytes.subspan(kRecordHeaderSize + record.key.size()).begin());
    write_le<std::uint32_t>(bytes, 32, frame_crc(frame, total));
    return {CodecError::None, std::move(frame)};
}

DecodeResult decode_record(std::span<const std::byte> bytes, std::uint64_t expected_sequence,
                           bool allow_barrier) {
    if (expected_sequence == 0) {
        return {CodecError::InvalidArgument, std::nullopt, 0};
    }
    if (bytes.size() < kRecordHeaderSize) {
        return {CodecError::TruncatedHeader, std::nullopt, 0};
    }
    if (read_le<std::uint32_t>(bytes, 28) != crc32c(bytes.first(28))) {
        return {CodecError::HeaderChecksumMismatch, std::nullopt, 0};
    }
    if (!std::equal(kMagic.begin(), kMagic.end(), bytes.begin())) {
        return {CodecError::BadMagic, std::nullopt, 0};
    }
    if (read_le<std::uint16_t>(bytes, 4) != 1) {
        return {CodecError::UnsupportedVersion, std::nullopt, 0};
    }
    const auto raw_operation = std::to_integer<std::uint8_t>(bytes[6]);
    if (raw_operation < 1 || raw_operation > 3) {
        return {CodecError::InvalidOperation, std::nullopt, 0};
    }
    if (bytes[7] != std::byte{0}) {
        return {CodecError::InvalidFlags, std::nullopt, 0};
    }
    if (read_le<std::uint32_t>(bytes, 24) != 0) {
        return {CodecError::InvalidReserved, std::nullopt, 0};
    }
    const auto key_size = read_le<std::uint32_t>(bytes, 8);
    const auto value_size = read_le<std::uint32_t>(bytes, 12);
    const auto sequence = read_le<std::uint64_t>(bytes, 16);
    const auto operation = static_cast<Operation>(raw_operation);
    const CodecError error =
        validate_fields(operation, {key_size, value_size}, sequence, allow_barrier);
    if (error != CodecError::None) {
        return {error, std::nullopt, 0};
    }
    if (sequence != expected_sequence) {
        return {CodecError::InvalidSequence, std::nullopt, 0};
    }
    const std::size_t total = kRecordHeaderSize + key_size + value_size;
    if (bytes.size() < total) {
        return {CodecError::TruncatedPayload, std::nullopt, 0};
    }
    if (read_le<std::uint32_t>(bytes, 32) != frame_crc(bytes, total)) {
        return {CodecError::FrameChecksumMismatch, std::nullopt, 0};
    }
    Record record{operation, sequence, {}, {}};
    const auto key = bytes.subspan(kRecordHeaderSize, key_size);
    const auto value = bytes.subspan(kRecordHeaderSize + key_size, value_size);
    record.key.assign(key.begin(), key.end());
    record.value.assign(value.begin(), value.end());
    return {CodecError::None, std::move(record), total};
}

} // namespace forgekv
