# AGENTS.md — StallTrace Engineering Guide

This document defines the persistent engineering rules, architecture, roadmap, and verification standards for **StallTrace**. All contributors and coding agents must follow these rules in every session.

---

## 1. Project Purpose

**StallTrace** investigates causal root-cause tracing of `ext4` `fsync()`/`fdatasync()` stalls under cgroup v2 I/O throttling using eBPF.

The target scenario:
- Two applications share an `ext4` filesystem.
- **Application A** is latency-sensitive and frequently calls `fsync()` or `fdatasync()`.
- **Application B** performs heavy buffered writes and is throttled via cgroup v2 I/O controls (e.g., `io.max`).
- Application A's `fsync()` can stall when the JBD2 journal commit path waits for data writeback delayed by Application B's I/O throttling.

Our contribution is **not** discovering this mechanism; it is building a diagnostic tool that identifies and explains the kernel-level blocking chain for a specific slow `fsync()`, strictly distinguishing **direct observations** from **inferred relationships** and never presenting temporal correlation as proven causation.

---

## 2. Technology Choices

- **Language:** C (userspace and eBPF programs)
- **eBPF Library:** `libbpf` (with `vmlinux.h` and CO-RE where practical)
- **Operating System:** Linux
- **Filesystem / Journal:** `ext4` / `JBD2`
- **Resource Control:** `cgroup v2`
- **Build System:** `Make`

Kernel BTF and the actual kernel interfaces available on the target machine must be inspected before writing instrumentation.

---

## 3. Intended Architecture

StallTrace consists of five modular components:

1. **A. Application-side tracing**
   - Capture `fsync()`/`fdatasync()` entry and exit, PID/TID, process and cgroup identity, filesystem/device info, transaction ID (where available), wait duration, and return status.
2. **B. JBD2 transaction tracing**
   - Trace transaction lifecycles (`jbd2_start_commit`, `jbd2_commit_locking`, `jbd2_commit_flushing`, `jbd2_commit_logging`, `jbd2_end_commit`, `jbd2_run_stats`, etc.) and associate `fsync()` callers with the transactions they wait on.
3. **C. Inode writeback wait tracing**
   - Instrument the journal commit path's inode data-buffer wait functions to identify which inode the journal thread waits on, wait duration, filesystem/device, and writeback cgroup ownership (where supported).
4. **D. Cgroup and block-layer tracing**
   - Observe cgroup v2 I/O controls, writeback ownership/accounting, block request issue/completion, and `blk-throttle` queueing and dispatch paths.
   - Distinguish ordinary device congestion from actual cgroup I/O throttling (high submit-to-issue latency alone is not proof of throttling).
5. **E. Userspace correlation**
   - Join events by device, journal transaction ID, inode identity, PID/TID, cgroup identity, and timestamps.
   - Model 1-to-many relationships (one transaction can serve multiple waiting `fsync()` callers and wait on multiple inodes).
   - Output a **per-transaction diagnostic report** with an evidence ledger—not a dashboard.

---

## 4. Coding Standards

- Keep the codebase modular, clean, and maintainable in standard C.
- Check and propagate all errors explicitly; **never silently suppress errors**.
- Handle missing events and BPF ring-buffer drops explicitly (track drop counters and report incomplete traces).
- Do not build a web UI or dashboard.
- Do not add unrelated features or speculative abstractions.
- Document kernel-version dependencies and fragile attachment points directly in code comments and `docs/research-notes.md`.
- Explain significant architectural decisions before implementing them.
- Preserve existing files and comments unless there is a clear, documented reason to change them.

---

## 5. Kernel Instrumentation Rules

1. **Never invent** kernel functions, tracepoints, structure fields, or APIs.
2. **Verify** every instrumentation target against actual kernel BTF (`/sys/kernel/btf/vmlinux` or module BTF), tracefs, or kernel source before using it.
3. **Do not assume CO-RE** solves function renames, inlining, or signature changes across kernel versions. Always check `fentry`/`fexit` and `kprobe` targets on the active kernel.
4. **Do not introduce kernel patches** unless the architecture is explicitly reconsidered with the user.
5. **Distinguish evidence levels** in all analysis and reporting:
   - `OBSERVED`: Directly captured by an eBPF probe/tracepoint with matching identifiers.
   - `INFERRED`: Derived by joining/correlating observed events with explicit assumptions.
   - `NOT CHECKED`: Not instrumented, unavailable, or dropped (e.g., ring-buffer loss or missing privilege).
6. Never manufacture confidence scores or claim causality without sufficient evidence.

---

## 6. Safety Restrictions

- **Never** run destructive filesystem, mount, cgroup, or system configuration commands without explicit user approval.
- **Never** install packages or modify kernel/system settings without asking first.
- Preflight and environment inspection scripts must remain strictly read-only and must not require `sudo` for basic checks (clearly reporting privileged checks as unavailable when unprivileged).
- Do not overwrite existing work without inspecting it first.

---

## 7. Development Roadmap & Definition of Done

Milestones must be completed in order. A milestone is **not** complete until its pass criteria are demonstrated.

### Milestone 0 — Environment and Feasibility
- **Scope:** Inspect kernel version, config, BTF, tracepoints, `jbd2_complete_transaction` / `ext4_fc_commit` attachability, toolchain (`clang`, `llvm`, `bpftool`, `libbpf`, headers), cgroup v2, and ext4 availability.
- **Done when:** `scripts/check-env.sh` runs cleanly without modifying the system, `docs/research-notes.md` records verified vs. unverified interfaces, and Milestone 1 feasibility is assessed.

### Milestone 1 — `fsync`-to-JBD2 Transaction Correlation
- **Scope:** Trace `ext4_sync_file`, `jbd2_complete_transaction`, `ext4_fc_commit` (where applicable), and relevant JBD2 tracepoints. Capture caller identity, transaction ID, Fast Commit vs. full JBD2 path, wait duration, and whether the transaction was already committed.
- **Done when:** Controlled `fsync()` operations are reliably associated with their JBD2 transaction events, and unmatched, already-committed, or ambiguous cases are explicitly reported.

### Milestone 2 — Transaction Waiter Fan-Out
- **Scope:** Build a transaction-oriented event model supporting multiple concurrent `fsync()` waiters, multiple inode waits, and full transaction lifecycle tracking.
- **Done when:** Concurrent `fsync()` callers sharing a transaction are accurately grouped under that transaction without cross-talk or dropped waiter attribution.

### Milestone 3 — Journal-Thread Blocking Analysis
- **Scope:** Instrument the journal commit path's inode data-wait functions to identify which inode waits consume the journal thread's time; evaluate off-CPU stack sampling if needed.
- **Done when:** Slow transaction commits are attributed to specific inode writeback waits with measured durations.

### Milestone 4 — Cgroup Attribution and Throttling
- **Scope:** Identify writeback cgroup ownership and directly observe `blk-throttle` queueing and dispatch to separate device service latency, block queueing, cgroup throttling, CPU scheduling delays, and journal contention.
- **Done when:** Throttled writeback delays are directly distinguished from unthrottled device congestion.

### Milestone 5 — Controlled Experimental Validation
- **Scope:** Build Application A (WAL + frequent `fsync`) and Application B (heavy buffered writes) in separate cgroup v2 hierarchies on shared ext4, and run the full experiment suite (A alone, A+unthrottled B, A+throttled B, dynamic `io.max` removal, separate filesystems on same physical device, variance runs, concurrent callers).
- **Done when:** Experiments are reproducible and results are recorded in `docs/experiments.md`.

### Milestone 6 — Diagnostic Report
- **Scope:** Produce per-transaction diagnostic reports with an explicit evidence ledger (`OBSERVED`, `INFERRED`, `NOT CHECKED`).
- **Done when:** Reports accurately explain observed stalls, flag gaps/drops, and never claim unproven causality.
