#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace forgekv {

enum class Operation : std::uint8_t { Put = 1, Delete = 2, Barrier = 3 };

enum class CodecError {
    None,
    InvalidArgument,
    TruncatedHeader,
    TruncatedPayload,
    BadMagic,
    UnsupportedVersion,
    InvalidOperation,
    InvalidFlags,
    InvalidLength,
    InvalidSequence,
    InvalidReserved,
    HeaderChecksumMismatch,
    FrameChecksumMismatch,
};

struct Record {
    Operation operation;
    std::uint64_t sequence;
    std::vector<std::byte> key;
    std::vector<std::byte> value;

    bool operator==(const Record&) const = default;
};

struct EncodeResult {
    CodecError error;
    std::vector<std::byte> bytes;
};

struct DecodeResult {
    CodecError error;
    std::optional<Record> record;
    std::size_t consumed;
};

inline constexpr std::size_t kRecordHeaderSize = 36;
inline constexpr std::size_t kMaxKeySize = 1'048'576;
inline constexpr std::size_t kMaxValueSize = 16'777'216;
inline constexpr std::size_t kMaxFrameSize = kRecordHeaderSize + kMaxKeySize + kMaxValueSize;

std::uint32_t crc32c(std::span<const std::byte> bytes);
EncodeResult encode_record(const Record& record, bool allow_barrier = false);
DecodeResult decode_record(std::span<const std::byte> bytes, std::uint64_t expected_sequence,
                           bool allow_barrier = false);

} // namespace forgekv
