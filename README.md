# StallTrace

**Causal root-cause tracing of ext4 `fsync()` stalls under cgroup v2 I/O throttling using eBPF.**

StallTrace investigates cross-cgroup dependencies behind `ext4` `fsync()`/`fdatasync()` tail-latency stalls on shared filesystems—strictly distinguishing direct kernel observations from correlated and inferred relationships.

> [!NOTE]
> **Status:** **Milestone 1** (`fsync`-to-JBD2 correlation) and **Milestone 2** (cross-cgroup transaction → inode → BIO → `blk-throttle` chain instrumentation and Stage 5 controlled validation) are **complete and frozen** on Fedora 44 Workstation (`7.3.6-200.fc44.x86_64`, loopback `ext4`, `-o nodelalloc`).

---

## Problem Statement

When two applications share an `ext4` filesystem:
- **Application A** (Cgroup A) is latency-sensitive and frequently calls `fsync()` or `fdatasync()`.
- **Application B** (Cgroup B) performs buffered writes and is throttled via cgroup v2 `io.max`.

**Hypothesis:** Cgroup I/O throttling of Application B's competing writeback can delay JBD2 transaction completion when B's inode participates in the committing transaction, thereby increasing Application A's `fsync()` latency.

StallTrace traces the kernel-level blocking chain end-to-end and classifies every link with explicit evidence (`OBSERVED`, `CORRELATED`, `INFERRED`, `AMBIGUOUS`, `UNKNOWN`) rather than inferring causation from temporal overlap.

---

## Architecture

StallTrace pairs the frozen **Milestone 1** BPF skeleton (`src/bpf/fsync_jbd2.bpf.c`) with the **Milestone 2** BPF skeleton (`src/bpf/m2_causality.bpf.c`) and correlates both ring buffers in userspace (`build/stalltrace_m2`).

```mermaid
flowchart LR
    A["ext4_sync_file<br/>(fentry/fexit)"] --> B["jbd2_complete_transaction<br/>(fentry/fexit) &amp; ext4_fc_commit"]
    B --> C["JBD2 Lifecycle<br/>(tp_btf/jbd2_*)"]
    C --> D["journal_finish_inode_data_buffers<br/>&amp; ext4_journal_finish_inode_data_buffers"]
    D --> E["ext4_io_submit<br/>(bio_inode_map + bio_seq)"]
    E --> F["throtl_add_bio_tg<br/>&amp; throtl_pop_queued (parent_sq != NULL)"]
    F --> G["ext4_end_bio<br/>(map cleanup)"]
    G --> H["Userspace Correlator<br/>(correlator.c + correlator_m2.c)"]
```

- **ext4 `fsync` & JBD2 lifecycle (M1, frozen):** `fentry/fexit` on `ext4_sync_file`, `jbd2_complete_transaction`, `ext4_fc_commit`, plus `tp_btf/jbd2_{start_commit,commit_locking,commit_flushing,commit_logging,end_commit,run_stats}`.
- **Transaction-to-inode correlation (M2 Stage 1):** `fentry/fexit` on `journal_finish_inode_data_buffers` (with bounded `t_inode_list` inspection) and `ext4_journal_finish_inode_data_buffers` (capturing `fs_dev`, `txn_id`, `ino`, `inode_dev`, `wb_blkcg_id`, `wb_memcg_id`, `task_cgroup_id`, raw `i_flags`, `i_dirty_start_page`, `i_dirty_end_page`, and exact `start_ns`/`end_ns`).
- **ext4 BIO-to-inode mapping & cleanup (M2 Stage 2):** `fentry/ext4_io_submit` populates `bio_inode_map` keyed by `(struct bio *)` with monotonic `bio_seq`; `fentry/ext4_end_bio` cleans up both `active_throtl_bio` and `bio_inode_map`.
- **`blk-throttle` queue lifecycle (M2 Stage 3):** `fentry/throtl_add_bio_tg`, `fexit/throtl_pop_queued` (filtering `sq->parent_sq != NULL`), and `fentry/blk_throtl_cancel_bios` track non-overlapping throttle intervals, hierarchical queueing, and `bio_seq`-checked stale-pointer invalidation.
- **Userspace correlation & reporting (M2 Stage 4):** Enforces wait-interval temporal bounds and overlap checks, deduplicates within each transaction, reconciles run-wide unique/shared/unassigned BIO and throttle-interval counts, and classifies multi-transaction overlapping events as `AMBIGUOUS_OVERLAP`.

---

## Experimental Results (Milestone 2, Stage 5 — Final Frozen Run)

Executed via [scripts/stage5-m2-final.sh](scripts/stage5-m2-final.sh) on Fedora 44 (`7.3.6-200.fc44.x86_64`), `/dev/loop2` (`7:2`), `ext4` with `-o nodelalloc`, cgroup v2 with `+io +memory`. The final reconciled run is archived in-repo at [results/milestone-2-final/](results/milestone-2-final/) (copied from `/tmp/stalltrace-m2-s5/`); earlier pre-reconciliation raw logs remain in [results/milestone-2/](results/milestone-2/).

Percentiles use nearest-rank index rounding down to an observed sample: `vals[((len(vals) - 1) * p) // 100]`.

| Condition | `fsync` p50 | `fsync` p95 | `fsync` max | Unique BIOs (`uniq/shared/unassigned`) | Unique Throttle Intervals (`uniq/shared/unassigned`) | Chains |
|---|---:|---:|---:|---|---|---|
| Baseline | `1.390 ms` | `1.773 ms` | `1.841 ms` | `54` (`0 / 0 / 54`) | `0` (`0 / 0 / 0`) | `partial=20` |
| Throttled (`wbps=524288`) | `1.635 ms` | `2146.126 ms` | `12154.124 ms` | `54` (`14 / 18 / 22`) | `96` (`68 / 18 / 10`) | `ambiguous_overlap=2, partial=18` |
| Throttled idle (negative control) | `1.209 ms` | `1.409 ms` | `1.487 ms` | `21` (`0 / 0 / 21`) | `0` (`0 / 0 / 0`) | `partial=20` |
| Dynamic remove — Before (`n=2`) | *(values: `951.653 ms`, `4634.533 ms`)* | — | — | `63` (`14 / 18 / 31`) | `96` (`78 / 18 / 0`) | `ambiguous_overlap=2, partial=28` |
| Dynamic remove — After (`n=28`) | `1.345 ms` | `1.784 ms` | `2.115 ms` | — | — | — |

**Dirty-range growth vs. throttle-predicted wait (`throttled`, `wbps=524288` = 512 KiB/s):**

| Transaction | Dirty range (`pages`) | New data | Predicted wait at 512 KiB/s | Observed `ino=14` wait |
|---|---:|---:|---:|---:|
| `tid=2` | `[0, 128)` | `512 KiB` | `1.0 s` | `0.95 s` (`945.830 ms`) |
| `tid=3` | `[0, 1728)` | `6.25 MiB` | `12.5 s` | `12.15 s` (`12152.551 ms`) |
| `tid=4` | `[0, 2048)` | `1.25 MiB` | `2.5 s` | `2.50 s` (`2495.319 ms`) |

**Key tracing observations:**
- **Throttled condition:** `96` mapped throttle-group enqueues and `96` matching TG pops across 3 hierarchical cgroup levels (`32` each at leaf, parent, and root; `32` top-level pops filtered out via `sq->parent_sq != NULL`).
- **Integrity:** `0` dropped BPF events, `0` unknown events, `0` map failures, `0` overwrites, `0` unmatched pops, `0` stale reuses across all 4 conditions (`stale_cleaned == bio_submits` in every run).
- **Reconciliation & ambiguity:** Both `tid=2` and `tid=3` in `throttled` and `dynamic_remove` show cross-cgroup wait-overlapping writeback/throttle intervals on `INO_B=14`, and are explicitly classified `AMBIGUOUS_OVERLAP` because 18 BIOs/intervals overlap both transactions.
- **Writeback attribution:** Creating `b.dat` inside `appB` produced exact `wb_blkcg == bio_blkcg == CG_B_ID` attribution on 100% of observed `INO_B` writeback BIOs (`34/34` baseline, `34/34` throttled, `33/33` dynamic removal).
- *Note:* `total_throtl_ns` and `total_overlap_ns` sum across parallel BIOs and hierarchical levels; they are **not** wall-clock stall duration.

---

## Limitations

- Validated on a single Fedora 44 kernel (`7.3.6-200.fc44.x86_64`) and loopback `ext4` device (`/dev/loop2`, `7:2`); do not generalize to all `ext4` configurations or physical devices.
- `-o nodelalloc` was required to observe `INO_B` in `commit_transaction->t_inode_list` for this workload; under default `delalloc`, delayed allocation deferred inode filing out of the tested write transactions.
- Other kernels, filesystem options, device mapper, RAID, LUKS, and physical NVMe/HDD devices have not yet been validated.
- Dynamic-removal pre-intervention sample size was `n=2`.
- **Inherited-commit stalls are not attributed:** Stalls inherited from a preceding committing transaction are reported as `PARTIAL_MISSING_LINKS` and not attributed. In `throttled.log`, App A's `2145.661 ms` `fsync()` awaited `tid=5` (`seq_in=3, seq_out=5`), which itself committed in `0.807 ms` (`ino=13` wait `0.005 ms`) only after `tid=4` (which contained only App B's `ino=14`, `2495.319 ms`, `waiters=0`) finished. Because `correlator_m2_print_end_to_end()` skips transactions with `num_waiters == 0`, `tid=4` and its 10 tail throttle intervals remain unassigned.
- **M1 runtime evidence:** Milestone 1 Stage B Fast Commit enabled/disabled runtime behavior is **not backed by saved logs** in this repository (scripts are present in `scripts/stage-b-m1.sh` and `scripts/stage-b-no-fc.sh`).
- **No direct BIO-to-transaction ownership:** `ext4_journal_finish_inode_data_buffers()` waits on inode folio writeback rather than transaction-tagged `struct bio *` pointers. Multi-transaction overlapping BIOs/intervals are classified `AMBIGUOUS_OVERLAP`.
- **Kernel header note:** `jbd2_inode` bit definitions (`JI_COMMIT_RUNNING=0x1`, `JI_WRITE_DATA=0x2`, `JI_WAIT_DATA=0x4`) and dirty-page semantics (`i_dirty_start_page` inclusive, `i_dirty_end_page` exclusive) were inspected in installed `/usr/src/kernels/7.3.10-200.fc44.x86_64/include/linux/jbd2.h` (the `7.3.6` header package is not installed on this host, though running `7.3.6` BTF confirms the identical `struct jbd2_inode` fields). Flags are emitted raw rather than hardcoded in BPF.

---

## Reproducibility Guide

### Prerequisites
- Linux host with BTF (`/sys/kernel/btf/vmlinux`) and `ext4` support (validated on Fedora 44, kernel `7.3.6-200.fc44.x86_64`).
- Toolchain: `clang`, `gcc`, `make`, `bpftool`, `pkg-config`, `libbpf` headers, `libelf`, `zlib`, `python3`, `util-linux` (`losetup`, `lsblk`, `mount`).
- Unified `cgroup v2` mounted at `/sys/fs/cgroup` with both `io` and `memory` controllers available.
- `sudo` privileges for loading eBPF programs, creating temporary loopback mounts, and managing temporary cgroups.

### Build & Unit Tests
```bash
make check    # Read-only environment preflight (scripts/check-env.sh)
make clean
make build    # Builds vmlinux.h, BPF objects/skeletons, stalltrace, stalltrace_m2, fsync_bench
make test     # Runs Milestone 1 and Milestone 2 userspace correlator unit tests
```

### Run Stage 5 Experiment (Privileged Host)
```bash
./scripts/stage5-m2-final.sh
```
- Logs and latency CSVs are written to `/tmp/stalltrace-m2-s5/` (override with `OUT_DIR`).
- Optional overrides: `WBPS_LIMIT`, `B_WRITE_MB`, `A_ITERS`, `D_A_ITERS`, `D_REMOVE_AFTER`, `ST_DURATION`.
- **Safety & cleanup:** Uses dedicated temporary loopback `ext4` images and a temporary cgroup v2 subtree under `/sys/fs/cgroup/stalltrace-m2-s5-$$`. An `EXIT` trap unmounts, detaches the loop device, stops `stalltrace_m2`, and removes temporary cgroups and directories even on failure.

---

## Milestone Status

- **Milestone 0 — Environment and Feasibility:** Complete.
- **Milestone 1 — `fsync`-to-JBD2 Transaction Correlation:** Complete and frozen.
- **Milestone 2 — Cross-Cgroup I/O Causality Instrumentation & Validation:** Complete and frozen (`results/milestone-2/`).
- **Further Work:** Multi-kernel/physical-device validation, `delalloc` writeback attribution studies, and report ergonomics.
