# Snapshot format and restore contract

Snapshots are available only for standalone databases. A snapshot is an immutable,
named copy of the live key and value pairs at one committed log sequence. Creating,
comparing, or restoring a snapshot holds the engine lock so the operation observes a
consistent state. Names contain 1 to 64 ASCII letters, digits, underscores, or
hyphens. An existing name cannot be replaced.

## On-disk format

The database directory contains `snapshot-<name>.fks` files. All integers are
unsigned little-endian. A snapshot begins with a 32-byte header:

| Offset | Width | Field |
| --- | ---: | --- |
| 0 | 4 | ASCII `FKVS` |
| 4 | 4 | Format version, currently 1 |
| 8 | 8 | Last log sequence at creation |
| 16 | 8 | Number of live entries |
| 24 | 4 | CRC32C of bytes 0 through 23 |
| 28 | 4 | Reserved zero |

Each entry contains a 12-byte prefix followed by its key and value. The prefix
holds the key length, value length, and CRC32C of the two lengths followed by the
key and value. Keys are strictly increasing in unsigned byte order. Key lengths
are 1 through 1 MiB; value lengths are 0 through 16 MiB. The file ends exactly
after the declared number of entries. Invalid framing, checksum, ordering, or
trailing bytes is corruption.

Creation writes a new temporary file in the database directory, syncs the file,
links it to its final name without replacing an existing snapshot, removes the
temporary name, then syncs the directory. A failed creation cannot publish a
partially written final file. Temporary files left by an interrupted creation are
ignored. Snapshot readers reject symlinks and unsafe file types or permissions.

## Compare

`compare_snapshots(from, to)` reports keys in byte order. A key only in `to` is
Added; a key in both with different values is Modified; a key only in `from` is
Deleted. The comparison streams both files and holds at most one entry from each
file, apart from the returned list of changed keys. It validates both complete
files before reporting a result.

## Restore transaction

Restore preserves all historical log records. It appends PUTs and DELETE
tombstones needed to make the live state equal the selected snapshot. It does not
replace or truncate the log. The public call first validates the entire snapshot.
It then publishes a durable `RESTORE.intent` containing the snapshot name and a
checksum before appending any changes. The named snapshot cannot be replaced.
The intent is 80 bytes: `FKVR` at offset 0, version 1 as a 32-bit integer at
offset 4, name length at offset 8, a zero-padded 64-byte ASCII name at offset
12, and CRC32C of bytes 0 through 75 at offset 76. A temporary intent is
synced, linked to `RESTORE.intent`, removed by its temporary name, and followed
by a directory sync before log changes begin.

If restore stops after publishing its intent, the engine requires recovery and
rejects further operations. On the next open, log recovery and index replay occur
first. The engine validates the intent and snapshot, then resumes the restore by
comparing the current live state with the snapshot. Already applied changes are
skipped. Open returns a writable handle only after the target state is complete,
the intent has been removed, and the directory has been synced. A failure at any
step returns no handle. A corrupt snapshot or intent fails closed.

The intent is not removed until all required log records have been synced. This
ordering makes a retry safe after an interrupted process or I/O error. It also
prevents a later successful write from being overwritten by an old restore intent.
An intent left by a completed restore can be replayed without adding records.

This contract covers process exits and injected write or sync failures. Operating
system crash durability is a separate validation milestone.
