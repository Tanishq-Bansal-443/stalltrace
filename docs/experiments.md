# StallTrace Experimental Plan

All experiments are designed to validate causal attribution under controlled, reproducible conditions.

> [!IMPORTANT]
> Do **not** run destructive filesystem, mount, or cgroup configuration commands without explicit user approval. Populate result tables only after running actual, verified experiments.

---

## 1. Workloads

- **Application A (Latency-Sensitive WAL):**
  - Performs small sequential writes (e.g., 4 KiB) followed immediately by `fsync()` or `fdatasync()`.
  - Runs in its own dedicated cgroup v2 (e.g., `stalltrace-a.slice` or `app_a`), with **no** `io.max` throttling.
- **Application B (Background Buffered Writer):**
  - Performs heavy buffered writes (e.g., large sequential or multi-file `write()` calls without `fsync()`).
  - Runs in a separate cgroup v2 (`app_b`), with configurable `io.max` bandwidth/IOPS limits.

Both workloads target a controlled `ext4` filesystem (e.g., a dedicated partition, LVM volume, or loop-backed test image—never an unapproved system mount).

---

## 2. Measurement Requirements

For every experimental run, record:
1. **Environment metadata:** Kernel version, CPU count, storage device model/scheduler, `ext4` mount options (including `fast_commit` status), `io.max` settings.
2. **Application A metrics:** `fsync()`/`fdatasync()` latency distribution (min, p50, p95, p99, max), throughput, error count.
3. **StallTrace output:** Per-transaction diagnostic reports, ring-buffer drop counts, unmatched/ambiguous `fsync()` counts, and evidence classifications (`OBSERVED`, `INFERRED`, `NOT CHECKED`).
4. **Repetitions:** Repeat each experiment across multiple runs (minimum 3 runs per condition) to measure variance.

---

## 3. Experiment Suite

### Experiment 1 — Baseline: Application A Alone
- **Setup:** Only Application A runs on the `ext4` filesystem.
- **Purpose:** Establish baseline `fsync()` latency and verify StallTrace observes clean Fast Commit / JBD2 commits with zero cross-cgroup interference.
- **Pass criteria:** No false-positive cgroup throttling attribution; `fsync()`-to-transaction correlation rate > 99% (or all exceptions explicitly explained).
- **Results:** *(Pending)*

### Experiment 2 — Interference Without Throttling: A + Unthrottled B
- **Setup:** Application A and Application B run concurrently on the same `ext4` filesystem; Application B has **no** `io.max` limit.
- **Purpose:** Distinguish ordinary device contention / writeback load from cgroup I/O throttling.
- **Pass criteria:** Even if `fsync()` latency rises due to shared device contention, StallTrace must **not** attribute the delay to `blk-throttle` when no throttling occurred.
- **Results:** *(Pending)*

### Experiment 3 — Interference With Throttling: A + Throttled B
- **Setup:** Application A and Application B share the `ext4` filesystem; Application B is restricted with `io.max` (e.g., low `wbps`).
- **Purpose:** Reproduce the target stall mechanism and verify end-to-end causal chain attribution:
  `App A fsync()` -> `JBD2 txn commit` -> `inode data wait` -> `App B dirty inode/writeback` -> `blk-throttle delay`.
- **Pass criteria:** Slow `fsync()` operations are linked to the blocking JBD2 transaction, the delayed inode(s), and observed `blk-throttle` queueing/dispatch in Application B's cgroup.
- **Results:** *(Pending)*

### Experiment 4 — Dynamic Throttle Removal
- **Setup:** Start Experiment 3 (`A + throttled B`), then remove `io.max` on Application B mid-run.
- **Purpose:** Verify temporal responsiveness and confirm that StallTrace stops reporting `blk-throttle` as the active root cause once the limit is lifted.
- **Pass criteria:** Diagnostic reports reflect the transition from throttled stalls to unthrottled operation within the next transaction window.
- **Results:** *(Pending)*

### Experiment 5 — Isolation Test: Separate Filesystems on Same Physical Device
- **Setup:** Application A and Application B write to **separate** `ext4` filesystems (separate JBD2 journals) backed by the same physical block device, with `io.max` applied to B.
- **Purpose:** Verify that StallTrace does not falsely blame JBD2 journal coupling when journals are separate, and correctly isolates any remaining physical device contention.
- **Pass criteria:** Zero cross-journal transaction correlation between A and B.
- **Results:** *(Pending)*

### Experiment 6 — Variance and Reproducibility
- **Setup:** Repeat Experiments 1, 2, and 3 across multiple runs under identical parameters.
- **Purpose:** Quantify run-to-run variance in p50/p99 `fsync()` latency and StallTrace attribution stability.
- **Pass criteria:** Attribution conclusions remain consistent across runs; variance metrics are documented.
- **Results:** *(Pending)*

### Experiment 7 — Concurrent `fsync()` Callers
- **Setup:** Multiple Application A worker threads/processes concurrently call `fsync()` on the same `ext4` filesystem alongside throttled Application B.
- **Purpose:** Validate Milestone 2 fan-out modeling (multiple `fsync()` callers blocked on a single JBD2 transaction).
- **Pass criteria:** All concurrent waiters sharing a transaction are grouped under that transaction without misattribution or lost waiter records.
- **Results:** *(Pending)*
