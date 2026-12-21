# ForgeKV System Architecture

## Overview

ForgeKV is a versioned key-value storage engine planned in C++20 for the CS 4760 Senior Project at Plymouth State University. The approved scope includes persistent binary storage, in-memory indexing, checksums, crash recovery, local snapshots, command-line and interactive terminal interfaces, and three-node Raft consensus. The design below is proposed; these components are not yet implemented or validated.

## Architectural Components

| Component | Responsibility |
| --- | --- |
| Storage engine | Persistent PUT, GET, and DELETE operations |
| Record codec | Binary record encoding, decoding, bounds validation, and checksums |
| In-memory index | References to the latest valid records for each key |
| Recovery manager | Log replay, index reconstruction, and interrupted write handling |
| Snapshot manager | Create, compare, and restore local saved states without discarding history |
| CLI | Database commands and local snapshot management |
| TUI | Browse keys and snapshots; display memory usage, storage size, and operation speed |
| Raft consensus | Leader election, durable term and vote, log replication, and majority commits |
| Network layer | Communication and message validation between local cluster nodes |
| Testing and benchmarking | Correctness, recovery, consensus, and performance evaluation |

## Logical Architecture

```mermaid
flowchart TD
    CLI[Command Line Interface] --> API[ForgeKV Core API]
    TUI[Terminal User Interface] --> API
    API -->|Standalone operations| STORE[Storage Engine]
    API -->|Standalone snapshots only| SNAP[Snapshot Manager]
    SNAP --> STORE
    API -->|Cluster writes| RAFT[Raft Consensus]
    RAFT <--> NET[Network Layer]
    RAFT --> RLOG[Persistent Raft Log and Metadata]
    RAFT -->|Committed operations| STORE
    STORE --> INDEX[In-Memory Index]
    STORE --> CODEC[Record Codec]
    STORE --> LOG[Persistent Storage Log]
    RECOVERY[Recovery Manager] --> CODEC
    RECOVERY --> LOG
    RECOVERY --> INDEX
```

## Storage and Recovery

The storage engine appends records to a custom binary log. The in-memory index identifies the latest valid value for each key. DELETE operations append tombstones instead of overwriting historical records. Checksums detect accidental corruption; they do not provide cryptographic authentication.

Recovery reconstructs state from intact records and handles incomplete writes and damaged records according to the forthcoming recovery specification. The specification must define record layout, byte order, size limits, synchronization, acknowledgement rules, and corruption handling before implementation. A successful durable write must meet the documented persistence guarantees.

## Snapshot Architecture

Snapshots preserve saved database states and support creation, comparison, and restoration without discarding history. Snapshot management is available only in standalone mode. Cluster snapshot restoration is unsupported; the cluster API must reject it so a local restore cannot bypass consensus or make nodes diverge. Network snapshot transfer is excluded.

## Raft Consensus Architecture

```mermaid
flowchart TD
    CLIENT[Client] --> N1[Node 1: Leader]
    N1 <--> N2[Node 2: Follower]
    N1 <--> N3[Node 3: Follower]
    N2 <--> N3
    N1 --> P1[Independent Persistent State]
    N2 --> P2[Independent Persistent State]
    N3 --> P3[Independent Persistent State]
```

The leader role can change. The cluster consists of three local processes with fixed membership, separate persistent state, and a majority quorum of two nodes. ForgeKV implements its own Raft behavior. NuRaft, braft, and etcd/raft serve as design and testing references.

The consensus layer must support leader election, heartbeats, persistent term and vote state, log consistency, replication of PUT and DELETE, and ordered application of committed operations. Majority replication is subject to Raft's term-based commit rules. The design must prevent a minority from committing new writes and preserve acknowledged writes after leader loss within the documented crash and network-disconnection failure model.

The Raft log and storage log have distinct responsibilities. The storage-to-Raft interface must define ordered and restart-safe application, recovery reconciliation, and acknowledgement timing. Cluster GET operations must be served by the leader after a Raft read barrier confirms leadership and the local state machine has applied all preceding committed entries. The detailed read protocol belongs in the cluster specification; follower reads are unsupported. Uncommitted operations must not become visible through the replicated state machine.

## Terminal Interface

The terminal interface provides key browsing, snapshot browsing, memory usage, storage utilization, and operation performance metrics. Standalone and cluster operations must respect their respective execution boundaries.

## Approved Project Boundaries

- Fixed membership of three local processes.
- Cluster replication of PUT and DELETE only; snapshot management demonstrated locally.
- No transparent client failover or automatic retries.
- No dynamic membership, multi-site deployment, or network snapshot transfer.
- Crash and network-disconnection failures, not malicious-node fault tolerance.

ForgeKV is experimental and is not currently suitable for storing real API keys, passwords, or other secrets. Production credential protection is not an established guarantee or an explicit required deliverable in the approved proposal.

## Implementation Status

This document describes the proposed technical architecture aligned with the approved project. Week 1 specifications define the [record format](../design/record-format.md), [storage engine](../design/storage-engine.md), [durability and recovery](../design/durability.md), and [storage-to-Raft interface](../design/storage-raft-interface.md). Network message formats remain to be specified. The existing foundation experiment validates development infrastructure, not the storage engine or Raft implementation.
