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

StallTrace traces the kernel-level blocking chain end-to-end and classifies every link with explicit evidence (`OBSERVED`, `CORRELATED`, `INFERRED`, `UNKNOWN`) rather than inferring causation from temporal overlap.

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
- **Transaction-to-inode correlation (M2 Stage 1):** `fentry/fexit` on `journal_finish_inode_data_buffers` (with bounded `t_inode_list` inspection) and `ext4_journal_finish_inode_data_buffers` (capturing `fs_dev`, `txn_id`, `ino`, `inode_dev`, `wb_blkcg_id`, `wb_memcg_id`, `task_cgroup_id`).
- **ext4 BIO-to-inode mapping & cleanup (M2 Stage 2):** `fentry/ext4_io_submit` populates `bio_inode_map` keyed by `(struct bio *)` with monotonic `bio_seq`; `fentry/ext4_end_bio` cleans up both `active_throtl_bio` and `bio_inode_map` (verified `31/31` cleaned, `0` overwrites on loopback `ext4`).
- **`blk-throttle` queue lifecycle (M2 Stage 3):** `fentry/throtl_add_bio_tg`, `fexit/throtl_pop_queued` (filtering `sq->parent_sq != NULL`), and `fentry/blk_throtl_cancel_bios` track non-overlapping throttle intervals, hierarchical queueing, and `bio_seq`-checked stale-pointer invalidation.
- **Userspace correlation & reporting (M2 Stage 4):** Joins both ring buffers into per-transaction dependency chains without fabricating links when identifiers are missing.

---

## Experimental Results (Milestone 2, Stage 5)

Executed via [scripts/stage5-m2-final.sh](scripts/stage5-m2-final.sh) on Fedora 44 (`7.3.6-200.fc44.x86_64`), `/dev/loop2` (`7:2`), `ext4` with `-o nodelalloc`, cgroup v2 with `+io +memory`. Raw logs are preserved in [results/milestone-2/](results/milestone-2/).

| Condition | `fsync` p50 | `fsync` p95 | `fsync` max |
|---|---:|---:|---:|
| Baseline | `1.104 ms` | `1.402 ms` | `1.416 ms` |
| Throttled concurrent writeback (`wbps=524288`) | `1.395 ms` | `2153.077 ms` | `12146.119 ms` |
| Throttled idle (negative control) | `1.182 ms` | `1.319 ms` | `1.416 ms` |

**Dynamic removal (`wbps=524288 → max` mid-run):**
- **Before removal (`n=2`):** `p50=906.600 ms`, `max=4644.596 ms`.
- **After removal (`n=28`):** `p50=1.230 ms`, `p95=1.453 ms`, `max=1.513 ms`.
- *Sample-size limitation:* Only 2 `fsync()` calls completed prior to the 6-second removal point because those calls stalled across the intervention window.

**Key tracing observations:**
- **Throttled condition:** `96` mapped throttle-group enqueues and `96` matching TG pops (`32` top-level pops filtered out via `sq->parent_sq != NULL`); individual queue-wait intervals reached `p95=12175.813 ms`, `max=14425.339 ms`.
- **Integrity:** `0` dropped BPF events, `0` unknown events, `0` map failures, `0` overwrites, `0` unmatched pops, `0` stale reuses across all 4 conditions (`stale_cleaned == bio_submits` in every run).
- **Cross-cgroup chains:** `2` `COMPLETE_CROSS_CGROUP` chains in the throttled condition (`tid=2, 3`) and `3` in dynamic removal (`tid=2, 3, 4`).
- **Writeback attribution:** Creating `b.dat` inside `appB` produced exact `wb_blkcg == bio_blkcg == CG_B_ID` attribution on 100% of observed `INO_B` writeback BIOs (`33/33` baseline, `33/33` throttled, `34/34` dynamic removal).
- *Note:* Cumulative `throtl_sum` in raw correlator logs sums residence across parallel BIOs and is **not** wall-clock stall duration; use individual queue intervals and measured `fsync()` latency.

---

## Limitations

- Validated on a single Fedora 44 kernel (`7.3.6-200.fc44.x86_64`) and loopback `ext4` device (`/dev/loop2`, `7:2`).
- `-o nodelalloc` was required to observe `INO_B` in `commit_transaction->t_inode_list` for this workload; under default `delalloc`, delayed allocation deferred inode filing out of the tested write transactions.
- Other kernels, filesystem options, device mapper, RAID, LUKS, and physical NVMe/HDD devices have not yet been validated.
- Dynamic-removal pre-intervention sample size was `n=2`.
- Controlled intervention and exact identifier correlation support the hypothesis for this scenario, without claiming a universal kernel-level causal law.
- Raw `jbd2_inode->i_flags` values (e.g., `0x6`) are not semantically labeled as `JI_WAIT_DATA` without verifying exact bit definitions against the extracted Fedora kernel source.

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
