#include "forgekv/record_codec.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace {

using forgekv::CodecError;
using forgekv::Operation;
using forgekv::Record;

std::vector<std::byte> bytes(std::initializer_list<unsigned int> values) {
    std::vector<std::byte> result;
    for (unsigned int value : values) {
        result.push_back(std::byte{static_cast<std::uint8_t>(value)});
    }
    return result;
}

void write_u32(std::vector<std::byte>& frame, std::size_t offset, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) {
        frame[offset + i] = std::byte{static_cast<std::uint8_t>(value & 0xffU)};
        value >>= 8;
    }
}

void refresh_header_crc(std::vector<std::byte>& frame) {
    write_u32(frame, 28, forgekv::crc32c(std::span<const std::byte>(frame).first(28)));
}

TEST(RecordCodec, Crc32cStandardVector) {
    constexpr std::string_view input = "123456789";
    const auto* data = reinterpret_cast<const std::byte*>(input.data());
    EXPECT_EQ(forgekv::crc32c({data, input.size()}), 0xe3069283U);
}

TEST(RecordCodec, GoldenPutFrame) {
    const Record record{Operation::Put, 1, bytes({'A'}), bytes({'B'})};
    const auto encoded = forgekv::encode_record(record);
    ASSERT_EQ(encoded.error, CodecError::None);
    const std::vector<std::byte> expected = bytes({
        0x46, 0x4b, 0x56, 0x31, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0xb7, 0x53, 0xa7, 0x84, 0xb2, 0x4f, 0xdf, 0x1b, 0x41, 0x42,
    });
    EXPECT_EQ(encoded.bytes, expected);
    const auto decoded = forgekv::decode_record(expected, 1);
    ASSERT_EQ(decoded.error, CodecError::None);
    EXPECT_EQ(decoded.record, std::optional<Record>(record));
    EXPECT_EQ(decoded.consumed, expected.size());
}

TEST(RecordCodec, BinaryKeysAndEmptyValuesRoundTrip) {
    const Record record{Operation::Put, 42, bytes({0x00, 0xff}), {}};
    const auto encoded = forgekv::encode_record(record);
    ASSERT_EQ(encoded.error, CodecError::None);
    const auto decoded = forgekv::decode_record(encoded.bytes, 42);
    EXPECT_EQ(decoded.record, std::optional<Record>(record));
}

TEST(RecordCodec, DeleteAndClusterBarrier) {
    const Record deletion{Operation::Delete, 2, bytes({'k'}), {}};
    EXPECT_EQ(forgekv::decode_record(forgekv::encode_record(deletion).bytes, 2).record, deletion);
    const Record barrier{Operation::Barrier, 3, {}, {}};
    EXPECT_EQ(forgekv::encode_record(barrier).error, CodecError::InvalidOperation);
    const auto encoded = forgekv::encode_record(barrier, true);
    ASSERT_EQ(encoded.error, CodecError::None);
    EXPECT_EQ(forgekv::decode_record(encoded.bytes, 3).error, CodecError::InvalidOperation);
    EXPECT_EQ(forgekv::decode_record(encoded.bytes, 3, true).record, barrier);
}

TEST(RecordCodec, RejectsInvalidFieldsBeforeEncoding) {
    EXPECT_EQ(forgekv::encode_record({Operation::Put, 1, {}, {}}).error, CodecError::InvalidLength);
    EXPECT_EQ(forgekv::encode_record({Operation::Delete, 1, bytes({'k'}), bytes({'v'})}).error,
              CodecError::InvalidLength);
    EXPECT_EQ(forgekv::encode_record({Operation::Put, 0, bytes({'k'}), {}}).error,
              CodecError::InvalidSequence);
    EXPECT_EQ(forgekv::encode_record({Operation::Put, 1, bytes({'k'}),
                                      std::vector<std::byte>(forgekv::kMaxValueSize + 1)})
                  .error,
              CodecError::InvalidLength);
}

TEST(RecordCodec, DistinguishesTruncationFromCorruption) {
    auto frame = forgekv::encode_record({Operation::Put, 1, bytes({'k'}), bytes({'v'})}).bytes;
    EXPECT_EQ(forgekv::decode_record(std::span<const std::byte>(frame).first(35), 1).error,
              CodecError::TruncatedHeader);
    EXPECT_EQ(forgekv::decode_record(std::span<const std::byte>(frame).first(37), 1).error,
              CodecError::TruncatedPayload);
    frame[12] ^= std::byte{3};
    EXPECT_EQ(forgekv::decode_record(frame, 1).error, CodecError::HeaderChecksumMismatch);
    refresh_header_crc(frame);
    EXPECT_EQ(forgekv::decode_record(frame, 1).error, CodecError::TruncatedPayload);
}

TEST(RecordCodec, RejectsDamagedPayloadAndSequenceGap) {
    auto frame = forgekv::encode_record({Operation::Put, 1, bytes({'k'}), bytes({'v'})}).bytes;
    frame.back() ^= std::byte{1};
    EXPECT_EQ(forgekv::decode_record(frame, 1).error, CodecError::FrameChecksumMismatch);
    EXPECT_EQ(forgekv::decode_record(frame, 2).error, CodecError::InvalidSequence);
}

TEST(RecordCodec, RejectsUnsupportedHeaderFields) {
    const auto valid = forgekv::encode_record({Operation::Put, 1, bytes({'k'}), {}}).bytes;
    const auto check = [&valid](std::size_t offset, std::byte replacement, CodecError expected) {
        auto frame = valid;
        frame[offset] = replacement;
        refresh_header_crc(frame);
        EXPECT_EQ(forgekv::decode_record(frame, 1).error, expected);
    };
    check(0, std::byte{'X'}, CodecError::BadMagic);
    check(4, std::byte{2}, CodecError::UnsupportedVersion);
    check(6, std::byte{4}, CodecError::InvalidOperation);
    check(7, std::byte{1}, CodecError::InvalidFlags);
    check(8, std::byte{0}, CodecError::InvalidLength);
    check(24, std::byte{1}, CodecError::InvalidReserved);
}

TEST(RecordCodec, ConsumesOneFrameFromConcatenatedInput) {
    const auto first = forgekv::encode_record({Operation::Put, 1, bytes({'a'}), {}}).bytes;
    const auto second = forgekv::encode_record({Operation::Delete, 2, bytes({'a'}), {}}).bytes;
    std::vector<std::byte> log = first;
    log.insert(log.end(), second.begin(), second.end());
    const auto decoded_first = forgekv::decode_record(log, 1);
    ASSERT_EQ(decoded_first.error, CodecError::None);
    EXPECT_EQ(decoded_first.consumed, first.size());
    const auto decoded_second =
        forgekv::decode_record(std::span<const std::byte>(log).subspan(decoded_first.consumed), 2);
    EXPECT_EQ(decoded_second.error, CodecError::None);
    EXPECT_EQ(decoded_second.consumed, second.size());
}

} // namespace
