# Storage Engine Specification

Standalone PUT, GET, and DELETE are implemented. Cluster operations remain planned.

## Ownership and files

One process owns one database directory at a time. Opening it requires an exclusive lock; failure to acquire the lock is an error. The directory contains `storage.log` and a durable `MODE` file containing exactly `FKV-MODE-1 standalone\n` or `FKV-MODE-1 cluster\n`. Cluster mode also has separate Raft files. Initial creation of the database directory requires syncing its parent directory; initial creation of `MODE`, `storage.log`, and any Raft log or metadata file requires syncing the database directory before an operation that relies on the file is acknowledged. The storage log uses the [version 1 record format](record-format.md). The engine never edits a valid historical record in place. The log holds an exclusive advisory lock for the lifetime of the handle. Raft file layouts remain pending.

## Operations

| Operation | Standalone behavior | Cluster behavior |
| --- | --- | --- |
| PUT(key, value) | Append a PUT record, make it durable, then publish the new index entry and acknowledge. | Submit to the leader's Raft log; apply through the committed-entry interface only. |
| GET(key) | Read the latest indexed record; return NotFound for absent keys or tombstones. | Leader only, after a Raft read barrier and application through its read index. |
| DELETE(key) | Append a tombstone even if the key is absent; return whether a value previously existed. | Submit to Raft and apply a committed tombstone in order. |
| CREATE SNAPSHOT(name) | Save the live state in an immutable file. | Unsupported. |
| COMPARE SNAPSHOTS(from, to) | Report added, modified and deleted keys. | Unsupported. |
| RESTORE SNAPSHOT(name) | Append the changes needed to recover an earlier live state. | Unsupported. |

PUT and DELETE are serialized per database. Keys and values are opaque bytes and obey the limits in [record-format.md](record-format.md). A zero-length value is distinct from an absent key. An API call returns a typed result or error; it must not report success before the persistence conditions in [durability.md](durability.md) hold. Concurrent GETs observe one complete committed operation at a time, never a partly appended record.

## Index and replay

The in-memory index maps each live key to the offset and value length of its latest valid PUT. On startup, the log completes recovery and reconstructs the latest sequence number before the engine scans it into a private index. A scan failure discards the engine and its provisional index; only a fully rebuilt index is returned to callers. A valid DELETE removes its key from the index but leaves earlier records and the durable tombstone in the log. The index is a cache of validated log history; it is not a separately authoritative file.

The replay policy distinguishes an incomplete final frame from a fully present frame that fails validation. A complete header must pass its header checksum and field validation before a short payload is classified as an incomplete tail. An incomplete final frame can be removed only under the conditions in [durability.md](durability.md). A bad checksum, invalid field, sequence gap, or damage before the end is corruption and makes opening fail. The engine must not silently skip or overwrite damaged records.

### Standalone implementation

`KeyValueEngine::open` builds a private ordered map by scanning the log after recovery succeeds. If the scan fails, open discards the provisional map and returns no engine. Each entry owns its binary key and stores the latest PUT offset, sequence and value length. Values and DELETE tombstones stay in the log; missing and deleted keys consume no index entry.

A writer holds the engine lock exclusively from sequence allocation through index publication. It reserves index space before the append and publishes the location only after the log sync succeeds. A write or sync failure makes PUT, DELETE, and GET return an I/O error until reopen, including lookups of missing keys. Reopening decides which complete records survived.

`delete_key` appends and syncs a DELETE frame even when the key is absent or already tombstoned. Its result reports whether a value was visible immediately before the operation. On an error, this flag is false and makes no claim about the outcome; recovery determines whether a complete tombstone survived. A successful DELETE removes the key from the index only after sync.

Readers share the engine lock through lookup and positional read. GET uses the bounded indexed lengths to read one frame, validates both checksums and the expected sequence, then checks the operation, key and value length. The caller receives an owned byte vector. A successful empty value and a missing key have different result codes.

## Modes and boundaries

Standalone writes use the next sequence number. In cluster mode, the sequence number is the committed Raft log index, and only `apply_committed` may append to the storage log. A database directory cannot switch between standalone and cluster mode without an explicit migration procedure; opening it in the wrong mode fails. The [storage-to-Raft interface](storage-raft-interface.md) defines restart reconciliation and duplicate application.

Snapshot create, compare, and restore are standalone-only operations. Cluster snapshot restoration is rejected. The [snapshot specification](snapshots.md) defines its file format and restore transaction. Network snapshot transfer and dynamic membership remain outside the approved scope.

## Errors and acceptance tests

The public API distinguishes NotFound, AlreadyExists, InvalidArgument, UnsupportedMode, Unavailable, Corruption, LockUnavailable, UnsafePath, and I/O failure. UnsafePath means the database path or a file fails ownership, permission, or symlink safety checks. Cluster operations return Unavailable when no leader or quorum can be confirmed; an indeterminate write response does not promise that the operation was absent. Disk-full and sync failures are I/O failures and cannot be acknowledged as successful writes. Tests must cover binary keys and values, zero-length PUT values, repeated PUT and DELETE, missing-key DELETE, concurrent reads and writes, replay, invalid lengths, checksums, partial tails, and wrong-mode opening.
