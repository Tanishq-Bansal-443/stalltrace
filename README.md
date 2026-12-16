# StallTrace

**Causal root-cause tracing of ext4 fsync stalls under cgroup I/O throttling using eBPF.**

StallTrace is an experimental Linux systems project investigating cross-cgroup I/O interference on shared `ext4` filesystems.

> [!NOTE]
> **Experimental Status:** StallTrace is under active early development. Repository scaffolding and environment preflight are in place, **causal attribution is not yet implemented or validated**, and no tracing binaries exist yet.

---

## Problem Statement

When two applications share an `ext4` filesystem:
- **Application A** is latency-sensitive and frequently calls `fsync()` or `fdatasync()`.
- **Application B** performs heavy buffered writes and is restricted via cgroup v2 I/O bandwidth controls (such as `io.max`).

Application A's `fsync()` operations can experience unexpectedly high tail latency when the JBD2 journal commit path waits for inode data writeback that is delayed by Application B's cgroup I/O throttling. StallTrace's objective is to build a diagnostic tool that traces and explains the kernel-level blocking chain for a specific slow `fsync()`—strictly distinguishing direct observations from inferred relationships and never presenting temporal correlation as proven causation.

## Project Objectives

- Trace `fsync()` and `fdatasync()` operations and caller identity.
- Associate waiting processes with JBD2 transactions (or `ext4` Fast Commit paths).
- Investigate journal commit delays and inode data writeback waits.
- Attribute relevant writeback activity to cgroups.
- Observe block-layer queueing and `blk-throttle` dispatch to separate throttling from ordinary device congestion.
- Validate suspected interference through controlled, reproducible experiments.
- Emit per-transaction diagnostic reports with an explicit evidence ledger (`OBSERVED`, `INFERRED`, `NOT CHECKED`).

## High-Level Architecture

StallTrace is designed around five modular components (detailed in [docs/architecture.md](docs/architecture.md)):

1. **Application-side tracing:** `fsync()`/`fdatasync()` entry/exit, PID/TID, cgroup ID, target device/inode, wait duration, and return status.
2. **JBD2 transaction tracing:** Transaction lifecycle events (`jbd2_start_commit` through `jbd2_end_commit`) and waiter-to-transaction association.
3. **Inode writeback wait tracing:** Journal-thread data-buffer waits per inode and duration.
4. **Cgroup and block-layer tracing:** Writeback cgroup ownership, `blk-throttle` queueing/dispatch, and block request issue/completion.
5. **Userspace correlation:** Joining ring-buffer events by `(dev, tid, ino, pid/tid, cgroup_id, timestamp)` into a transaction-oriented model and diagnostic report.

## Technology Stack

- **Language:** C (eBPF and userspace)
- **eBPF Library:** `libbpf` (with `vmlinux.h` and CO-RE where practical)
- **Operating System:** Linux (initial target kernel: `7.3.6-200.fc44.x86_64`)
- **Filesystem / Journal:** `ext4` / `JBD2`
- **Resource Control:** `cgroup v2`
- **Build System:** `Make`

## Current Development Status

- **Milestone 0 (Environment and Feasibility):** Repository scaffolding, engineering rules ([AGENTS.md](AGENTS.md)), initial documentation, and read-only environment preflight ([scripts/check-env.sh](scripts/check-env.sh)) are in place.
- **Milestone 1+ (Tracing & Correlation):** Not yet implemented.

## Planned Milestones

1. **Milestone 0 — Environment and Feasibility:** Inspect kernel, BTF, tracepoints, toolchain, cgroup v2, and ext4 availability.
2. **Milestone 1 — `fsync`-to-JBD2 Transaction Correlation:** Correlate `fsync()` callers with JBD2 transactions and Fast Commit paths.
3. **Milestone 2 — Transaction Waiter Fan-Out:** Model multiple concurrent `fsync()` waiters and multiple inode waits per transaction.
4. **Milestone 3 — Journal-Thread Blocking Analysis:** Attribute slow commits to specific inode writeback waits.
5. **Milestone 4 — Cgroup Attribution and Throttling:** Separate `blk-throttle` delays from unthrottled device congestion.
6. **Milestone 5 — Controlled Experimental Validation:** Run the controlled workload suite documented in [docs/experiments.md](docs/experiments.md).
7. **Milestone 6 — Diagnostic Report:** Generate per-transaction reports with `OBSERVED` / `INFERRED` / `NOT CHECKED` evidence ledgers.
