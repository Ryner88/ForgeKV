# Storage-to-Raft Interface Specification

Status: proposed implementation contract for Week 1. This describes the three-node, fixed-membership local cluster; it is not yet implemented.

## Separation of responsibilities

Raft owns leader election, term and vote state, the replicated Raft log, commitment, and the read barrier. Storage owns the append-only state-machine log, checksum validation, replay, and the key index. Client PUT and DELETE enter through Raft in cluster mode. Direct standalone writes and snapshot restoration are rejected on a cluster database. The two logs have distinct files and durability rules.

## Entry and application contract

Raft log indexes start at 1 and remain contiguous. Every committed Raft entry has exactly one corresponding storage record with its sequence equal to that index. Entry types are PUT, DELETE, and an internal BARRIER with no key or value. BARRIER changes no key; it lets a new leader commit an entry in its own term before serving linearizable reads. The [record format](record-format.md) includes the corresponding internal record type. Fixed membership means no configuration-change entries are needed in this project.

The Raft layer calls `apply_committed(index, term, operation)` in increasing index order only after the entry is committed. Storage verifies `index == last_applied + 1`, validates the operation, appends and syncs the matching storage record, then advances its visible state and returns the applied index. An index already applied is accepted only after its stored type and payload are checked against the durable Raft entry; a mismatch is corruption. An index gap fails. A BARRIER advances the applied index without changing the key index.

Only committed entries may reach this interface. A follower's uncommitted Raft entries remain invisible even if they are present in its Raft log. The leader responds to a client write after the entry is committed under Raft's current-term rule and its own `apply_committed` call succeeds. A lost response may lead to a retry; exactly-once client semantics are outside this phase.

## Restart reconciliation

Before serving requests, recover and validate the storage log, then compare every applied storage record by index, type, key, and value with the corresponding durable Raft log entry. The Raft log must contain every applied index; a missing or different entry fails startup. The highest valid storage sequence is `last_applied`. A durable applied record proves that index was committed locally, so local commitment cannot be reconstructed below `last_applied`. Any later Raft entries may still be uncommitted and must not be applied until Raft establishes commitment. The fixed-membership project does not compact the Raft log or transfer snapshots, so the entries needed for this comparison remain available.

If a crash occurs after storage sync but before Raft records the application result, replay finds the durable storage record and the duplicate call verifies it without appending again. If a crash occurs before storage sync, recovery either retains a complete valid record or truncates an incomplete tail as defined in [durability.md](durability.md); application then resumes from the recovered index. Corruption or a mismatch stops the node rather than inventing state.

## Cluster reads

Only the leader serves GET. Before a response, it must have committed an entry in its current term, confirm leadership with a quorum-based Raft read barrier, and wait until local `last_applied` reaches the barrier's committed index. It then reads the storage index. A leader that cannot confirm a quorum returns an unavailable error. Followers do not serve GET, and there is no transparent client failover or automatic retry.

## Required tests

Test duplicate application, out-of-order and mismatched entries, crash boundaries around storage sync, persisted vote and term, leader loss after acknowledgement, follower catch-up, loss of quorum, rejection of cluster snapshot restore, and a read attempted before the leader applies a committed entry. The cluster remains three local processes with separate persistent directories.
