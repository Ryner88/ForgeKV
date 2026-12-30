# Durability and Crash Recovery Specification

Status: standalone log replay, incomplete-tail recovery, and damaged-record rejection are implemented and tested with process exits and injected I/O failures. Operating-system crash tests and the Raft guarantees remain planned.

## Failure model and guarantee

This design covers process crashes, operating-system crashes, and network disconnections on local processes. It assumes the filesystem and storage device honor successful sync calls; it does not promise survival of device failure, malicious modification, or a filesystem that lies about persistence. A successful standalone PUT or DELETE survives a crash and is visible after reopening. A successful cluster write meets the separate Raft conditions below.

## Standalone write path

1. Validate the request and reserve the next sequence while holding the single-writer lock.
2. Encode the complete frame, including CRC32C, and append it using writes that handle short writes and interruptions.
3. Call `fdatasync` on the storage log and check its return value. If the database directory was newly created, sync its parent directory. On first creation of the log or a rename needed to publish metadata, sync the database directory before acknowledging.
4. Publish the validated record to the in-memory index, then return success.

A successful C++ stream flush or a successful `write` alone does not meet this guarantee. If any write or sync fails, return an I/O error, stop accepting further writes on that open handle, and require recovery before reuse. The caller must treat a failed or interrupted operation as indeterminate: a complete record may have reached durable storage before the response was lost. Blind retries are not promised to be exactly once.

## Recovery and corruption

Open under the exclusive database lock. Replay only complete, valid frames in sequence order. If fewer than 36 final bytes remain, or a valid complete header declares a payload extending beyond EOF, truncate to the last valid frame and sync that truncation before accepting new writes. Validate a complete header, including its header CRC, fields, and sequence, before treating a short payload as an incomplete tail. This is safe only because the write path never acknowledges before syncing a complete frame. A bad header CRC, frame CRC, invalid field, unsupported version, or wrong sequence is corruption, even at the tail: fail open rather than guessing which history to discard. Corruption in the middle likewise fails open. Preserve the damaged file for diagnosis; no automatic magic-byte resynchronization or repair is allowed.

Every standalone open calls `fdatasync` on the log after validation and any required truncation, before returning a writable handle. A prior process may have exited or received a sync error after the file length changed. Even an empty log needs this check. If the sync fails, open returns an I/O error and no handle. Scans on an open handle remain read-only.

A crash can leave a complete, valid record that was not acknowledged. Recovery retains and exposes it. The API and tests must explicitly allow this outcome for interrupted calls. A crash between a successful sync and index publication also recovers the record by replay.

## Raft persistence and acknowledgement

Each node durably records every term or vote change before sending a RequestVote or replying to any RPC whose response relies on the new state, including AppendEntries and vote responses. It durably appends Raft log entries before reporting AppendEntries success for them. A leader must sync its own entry before counting itself toward a majority or acknowledging its client. If Raft log or metadata files are newly created, sync their containing directory before sending a response or acknowledgement that relies on them. A leader acknowledges a client write only after Raft's term-based majority commit rule is met and the leader has applied and synced the corresponding storage record. A follower may acknowledge replication before it has applied the entry to its storage log; it must apply committed entries in order before serving any permitted read.

A majority of durable Raft logs protects an acknowledged write against loss of one node within this failure model. A minority cannot acknowledge new writes. The storage log and Raft log are separate; [storage-to-Raft-interface.md](storage-raft-interface.md) specifies idempotent application and restart reconciliation. Initial file creation, atomic metadata replacement, and parent-directory sync must be covered by crash tests on the target Linux filesystem.

## Validation plan

Inject failures before and after append, after partial writes, before and after `fdatasync`, before index publication, and during tail truncation. Reopen after each failure and compare the recovered state to the allowed outcomes above. Test disk-full and sync errors explicitly. Record the actual filesystem and free space used for crash tests; WSL storage capacity alone does not prove sync semantics.
