# ForgeKV System Architecture

## Overview

ForgeKV is a versioned key-value storage engine
implemented in C++20.

The system combines persistent binary storage,
in-memory indexing, crash recovery, snapshots,
terminal interfaces, and three-node Raft consensus.

## Architectural Components

### Storage Engine

Responsible for PUT, GET, and DELETE operations
using a custom append-only binary log.

### Record Serialization

Responsible for binary record encoding, decoding,
format validation, and checksums.

### In-Memory Index

Maintains references to the latest valid records
for efficient key lookups.

### Recovery Manager

Reconstructs database state through log replay,
detects damaged records, and handles interrupted
writes according to defined recovery rules.

### Snapshot Manager

Creates, compares, and restores saved database
states without discarding historical records.

Snapshot operations are local to the storage engine.

### Command-Line Interface

Provides commands for database operations,
inspection, and snapshot management.

### Terminal User Interface

Provides interactive key browsing, snapshot
inspection, memory usage, storage utilization,
and operation performance metrics.

### Raft Consensus

Implements leader election, persistent term and vote
state, log replication, and majority commits across
three local ForgeKV processes.

Only committed PUT and DELETE operations are applied
to the replicated state machine in cluster mode.

### Network Layer

Handles communication between cluster nodes,
message serialization, and connection failures.

### Testing and Benchmarking

Validates storage correctness, recovery behavior,
snapshot functionality, consensus correctness,
and system performance.

## Logical Architecture

```mermaid
flowchart TD
    CLI[Command Line Interface]
    TUI[Terminal User Interface]
    API[ForgeKV Core API]
    SNAP[Snapshot Manager]
    RAFT[Raft Consensus]
    NET[Network Layer]
    STORE[Storage Engine]
    INDEX[In-Memory Index]
    CODEC[Record Serialization]
    RECOVERY[Recovery Manager]
    LOG[Persistent Binary Log]
    RLOG[Persistent Raft Log and Metadata]

    CLI --> API
    TUI --> API
    API --> SNAP
    API -->|Standalone Mode| STORE
    API -->|Cluster Writes| RAFT
    SNAP --> STORE
    RAFT <--> NET
    RAFT --> RLOG
    RAFT -->|Committed Operations| STORE
    STORE --> INDEX
    STORE --> CODEC
    STORE --> LOG
    RECOVERY --> CODEC
    RECOVERY --> LOG
    RECOVERY --> INDEX

## 3. Architecture overview

<box border radius="lg" padding={3}>
  <svg viewBox="0 0 360 410" width="100%">
    {#each [
      [8,5,166,38,"CLI","#2563eb"],
      [186,5,166,38,"TUI","#2563eb"],
      [65,65,230,38,"ForgeKV Core API","#2563eb"],
      [8,130,166,42,"Snapshot Manager","#64748b"],
      [186,130,166,42,"Raft Consensus","#8b5cf6"],
      [186,195,166,38,"Network Layer","#8b5cf6"],
      [8,195,166,38,"Storage Engine","#0d9488"],
      [8,260,166,38,"In-Memory Index","#0d9488"],
      [186,260,166,38,"Record Serialization","#0d9488"],
      [8,325,166,38,"Recovery Manager","#0d9488"],
      [186,325,166,38,"Persistent Storage","#64748b"]
    ] as n}
      <rect x={n[0]} y={n[1]} width={n[2]} height={n[3]} rx="5" fill={n[5]} fillOpacity=".09" stroke={n[5]} strokeOpacity=".8"/>
      <text x={n[0]+n[2]/2} y={n[1]+n[3]/2+4} fontSize="11" fontWeight="600" textAnchor="middle" fill="currentColor">{n[4]}</text>
    {/each}
    <g stroke="currentColor" opacity=".5" strokeWidth="1.3" fill="none">
      <path d="M91 43 V54 H180 V65 M269 43 V54 H180"/>
      <path d="M180 103 V116 H91 V130 M180 116 H269 V130"/>
      <path d="M91 172 V195 M269 172 V195 M186 151 H180 V214 H174"/>
      <path d="M65 103 H2 V214 H8"/>
      <path d="M91 233 V260 M91 246 H269 V260"/>
      <path d="M91 298 V325 M269 298 V325 M174 344 H186"/>
    </g>
    <rect x="50" y="382" width="260" height="24" rx="5" stroke="#64748b" fill="#64748b" fillOpacity=".06"/>
    <text x="180" y="397" textAnchor="middle" fontSize="10" fill="currentColor">C++20 · Linux · Three Local Nodes</text>
  </svg>
  <caption>Proposed modular architecture aligned with the approved project.</caption>
</box>

## 4. Create the approved development roadmap

```bash
cat > docs/proposal/roadmap.md <<'EOF'
# ForgeKV Development Roadmap

## Project Information

Course: CS 4760 Senior Project

Institution: Plymouth State University

Semester: Spring 2027

Project status: Approved

Early development: Authorized

Official development timeline: 12 weeks

## Pre-Semester Preparation

- Complete development infrastructure.
- Review binary record formats.
- Study crash recovery and durability.
- Review snapshot management.
- Study Raft consensus.
- Define storage and consensus boundaries.

## Week 1: Technical Specification

Define the binary record layout, durability rules,
and the interface between storage and Raft.

## Week 2: Persistent Storage

Implement PUT and GET using an append-only log.

Validate both operations through automated tests.

## Week 3: Indexing and Integrity

Implement the in-memory index, DELETE operations,
checksum validation, and persistence tests.

## Week 4: Crash Recovery

Implement log replay, interrupted write handling,
and damaged record detection.

## Week 5: Snapshot Management

Implement snapshot creation, comparison,
and restoration.

Validate all three operations through automated tests.

## Week 6: Terminal Interface and Networking

Implement terminal browsing of keys and snapshots.

Define network messages and three-node cluster
configuration.

## Week 7: Raft Leader Election

Implement leader election and persistence of
Raft term and vote state across restarts.

## Week 8: Raft Log Replication

Implement replication of PUT and DELETE operations.

Apply committed entries in order following
majority agreement under Raft commit rules.

## Week 9: Metrics and Failure Testing

Implement terminal performance metrics.

Test leader loss, follower catch-up, and loss
of quorum.

## Week 10: Benchmarking and Integration

Measure read performance, write performance,
storage overhead, and recovery time.

Complete storage and cluster integration testing.

## Week 11: Release Qualification

Complete the final test suite, documentation,
benchmark reporting, and demonstration rehearsal.

## Week 12: Final Delivery

Deliver the final software release, technical
report, and project demonstration.

## Early Development

Implementation may begin before the semester.

Early completion of individual milestones does
not change the official academic requirements.

Additional development time will be used for
testing, reliability improvements, documentation,
and consensus validation.
