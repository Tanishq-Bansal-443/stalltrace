# StallTrace Kernel Research Notes

This document records kernel interfaces, tracepoints, and functions relevant to StallTrace, strictly separating **verified facts** observed on the development machine from **hypotheses / unverified interfaces**.

---

## 1. Environment Baseline (Verified)

Observed via `scripts/check-env.sh` on **2026-12-16**:
- **Kernel:** `7.3.6-200.fc44.x86_64` (`x86_64`)
- **BTF:** `/sys/kernel/btf/vmlinux` is present and readable (`7,030,257` bytes). Separate `/sys/kernel/btf/ext4` and `/sys/kernel/btf/jbd2` files are not present (likely built into `vmlinux` or modules not loaded; `ext4` is listed in `/proc/filesystems`).
- **cgroup v2:** `/sys/fs/cgroup` is `cgroup2fs` with `io` controller enabled (`cpuset cpu io memory hugetlb pids rdma misc dmem`).
- **Toolchain gaps:** `clang`, `llc`, `llvm-strip`, `bpftool`, and `libbpf` (`libbpf-devel` / `/usr/include/bpf/libbpf.h`) are **not** currently installed. `gcc` (16.2.1), `make` (4.4.1), `pkg-config` (2.5.1), and `/usr/include/linux/bpf.h` are present.
- **Privileges:** Running unprivileged (`uid=1000`, `CapEff=0`, `NoNewPrivs=1`, `kernel.unprivileged_bpf_disabled=2`). `tracefs` (`/sys/kernel/tracing/events`, `/sys/kernel/debug/tracing/events`) and kernel config files are unreadable without elevated privileges.

---

## 2. Verified Kernel Symbols (`/proc/kallsyms`)

The following symbols were **directly observed** in `/proc/kallsyms` on `7.3.6-200.fc44.x86_64`.

### Kernel Functions (Milestone 1–4 Candidates)
| Symbol | Status in `/proc/kallsyms` | Notes |
|---|---|---|
| `ext4_sync_file` | Present | Milestone 1 entry/exit target |
| `jbd2_complete_transaction` | Present | Milestone 1 transaction wait target |
| `ext4_fc_commit` | Present | Milestone 1 Fast Commit target |
| `jbd2_journal_commit_transaction` | Present | Milestone 2/3 commit thread loop |
| `ext4_journal_submit_inode_data_buffers` | Present (`t`) | Local text symbol |
| `ext4_journal_finish_inode_data_buffers` | Present (`t`) | Local text symbol |
| `jbd2_journal_finish_inode_data_buffers` | Present (`T`) | Exported JBD2 function |
| `journal_finish_inode_data_buffers` | Present (`t`) | Local text symbol |
| `journal_submit_inode_data_buffers` | **Not found** | Likely inlined or renamed; see Unverified section |
| `__blk_throtl_bio` | Present | Milestone 4 `blk-throttle` candidate |
| `blk_throtl_bio` | **Not found** | Wrapper likely inlined into `__blk_throtl_bio` |

### Tracepoint Symbols (`__tracepoint_*` in `/proc/kallsyms`)
- **ext4 sync & fast commit:**
  - `ext4/ext4_sync_file_enter`, `ext4/ext4_sync_file_exit`, `ext4/ext4_sync_fs`
  - `ext4/ext4_fc_commit_start`, `ext4/ext4_fc_commit_stop`, `ext4/ext4_fc_stats`, `ext4/ext4_fc_lock_updates`
- **JBD2 transaction lifecycle:**
  - `jbd2/jbd2_start_commit`
  - `jbd2/jbd2_commit_locking`
  - `jbd2/jbd2_commit_flushing`
  - `jbd2/jbd2_commit_logging`
  - `jbd2/jbd2_end_commit`
  - `jbd2/jbd2_run_stats`
  - `jbd2/jbd2_submit_inode_data`
  - `jbd2/jbd2_lock_buffer_stall`
  - `jbd2/jbd2_handle_start`, `jbd2/jbd2_handle_stats`
- **Writeback & Block:**
  - `writeback/writeback_single_inode`, `writeback/writeback_wait`, `writeback/writeback_dirty_folio`
  - `block/block_rq_issue`, `block/block_rq_complete`, `block/block_rq_insert`, `block/block_rq_requeue`

---

## 3. Unverified Interfaces & Hypotheses (Require BTF / tracefs / Source Check)

The following **cannot** be claimed as verified yet because `bpftool` is not installed and `tracefs` is unreadable without privileges:

1. **Function Signatures & `fentry`/`fexit` Attachability:**
   - Presence in `/proc/kallsyms` does not guarantee a function is in BTF `FUNC` records or attachable via `fentry`/`fexit` (e.g., static/inlined or no-btf-func).
   - Must verify `ext4_sync_file`, `jbd2_complete_transaction`, `ext4_fc_commit`, and `__blk_throtl_bio` in `/sys/kernel/btf/vmlinux` using `bpftool btf dump`.
2. **Tracepoint Argument Layouts (`format` files):**
   - Exact field names and offsets for `jbd2_*`, `ext4_sync_file_*`, `ext4_fc_commit_*`, `block_rq_*`, and `writeback_*` must be read from `tracefs` or `BTF` (`btf_trace_*` typedefs).
3. **Syscall Tracepoints:**
   - `syscalls/sys_enter_fsync`, `syscalls/sys_exit_fsync`, `syscalls/sys_enter_fdatasync`, `syscalls/sys_exit_fdatasync` do not appear as `__tracepoint_*` symbols in `/proc/kallsyms` and must be verified via `tracefs` with privileges.
4. **Kernel Configuration Flags:**
   - `CONFIG_DEBUG_INFO_BTF`, `CONFIG_BLK_CGROUP`, `CONFIG_BLK_DEV_THROTTLING`, `CONFIG_CGROUP_WRITEBACK`, and `CONFIG_FUNCTION_TRACER` could not be read from `/proc/config.gz` or `/boot/config-*` unprivileged.
5. **Inode Data-Wait Path (Milestone 3):**
   - Hypothesis: `jbd2/jbd2_submit_inode_data` + `jbd2_journal_finish_inode_data_buffers` (or `ext4_journal_finish_inode_data_buffers`) cover the data-wait path even though `journal_submit_inode_data_buffers` is absent from `/proc/kallsyms`. Must be verified against kernel 7.3.6 source/BTF.
6. **Cgroup Writeback & `blk-throttle` Path (Milestone 4):**
   - Exact `blk-throttle` queueing/dispatch functions and `struct inode` / `struct folio` / `struct bio` cgroup fields must be verified in `vmlinux` BTF.
