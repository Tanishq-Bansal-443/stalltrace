# StallTrace Kernel Research Notes

This document records kernel interfaces, tracepoints, and functions relevant to StallTrace on the target machine (`7.3.6-200.fc44.x86_64`), strictly separating **verified facts** observed via `scripts/check-env.sh` and `/proc/kallsyms` from **unverified interfaces** (`TODO: VERIFY AGAINST TARGET KERNEL`).

---

## 1. Environment Baseline (Verified)

Observed on **2026-12-16**:
- **Kernel:** `7.3.6-200.fc44.x86_64` (`x86_64`)
- **BTF:** `/sys/kernel/btf/vmlinux` is present and readable (`7,030,257` bytes).
- **cgroup v2:** `/sys/fs/cgroup` is `cgroup2fs` with `io` controller enabled.
- **ext4:** Listed in `/proc/filesystems` (no active `ext4` mounts in `/proc/mounts`).
- **Access limitations:** `bpftool` is not installed; `tracefs` (`/sys/kernel/tracing/events`, `/sys/kernel/debug/tracing/events`) and kernel config files are unreadable as an unprivileged user (`uid=1000`).

---

## 2. `ext4` `fsync` Path

- **Verified in `/proc/kallsyms`:**
  - `ext4_sync_file`
  - `ext4_fc_commit`
  - `__tracepoint_ext4_sync_file_enter`, `__tracepoint_ext4_sync_file_exit`, `__tracepoint_ext4_sync_fs`
  - `__tracepoint_ext4_fc_commit_start`, `__tracepoint_ext4_fc_commit_stop`, `__tracepoint_ext4_fc_stats`
- **TODO: VERIFY AGAINST TARGET KERNEL:**
  - Exact parameter signatures and `fentry`/`fexit` attachability of `ext4_sync_file` and `ext4_fc_commit` in `/sys/kernel/btf/vmlinux` (requires `bpftool`).
  - Field layouts of `ext4_sync_file_enter`, `ext4_sync_file_exit`, `ext4_fc_commit_start`, `ext4_fc_commit_stop` in `tracefs` / BTF.
  - Syscall tracepoints (`syscalls/sys_enter_fsync`, `sys_exit_fsync`, `sys_enter_fdatasync`, `sys_exit_fdatasync`) — do not appear as `__tracepoint_*` symbols in `/proc/kallsyms`; require `tracefs` inspection with privileges.

---

## 3. JBD2 Transaction Lifecycle

- **Verified in `/proc/kallsyms`:**
  - `jbd2_complete_transaction`
  - `jbd2_journal_commit_transaction`
  - `__tracepoint_jbd2_start_commit`
  - `__tracepoint_jbd2_commit_locking`
  - `__tracepoint_jbd2_commit_flushing`
  - `__tracepoint_jbd2_commit_logging`
  - `__tracepoint_jbd2_end_commit`
  - `__tracepoint_jbd2_run_stats`
  - `__tracepoint_jbd2_handle_start`, `__tracepoint_jbd2_handle_stats`
- **TODO: VERIFY AGAINST TARGET KERNEL:**
  - Exact parameter signature and `fentry`/`fexit` attachability of `jbd2_complete_transaction` in `/sys/kernel/btf/vmlinux`.
  - Exact return semantics of `jbd2_complete_transaction` (e.g., whether `0` vs. `1` indicates whether a wait/commit occurred vs. already committed).
  - Tracepoint argument schemas for all `jbd2_*` tracepoints (device `dev_t`, transaction ID `tid`, stats fields).

---

## 4. Journal-Thread Inode Data Waits

- **Verified in `/proc/kallsyms`:**
  - `jbd2_journal_finish_inode_data_buffers` (`T`)
  - `journal_finish_inode_data_buffers` (`t`)
  - `ext4_journal_submit_inode_data_buffers` (`t`)
  - `ext4_journal_finish_inode_data_buffers` (`t`)
  - `__tracepoint_jbd2_submit_inode_data`
  - `__tracepoint_jbd2_lock_buffer_stall`
- **Not found in `/proc/kallsyms`:**
  - `journal_submit_inode_data_buffers` (likely inlined into `jbd2_journal_commit_transaction` or refactored).
- **TODO: VERIFY AGAINST TARGET KERNEL:**
  - Whether `jbd2_journal_finish_inode_data_buffers` and `jbd2_submit_inode_data` are present in BTF `FUNC` / `btf_trace_*` and expose `struct jbd2_inode` / `struct inode` / `dev_t` / `ino`.
  - Whether off-CPU stack sampling of the `jbd2` kernel thread is needed to capture waits not covered by those two hooks.

---

## 5. `cgroup` Writeback Ownership

- **Verified:**
  - Unified `cgroup v2` is active at `/sys/fs/cgroup` with the `io` controller enabled.
  - `__tracepoint_writeback_single_inode`, `__tracepoint_writeback_wait`, `__tracepoint_writeback_dirty_folio` are present in `/proc/kallsyms`.
- **TODO: VERIFY AGAINST TARGET KERNEL:**
  - `CONFIG_CGROUP_WRITEBACK` status in kernel config.
  - Exact struct fields on `struct inode` (`i_wb`), `struct bdi_writeback`, `struct folio`, and `struct bio` (`bi_blkg` / `bi_css`) in `/sys/kernel/btf/vmlinux`.

---

## 6. `blk-throttle` Internals

- **Verified in `/proc/kallsyms`:**
  - `__blk_throtl_bio` is present.
  - `blk_throtl_bio` is **not** present as a symbol (wrapper likely inlined).
  - `__tracepoint_block_rq_issue`, `__tracepoint_block_rq_complete`, `__tracepoint_block_rq_insert`, `__tracepoint_block_rq_requeue` are present.
- **TODO: VERIFY AGAINST TARGET KERNEL:**
  - `CONFIG_BLK_CGROUP` and `CONFIG_BLK_DEV_THROTTLING` status in kernel config.
  - Exact `blk-throttle` queueing, timer/dispatch, and wait functions in kernel `7.3.6` BTF (e.g., `__blk_throtl_bio`, `blk_throtl_dispatch_work_fn`, `tg_may_dispatch`, etc.).

---

## 7. Relevant Tracepoints Summary

| Category | Tracepoint | `/proc/kallsyms` | Schema (`tracefs` / BTF) |
|---|---|---|---|
| syscalls | `sys_enter_fsync`, `sys_exit_fsync`, `sys_enter_fdatasync`, `sys_exit_fdatasync` | N/A (syscall TPs) | `TODO: VERIFY AGAINST TARGET KERNEL` |
| ext4 | `ext4_sync_file_enter`, `ext4_sync_file_exit`, `ext4_fc_commit_start`, `ext4_fc_commit_stop` | Present | `TODO: VERIFY AGAINST TARGET KERNEL` |
| jbd2 | `jbd2_start_commit`, `jbd2_commit_locking`, `jbd2_commit_flushing`, `jbd2_commit_logging`, `jbd2_end_commit`, `jbd2_run_stats`, `jbd2_submit_inode_data`, `jbd2_lock_buffer_stall` | Present | `TODO: VERIFY AGAINST TARGET KERNEL` |
| writeback | `writeback_single_inode`, `writeback_wait`, `writeback_dirty_folio` | Present | `TODO: VERIFY AGAINST TARGET KERNEL` |
| block | `block_rq_issue`, `block_rq_complete`, `block_rq_insert`, `block_rq_requeue` | Present | `TODO: VERIFY AGAINST TARGET KERNEL` |

---

## 8. Relevant Kernel Functions Summary

| Function | `/proc/kallsyms` | BTF `FUNC` & `fentry`/`fexit` |
|---|---|---|
| `ext4_sync_file` | Present | `TODO: VERIFY AGAINST TARGET KERNEL` |
| `jbd2_complete_transaction` | Present | `TODO: VERIFY AGAINST TARGET KERNEL` |
| `ext4_fc_commit` | Present | `TODO: VERIFY AGAINST TARGET KERNEL` |
| `jbd2_journal_commit_transaction` | Present | `TODO: VERIFY AGAINST TARGET KERNEL` |
| `jbd2_journal_finish_inode_data_buffers` | Present | `TODO: VERIFY AGAINST TARGET KERNEL` |
| `journal_submit_inode_data_buffers` | Not found | `TODO: VERIFY AGAINST TARGET KERNEL` (check inlining) |
| `__blk_throtl_bio` | Present | `TODO: VERIFY AGAINST TARGET KERNEL` |

---

## 9. Kernel-Version Compatibility

- **Primary target:** `7.3.6-200.fc44.x86_64`.
- **Compatibility policy:**
  - Prefer stable tracepoints (`jbd2_*`, `ext4_sync_file_*`, `block_rq_*`) over internal function probes where they provide the needed fields.
  - For internal functions (`jbd2_complete_transaction`, `ext4_fc_commit`, `__blk_throtl_bio`), do **not** assume CO-RE handles renames, inlining, or signature changes across kernel versions. Document the verified kernel version directly above every probe.
