# StallTrace Architecture

## 1. Problem Statement

When two applications share an `ext4` filesystem, a latency-sensitive writer (**Application A**, calling `fsync()`/`fdatasync()`) can experience severe tail-latency stalls caused by a background buffered-write workload (**Application B**) that is throttled by cgroup v2 I/O limits (e.g., `io.max`).

The goal of **StallTrace** is not to rediscover this interaction, but to **trace and explain the exact kernel-level blocking chain** for a specific slow `fsync()` operation, producing a per-transaction diagnostic report with an explicit evidence ledger (`OBSERVED`, `INFERRED`, `NOT CHECKED`).

---

## 2. Five-Component Architecture

```
+-------------------------------------------------------------------------+
|                        Userspace Correlator (E)                         |
|  - Joins events by (dev, tid, ino, pid/tid, cgroup_id, timestamps)      |
|  - Models 1-to-many: 1 txn <-> N fsync waiters <-> M inode data waits   |
|  - Tracks ring-buffer drops & missing events                            |
|  - Emits per-transaction diagnostic report + evidence ledger            |
+-------------------------------------------------------------------------+
        ^                       ^                       ^
        | BPF Ring Buffer       | BPF Ring Buffer       | BPF Ring Buffer
+-------+-------+       +-------+-------+       +-------+-------+
| App Tracing   |       | JBD2 & Inode  |       | Cgroup &      |
| (A)           |       | Wait Tracing  |       | Block Tracing |
|               |       | (B, C)        |       | (D)           |
| - fsync/      |       | - jbd2_*      |       | - writeback   |
|   fdatasync   |       |   lifecycle   |       |   cgroup      |
| - ext4_sync_  |       | - txn waiters |       |   ownership   |
|   file        |       | - inode data  |       | - blk_rq_*    |
| - ext4_fc_    |       |   wait path   |       | - blk-throtl  |
|   commit      |       |               |       |   queue/disp  |
+---------------+       +---------------+       +---------------+
```

### A. Application-Side Tracing
Captures `fsync()` / `fdatasync()` entry and exit, `PID`/`TID`, process name, cgroup ID, target device/inode, transaction ID (`tid_t`) where available, wait duration, and return status. Distinguishes Fast Commit (`ext4_fc_commit`) from the standard JBD2 commit path (`jbd2_complete_transaction`), as well as no-op `fsync()` calls that do not wait on a transaction.

### B. JBD2 Transaction Tracing
Tracks the lifecycle of each JBD2 transaction on a journal device:
- Commit start (`jbd2_start_commit`)
- Locking (`jbd2_commit_locking`)
- Flushing data buffers (`jbd2_commit_flushing`)
- Logging metadata (`jbd2_commit_logging`)
- Commit completion (`jbd2_end_commit`, `jbd2_run_stats`)

Associates each waiting `fsync()` caller with the specific `(dev, tid)` it waited for.

### C. Inode Writeback Wait Tracing
Instruments the journal commit thread (`jbd2/sdX-8` or equivalent) during the data-flushing phase to capture:
- Which inode (`ino`, `dev`) the journal thread is waiting on.
- Duration of the inode data-buffer wait.
- Writeback cgroup ownership of that inode/folio where kernel interfaces expose it.

### D. Cgroup and Block-Layer Tracing
Observes cgroup v2 I/O controls, writeback accounting, block request issue/completion (`block_rq_issue`, `block_rq_complete`), and `blk-throttle` queueing/dispatch paths.

**Critical distinction:** High submit-to-issue latency on a `bio` or `request` is **not** proof of cgroup throttling. StallTrace must directly observe `blk-throttle` queueing/dispatch or timer-driven delay to separate:
1. Cgroup I/O throttling (`blk-throtl`)
2. Ordinary device congestion / queue depth
3. Hardware device service latency
4. CPU scheduling delays
5. Journal lock / commit contention

### E. Userspace Correlation
Joins eBPF ring-buffer events into a transaction-centric model and emits a per-transaction diagnostic report. Every claim in the report is tagged as `OBSERVED`, `INFERRED`, or `NOT CHECKED`.

---

## 3. The Event Correlation Problem

Correlating an application's `fsync()` stall to another cgroup's `io.max` throttling is non-trivial because control crosses multiple kernel contexts:

1. **Many-to-One & One-to-Many Fan-Out:**
   - Multiple concurrent `fsync()` callers (different PIDs/TIDs) can block on the **same** JBD2 transaction ID (`tid`).
   - A single JBD2 transaction can wait on **multiple** dirty inodes during `jbd2_commit_flushing` (including inodes dirtied by Application B, not Application A).
2. **Thread Context Handoff:**
   - Application A blocks in `jbd2_complete_transaction()` in its own task context.
   - The actual data-buffer waiting and submission happens in the **JBD2 kernel thread** (`kjournald2` / `jbd2/...`).
   - Background writeback or `blk-throttle` dispatch may happen in **per-bdi flusher threads** (`kworker/u...`) or **softirq/kblockd** contexts.
3. **Fast Commit & Already-Committed Transactions:**
   - Not every `fsync()` triggers a new JBD2 transaction.
   - If the target transaction is already committed, `jbd2_complete_transaction()` returns immediately without blocking.
   - When `ext4` Fast Commit is enabled and eligible, `ext4_fc_commit()` bypasses the full JBD2 transaction commit path.
4. **Ring-Buffer Loss & Ordering:**
   - High-frequency block/writeback events can overflow eBPF ring buffers if not filtered or sized carefully.
   - Events from different CPUs may arrive slightly out of timestamp order; userspace must sort/window by monotonic kernel timestamps (`bpf_ktime_get_ns()`) and explicitly flag any dropped events.

---

## 4. Known Technical Uncertainties

1. **Kernel 7.3.6 Symbol & Signature Verification:**
   - On the target machine (`7.3.6-200.fc44.x86_64`), `bpftool` is not yet installed and `tracefs` is unreadable without elevated privileges. Exact `fentry`/`fexit` parameter signatures and tracepoint field layouts must be verified against BTF/tracefs before coding probes.
2. **Inode Data-Wait Function Inlining:**
   - `/proc/kallsyms` shows `journal_finish_inode_data_buffers` and `ext4_journal_submit_inode_data_buffers`, while `journal_submit_inode_data_buffers` is not present as a standalone symbol (likely inlined into `jbd2_journal_commit_transaction` or renamed). Milestone 3 will need to verify whether `jbd2_submit_inode_data` tracepoint + `journal_finish_inode_data_buffers` suffice.
3. **`blk-throttle` Instrumentation Points:**
   - `/proc/kallsyms` shows `__blk_throtl_bio` rather than `blk_throtl_bio`. How `blk-throtl` exposes queue/dispatch/wait-time in kernel 7.3.6 needs BTF inspection in Milestone 4.
4. **Writeback Cgroup Attribution:**
   - Attributing a specific `bio` or dirty folio waited on by JBD2 back to Application B's cgroup v2 ID depends on `cgroup_writeback` state (`inode->i_wb` / `folio` memcg/blkcg association) and must be verified against actual kernel struct layouts in BTF.
