# Storage Engine Specification

Status: proposed implementation contract for Week 1. The append-only log is implemented; the key index and public key-value API remain pending.

## Ownership and files

One process owns one database directory at a time. Opening it requires an exclusive lock; failure to acquire the lock is an error. The directory contains `storage.log` and a durable `MODE` file containing exactly `FKV-MODE-1 standalone\n` or `FKV-MODE-1 cluster\n`. Cluster mode also has separate Raft files. Initial creation of the database directory requires syncing its parent directory; initial creation of `MODE`, `storage.log`, and any Raft log or metadata file requires syncing the database directory before an operation that relies on the file is acknowledged. The storage log uses the [version 1 record format](record-format.md). The engine never edits a valid historical record in place. Lock mechanics and Raft file layouts will be fixed with their implementations.

## Operations

| Operation | Standalone behavior | Cluster behavior |
| --- | --- | --- |
| PUT(key, value) | Append a PUT record, make it durable, then publish the new index entry and acknowledge. | Submit to the leader's Raft log; apply through the committed-entry interface only. |
| GET(key) | Read the latest indexed record; return NotFound for absent keys or tombstones. | Leader only, after a Raft read barrier and application through its read index. |
| DELETE(key) | Append a tombstone even if the key is absent; return whether a value previously existed. | Submit to Raft and apply a committed tombstone in order. |

PUT and DELETE are serialized per database. Keys and values are opaque bytes and obey the limits in [record-format.md](record-format.md). A zero-length value is distinct from an absent key. An API call returns a typed result or error; it must not report success before the persistence conditions in [durability.md](durability.md) hold. Concurrent GETs observe one complete committed operation at a time, never a partly appended record.

## Index and replay

The in-memory index maps each key to the offset and value length of its latest valid PUT, or to a tombstone state. On startup, replay begins at offset zero and validates each frame before updating the index. A valid DELETE hides the key but does not remove earlier records. Replay also reconstructs the latest sequence number. The index is a cache of validated log history; it is not a separately authoritative file.

The replay policy distinguishes an incomplete final frame from a fully present frame that fails validation. A complete header must pass its header checksum and field validation before a short payload is classified as an incomplete tail. An incomplete final frame can be removed only under the conditions in [durability.md](durability.md). A bad checksum, invalid field, sequence gap, or damage before the end is corruption and makes opening fail. The engine must not silently skip or overwrite damaged records.

## Modes and boundaries

Standalone writes use the next sequence number. In cluster mode, the sequence number is the committed Raft log index, and only `apply_committed` may append to the storage log. A database directory cannot switch between standalone and cluster mode without an explicit migration procedure; opening it in the wrong mode fails. The [storage-to-Raft interface](storage-raft-interface.md) defines restart reconciliation and duplicate application.

Snapshot create, compare, and restore are standalone-only operations. Cluster snapshot restoration is rejected. A later snapshot specification will define its file format and restore transaction. Network snapshot transfer and dynamic membership remain outside the approved scope.

## Errors and acceptance tests

The public API distinguishes NotFound, InvalidArgument, UnsupportedMode, Unavailable, Corruption, LockUnavailable, and I/O failure. Cluster operations return Unavailable when no leader or quorum can be confirmed; an indeterminate write response does not promise that the operation was absent. Disk-full and sync failures are I/O failures and cannot be acknowledged as successful writes. Tests must cover binary keys and values, zero-length PUT values, repeated PUT and DELETE, missing-key DELETE, concurrent reads and writes, replay, invalid lengths, checksums, partial tails, and wrong-mode opening.
