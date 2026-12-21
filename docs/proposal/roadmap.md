# ForgeKV Development Roadmap

## Project Information

Course: CS 4760 Senior Project
Institution: Plymouth State University
Semester: Spring 2027
Project status: Approved
Early development: Authorized
Official timeline: 12 weeks

## Pre-Semester Preparation

- Complete development infrastructure.
- Review binary record formats.
- Study crash recovery and durability.
- Review snapshot management.
- Study Raft consensus.
- Define storage and consensus boundaries.

## Week 1: Technical Specification

Define the binary record layout, durability rules,
and storage-to-Raft interface.

See the [Week 1 design specifications](../design/record-format.md)
for the record format and linked storage contracts.

## Week 2: Persistent Storage

Implement PUT and GET using an append-only binary log.
Validate both operations through automated tests.

## Week 3: Indexing and Integrity

Implement the in-memory index, DELETE operations,
checksum validation, and persistence tests.

## Week 4: Crash Recovery

Implement log replay, interrupted write handling,
and damaged record detection.

## Week 5: Snapshot Management

Implement snapshot creation, comparison, and
restoration without discarding historical records.

Validate all three operations through automated tests.

## Week 6: Terminal Interface and Networking

Implement and test command-line database and local
snapshot commands. Implement terminal browsing of
keys and snapshots.
Define network messages and fixed three-node
cluster configuration.

## Week 7: Raft Leader Election

Implement leader election and persistence of
Raft term and vote state across restarts.

## Week 8: Raft Log Replication

Implement replication of PUT and DELETE operations.
Apply committed entries in order according to
Raft majority commit rules. Implement leader-only
cluster GET with a Raft read barrier.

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
not change the approved academic requirements.

Additional development time will be used for
testing, reliability improvements, documentation,
and consensus validation.
