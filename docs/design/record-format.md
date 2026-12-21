# Binary Record Format (Version 1)

Status: proposed implementation contract for Week 1. No storage records exist yet.

## Scope

This format is the standalone storage log format and the format of committed state-machine operations applied by a cluster node. It is not the Raft log format, a network protocol, or a snapshot format. Keys and values are opaque byte strings. The CLI may impose its own text encoding without changing the stored bytes.

## Frame

Each record is a 32-byte header followed by `key_length` key bytes and `value_length` value bytes. Integers use unsigned little-endian encoding; there is no padding. The maximum frame size is 17,825,824 bytes (32 + 1 MiB key + 16 MiB value).

| Offset | Bytes | Field | Rule |
| ---: | ---: | --- | --- |
| 0 | 4 | Magic | ASCII `FKV1` |
| 4 | 2 | Version | `1` |
| 6 | 1 | Operation | `1` = PUT, `2` = DELETE, `3` = internal BARRIER |
| 7 | 1 | Flags | `0`; reject other values |
| 8 | 4 | Key length | 1 to 1,048,576 bytes for PUT/DELETE; 0 for BARRIER |
| 12 | 4 | Value length | 0 to 16,777,216 bytes for PUT; 0 for DELETE/BARRIER |
| 16 | 8 | Sequence | Starts at 1; increases by exactly 1 per applied record |
| 24 | 4 | Reserved | All zero; reject other values |
| 28 | 4 | CRC32C | Checksum described below |
| 32 | variable | Key | Exactly `key_length` bytes |
| 32 + key length | variable | Value | Exactly `value_length` bytes |

A zero-length PUT value is valid. DELETE is a tombstone and has no value bytes. BARRIER is a cluster-internal no-op with zero key and value bytes; standalone mode rejects it. PUT and DELETE keys cannot be empty; embedded zero bytes are valid. The log is a concatenation of frames with no separator. A reader must validate lengths before allocation or offset arithmetic and must not allocate from untrusted lengths before checking the limits above.

## Checksum

The CRC32C (Castagnoli) input is header bytes 0 through 27, then the key, then the value. The four checksum bytes at offsets 28 through 31 are excluded. Use the standard reflected CRC32C convention (initial value `0xffffffff`, final XOR `0xffffffff`); the check value for ASCII `123456789` is `0xe3069283`. Store the resulting 32-bit integer little-endian. CRC32C detects accidental corruption, not tampering or forgery.

## Versioning and validation

A reader accepts only this version, operation codes, zero flags and reserved bytes, valid lengths, contiguous sequences, and a matching checksum. It must reject an unsupported version rather than guessing its layout. An unknown or invalid frame stops replay; scanning for another magic value is prohibited because payload bytes may contain that value. The [storage engine specification](storage-engine.md) defines replay and index behavior; [durability](durability.md) defines whether an incomplete tail can be removed.

Golden byte fixtures, checksum vectors, boundary lengths, truncated headers and payloads, unsupported fields, and deliberate bit flips will be added with the codec implementation in PR #4.
