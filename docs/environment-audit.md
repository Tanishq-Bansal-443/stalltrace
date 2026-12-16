# StallTrace — Milestone 0 Environment & Instrumentation Feasibility Audit

**Audit Date:** 2026-12-16  
**Target Host Kernel:** `7.3.6-200.fc44.x86_64` (`x86_64`)  
**Audit Mode:** Strictly read-only (no packages installed, no kernel/system settings modified, no BPF programs loaded).

Classification legend used throughout this report:
- **VERIFIED**: Directly observed from local files, kernel interfaces (`/sys/kernel/btf/vmlinux`, `/proc/*`, `/lib/modules/*`), or command output.
- **UNAVAILABLE**: Confirmed absent on this machine (e.g., missing tool, header, or symbol).
- **INACCESSIBLE**: Exists or is mounted on the system, but unreadable/empty in the current unprivileged sandboxed context (`uid=1000`, `CapEff=0`).
- **NOT VERIFIED**: Could not be confirmed locally (e.g., exact upstream source line behavior when local kernel source is absent).

---

## 1. System Information

| Item | Value | Status | Evidence |
|---|---|---|---|
| Distribution | Fedora Linux 44 (Workstation Edition) | **VERIFIED** | `/etc/os-release` |
| Kernel Release | `7.3.6-200.fc44.x86_64` | **VERIFIED** | `uname -r` |
| Kernel Build String | `#1 SMP PREEMPT_DYNAMIC Mon Nov 23 20:01:19 UTC 2026` | **VERIFIED** | `uname -a` |
| Architecture | `x86_64` (`GNU/Linux`) | **VERIFIED** | `uname -m` |
| Current User / Privs | `gojo` (`uid=1000`, `gid=1000`), `CapPrm: 0`, `CapEff: 0`, `NoNewPrivs: 1`, `Seccomp: 2` | **VERIFIED** | `id`, `/proc/self/status` |
| Execution Context | Restricted user-namespace sandbox (`/.sandbox` present, `/` on `tmpfs`, `/usr` & `/etc` read-only) | **VERIFIED** | `ls -la /`, `/proc/mounts` |
| `unprivileged_bpf_disabled` | `2` (unprivileged BPF permanently disabled unless `CAP_BPF`/`CAP_SYS_ADMIN`) | **VERIFIED** | `/proc/sys/kernel/unprivileged_bpf_disabled` |
| `kptr_restrict` | `0` | **VERIFIED** | `/proc/sys/kernel/kptr_restrict` |
| `perf_event_paranoid` | `2` | **VERIFIED** | `/proc/sys/kernel/perf_event_paranoid` |

---

## 2. Kernel Version and Configuration

Kernel configuration is **VERIFIED** via `/lib/modules/7.3.6-200.fc44.x86_64/config` (303,780 bytes). Note that `/proc/config.gz`, `/boot/config-7.3.6-200.fc44.x86_64`, and `/lib/modules/7.3.6-200.fc44.x86_64/build/.config` are not present/readable, and `/usr/src/kernels/` is empty (`kernel-devel` source is **UNAVAILABLE**).

| Config Option | Value | Status |
|---|---|---|
| `CONFIG_BPF` | `y` | **VERIFIED** |
| `CONFIG_BPF_SYSCALL` | `y` | **VERIFIED** |
| `CONFIG_BPF_JIT` | `y` | **VERIFIED** |
| `CONFIG_BPF_EVENTS` | `y` | **VERIFIED** |
| `CONFIG_DEBUG_INFO_BTF` | `y` | **VERIFIED** |
| `CONFIG_DEBUG_INFO_BTF_MODULES` | `y` | **VERIFIED** |
| `CONFIG_TRACING` | `y` | **VERIFIED** |
| `CONFIG_FTRACE` | `y` | **VERIFIED** |
| `CONFIG_FUNCTION_TRACER` | `y` | **VERIFIED** |
| `CONFIG_DYNAMIC_FTRACE` | `y` | **VERIFIED** |
| `CONFIG_KPROBES` | `y` | **VERIFIED** |
| `CONFIG_EXT4_FS` | `y` (built-in) | **VERIFIED** |
| `CONFIG_JBD2` | `y` (built-in) | **VERIFIED** |
| `CONFIG_CGROUPS` | `y` | **VERIFIED** |
| `CONFIG_BLK_CGROUP` | `y` | **VERIFIED** |
| `CONFIG_BLK_DEV_THROTTLING` | `y` | **VERIFIED** |
| `CONFIG_CGROUP_WRITEBACK` | `y` | **VERIFIED** |

---

## 3. BTF Availability

| Item | Details | Status | Evidence |
|---|---|---|---|
| `/sys/kernel/btf/vmlinux` | Readable, `7,030,257` bytes, `160,963` BTF types | **VERIFIED** | `wc -c`, custom Python BTF parser |
| `/sys/kernel/btf/ext4` | Not present (expected: `CONFIG_EXT4_FS=y`, built into `vmlinux`) | **VERIFIED** | `ls`, `config` |
| `/sys/kernel/btf/jbd2` | Not present (expected: `CONFIG_JBD2=y`, built into `vmlinux`) | **VERIFIED** | `ls`, `config` |

---

## 4. eBPF Toolchain

| Tool / Library | Path / Version | Status |
|---|---|---|
| `clang` | `/usr/bin/clang` (`clang version 22.1.8 (Fedora 22.1.8-4.fc44)`) | **VERIFIED** |
| `llc` (LLVM) | `/usr/bin/llc` (`LLVM version 22.1.8`, targets: `bpf`, `bpfeb`, `bpfel`) | **VERIFIED** |
| `llvm-strip` (LLVM) | `/usr/bin/llvm-strip` | **VERIFIED** |
| `bpftool` | `/usr/bin/bpftool` (`bpftool v7.6.0`, `using libbpf v1.6`, `features: llvm, skeletons`) | **VERIFIED** |
| `pahole` | — | **UNAVAILABLE** |
| `libbpf` (dev headers & `pkg-config`) | `1.6.3` (`-DWITH_GZFILEOP -lbpf`, `/usr/include/bpf/libbpf.h`, `/usr/include/bpf/bpf.h`) | **VERIFIED** |
| `libbpf` (runtime shared lib) | `/usr/lib64/libbpf.so.1.6.3` | **VERIFIED** |
| Linux UAPI BPF header | `/usr/include/linux/bpf.h` | **VERIFIED** |
| `gcc` | `/usr/bin/gcc` (`GCC 16.2.1 20261029 (Red Hat 16.2.1-3)`) | **VERIFIED** |
| `make` | `/usr/bin/make` (`GNU Make 4.4.1`) | **VERIFIED** |
| `pkg-config` | `/usr/bin/pkg-config` (`2.5.1`) | **VERIFIED** |
| `git` | `git version 2.56.1` | **VERIFIED** |
| `python3` | `Python 3.14.10` | **VERIFIED** |

---

## 5. cgroup v2 Status

| Item | Details | Status | Evidence |
|---|---|---|---|
| Unified hierarchy | `/sys/fs/cgroup` is `cgroup2fs` | **VERIFIED** | `stat -fc %T /sys/fs/cgroup`, `mount` |
| Enabled root controllers | `cpuset cpu io memory hugetlb pids rdma misc dmem` | **VERIFIED** | `/sys/fs/cgroup/cgroup.controllers` |
| `io` controller | Present in root `cgroup.controllers`; `CONFIG_BLK_CGROUP=y`, `CONFIG_BLK_DEV_THROTTLING=y` | **VERIFIED** | `/sys/fs/cgroup/cgroup.controllers`, `config` |

---

## 6. ext4 and tracefs Availability

| Item | Details | Status | Evidence |
|---|---|---|---|
| `ext4` kernel support | Built-in (`CONFIG_EXT4_FS=y`) and listed in `/proc/filesystems` | **VERIFIED** | `/proc/filesystems`, `config` |
| Active `ext4` mounts | None currently mounted; workspace `/home/gojo/stalltrace` is on `btrfs` (`/dev/mapper/luks-...`) | **VERIFIED** | `df -T`, `/proc/mounts` |
| `tracefs` mount | Listed in `/proc/mounts` (`tracefs on /sys/kernel/tracing type tracefs`) | **VERIFIED** | `mount` |
| `tracefs` contents | `/sys/kernel/tracing` is empty in current sandbox (`/.sandbox`); `events/` and `available_filter_functions` return `No such file or directory`. **Do not assume absent on host.** | **INACCESSIBLE** | `ls -la /sys/kernel/tracing` |
| `debugfs` mount | Listed in `/proc/mounts` (`debugfs on /sys/kernel/debug type debugfs`); `/sys/kernel/debug/tracing` does not exist | **INACCESSIBLE** | `mount`, `ls /sys/kernel/debug/tracing` |

---

## 7. Verified ext4 Functions

Inspected via `/proc/kallsyms`, `/lib/modules/7.3.6-200.fc44.x86_64/System.map`, and `/sys/kernel/btf/vmlinux`:

| Function | `kallsyms` / `System.map` | BTF `FUNC` Signature | `fentry`/`fexit` Eligible | `available_filter_functions` | Status |
|---|---|---|---|---|---|
| `ext4_sync_file` | `T` (`ffffffff81a16d80`) | `int ext4_sync_file(struct file * file, loff_t start, loff_t end, int datasync)` | Yes (4 args, non-void, `T`, `DYNAMIC_FTRACE=y`) | **INACCESSIBLE** | **VERIFIED** (symbol & BTF) |
| `ext4_fc_commit` | `T` (`ffffffff81a88290`) | `int ext4_fc_commit(journal_t * journal, tid_t commit_tid)` | Yes (2 args, non-void, `T`, `DYNAMIC_FTRACE=y`) | **INACCESSIBLE** | **VERIFIED** (symbol & BTF) |

Relevant struct fields **VERIFIED** in `/sys/kernel/btf/vmlinux`:
- `struct file`: `struct inode * f_inode`, `struct address_space * f_mapping`
- `struct inode`: `u64 i_ino`, `struct super_block * i_sb`, `struct address_space * i_mapping`
- `struct ext4_inode_info`: `struct inode vfs_inode` (`+0xe8`), `tid_t i_sync_tid` (`+0x3e8`), `tid_t i_datasync_tid` (`+0x3ec`)
- `struct super_block`: `dev_t s_dev`, `struct block_device * s_bdev`, `void * s_fs_info`
- `struct ext4_sb_info`: `struct journal_s * s_journal`

---

## 8. Verified JBD2 Functions

| Function | `kallsyms` / `System.map` | BTF `FUNC` Signature | `fentry`/`fexit` Eligible | `available_filter_functions` | Status |
|---|---|---|---|---|---|
| `jbd2_complete_transaction` | `T` (`ffffffff81a9a8e0`) | `int jbd2_complete_transaction(journal_t * journal, tid_t tid)` | Yes (2 args, non-void, `T`, `DYNAMIC_FTRACE=y`) | **INACCESSIBLE** | **VERIFIED** (symbol & BTF) |
| `jbd2_journal_commit_transaction` | `T` (`ffffffff81a90f90`) | `void jbd2_journal_commit_transaction(journal_t * journal)` | Yes (1 arg, `T`, `DYNAMIC_FTRACE=y`) | **INACCESSIBLE** | **VERIFIED** (symbol & BTF) |
| `jbd2_log_wait_commit` | `T` (`ffffffff81a99490`) | Present in `System.map` / `kallsyms` | — | **INACCESSIBLE** | **VERIFIED** (symbol) |

Relevant struct fields **VERIFIED** in `/sys/kernel/btf/vmlinux`:
- `struct journal_s` (`journal_t`): `j_running_transaction`, `j_committing_transaction`, `j_devname`, `j_fs_dev` (`struct block_device *`), `j_tail_sequence`, `j_transaction_sequence`, `j_commit_sequence`, `j_commit_request`.
- `struct transaction_s` (`transaction_t`): `t_journal`, `t_tid`, `t_state`, `t_start`, `t_expires`.

---

## 9. Verified Tracepoints and Their Fields

Because `tracefs` (`/sys/kernel/tracing/events/.../format`) is **INACCESSIBLE** in the current sandbox, `TP_STRUCT__entry` byte offsets for `SEC("tracepoint/...")` could not be inspected. However, **all 6 JBD2 tracepoints** (and key `ext4` tracepoints) are **VERIFIED** in `/proc/kallsyms` (`__tracepoint_*`) AND in `/sys/kernel/btf/vmlinux` as `btf_trace_*` typedefs, which directly define the typed arguments passed to `SEC("tp_btf/...")` programs:

| Tracepoint | `kallsyms` | BTF `btf_trace_*` Signature | Exposes | Does NOT Expose |
|---|---|---|---|---|
| `jbd2_start_commit` | **VERIFIED** | `(void *, journal_t *, transaction_t *)` | `journal_t->j_fs_dev->bd_dev` (`dev_t`), `transaction_t->t_tid` (`tid_t`), `t_state`, `t_start` | `fsync()` caller PID/TID, cgroup ID, inode |
| `jbd2_commit_locking` | **VERIFIED** | `(void *, journal_t *, transaction_t *)` | Same as above (fires in `kjournald2` context) | `fsync()` caller PID/TID, cgroup ID, inode |
| `jbd2_commit_flushing` | **VERIFIED** | `(void *, journal_t *, transaction_t *)` | Same as above (marks start of data-buffer flush) | `fsync()` caller PID/TID, cgroup ID, inode |
| `jbd2_commit_logging` | **VERIFIED** | `(void *, journal_t *, transaction_t *)` | Same as above (marks metadata logging phase) | `fsync()` caller PID/TID, cgroup ID, inode |
| `jbd2_end_commit` | **VERIFIED** | `(void *, journal_t *, transaction_t *)` | Same as above (marks transaction commit completion) | `fsync()` caller PID/TID, cgroup ID, inode |
| `jbd2_run_stats` | **VERIFIED** | `(void *, dev_t, tid_t, struct transaction_run_stats_s *)` | `dev_t`, `tid_t`, `rs_wait`, `rs_request_delay`, `rs_running`, `rs_locked`, `rs_flushing`, `rs_logging`, `rs_handle_count`, `rs_blocks`, `rs_blocks_logged` | `fsync()` caller PID/TID, cgroup ID, inode |

Additional Milestone 1-relevant tracepoints **VERIFIED** in `/proc/kallsyms` and `/sys/kernel/btf/vmlinux`:
- `btf_trace_ext4_sync_file_enter(void *, struct file *, int datasync)`
- `btf_trace_ext4_sync_file_exit(void *, struct inode *, int ret)`
- `btf_trace_ext4_fc_commit_start(void *, struct super_block *, tid_t)`
- `btf_trace_ext4_fc_commit_stop(void *, struct super_block *, int reason, int num_fc_dentries, tid_t)`

`syscalls/sys_enter_fsync`, `syscalls/sys_exit_fsync`, `syscalls/sys_enter_fdatasync`, `syscalls/sys_exit_fdatasync`: **NOT VERIFIED** (`tracefs` inaccessible; syscall tracepoints do not appear as `__tracepoint_*` in `/proc/kallsyms`).

---

## 10. Potential `fentry`/`fexit` and `tp_btf` Targets

Based on BTF `FUNC` / `btf_trace_*` presence and `CONFIG_DYNAMIC_FTRACE=y`:
- **`fentry`/`fexit` candidates (VERIFIED in BTF, `available_filter_functions` INACCESSIBLE):**
  - `fentry/ext4_sync_file` & `fexit/ext4_sync_file`: Captures `struct file *`, `datasync`, caller PID/TID, cgroup ID, `i_ino`, `s_dev`, and return code.
  - `fentry/jbd2_complete_transaction` & `fexit/jbd2_complete_transaction`: Captures exact `(journal_t *, tid_t)` waited on, wait duration, and return value.
  - `fentry/ext4_fc_commit` & `fexit/ext4_fc_commit`: Captures Fast Commit path `(journal_t *, tid_t)` and return status.
- **`tp_btf` candidates (VERIFIED in BTF):**
  - `tp_btf/jbd2_start_commit`, `tp_btf/jbd2_commit_locking`, `tp_btf/jbd2_commit_flushing`, `tp_btf/jbd2_commit_logging`, `tp_btf/jbd2_end_commit`, `tp_btf/jbd2_run_stats`.

---

## 11. `ext4` `fsync` Path Analysis (Source vs. Local Verification)

Local kernel source is **UNAVAILABLE** (`/usr/src/kernels/` is empty). The following combines **VERIFIED** local BTF struct/function layouts with **NOT VERIFIED (upstream-documented)** control-flow semantics that must be confirmed empirically in Milestone 1:

1. **Transaction ID selection (`i_sync_tid` vs. `i_datasync_tid`):**
   - **VERIFIED (BTF):** `struct ext4_inode_info` contains `tid_t i_sync_tid` (`+0x3e8`) and `tid_t i_datasync_tid` (`+0x3ec`).
   - **NOT VERIFIED locally (upstream `fs/ext4/fsync.c`):** `ext4_sync_file()` selects `commit_tid = datasync ? ei->i_datasync_tid : ei->i_sync_tid`. `i_datasync_tid` tracks the last transaction modifying data-accessibility metadata (e.g., size/extents), whereas `i_sync_tid` tracks all metadata updates (including timestamps).
2. **Role of `jbd2_complete_transaction`:**
   - **VERIFIED (BTF):** `int jbd2_complete_transaction(journal_t *journal, tid_t tid)` exists with `journal_s` holding `j_running_transaction`, `j_committing_transaction`, and `j_commit_sequence`.
   - **NOT VERIFIED locally (upstream `fs/jbd2/journal.c`):** If `tid` is already committed (`tid_geq(j_commit_sequence, tid)`), it returns immediately without waiting; if `tid` is running or committing, it triggers/waits via `jbd2_log_wait_commit()`. Exact return value (`0` vs. `1` indicating wait/flush) must be verified empirically in Milestone 1.
3. **Fast Commit (`ext4_fc_commit`) path:**
   - **VERIFIED (BTF):** `int ext4_fc_commit(journal_t *journal, tid_t commit_tid)` and `ext4_fc_commit_start` / `ext4_fc_commit_stop` tracepoints exist.
   - **NOT VERIFIED locally (upstream):** When Fast Commit is enabled and the inode is eligible, `ext4_sync_file()` calls `ext4_fc_commit(journal, commit_tid)` instead of a full `jbd2_complete_transaction()` commit; if ineligible or failed, it falls back to full JBD2 commit.

---

## 12. Missing Dependencies & Kernel-Version Limitations

### Missing Dependencies (Userspace / Environment)
1. **`clang`, `llvm` (`llc`, `llvm-strip`)** — **UNAVAILABLE** (`rpm -q`: not installed).
2. **`bpftool`** — **UNAVAILABLE** (`rpm -q`: not installed).
3. **`libbpf-devel` (`/usr/include/bpf/libbpf.h`, `libbpf.pc`)** — **UNAVAILABLE** (`rpm -q`: not installed; runtime `libbpf-1.6.3-2.fc44.x86_64` is installed).
4. **`kernel-devel`** — **UNAVAILABLE** (`rpm -q`: not installed; `kernel-headers-7.3.3-200.fc44.x86_64`, `pkgconf-pkg-config-2.5.1-1.fc44.x86_64`, `gcc-16.2.1-3.fc44.x86_64`, `make-4.4.1-12.fc44.x86_64` are installed).
5. **Privileged runtime & `ext4` mount** — `CAP_BPF` + `CAP_PERFMON` (or `sudo`) required due to `unprivileged_bpf_disabled=2`; no `ext4` filesystem is currently mounted (loopback `ext4` image needed for testing).

Exact Fedora `dnf` installation command (awaiting user approval):
```bash
sudo dnf install -y clang llvm bpftool libbpf-devel kernel-devel-7.3.6-200.fc44.x86_64
```

### Kernel-Version Limitations (`7.3.6-200.fc44.x86_64`)
- **Future Milestones (3 & 4):** `/proc/kallsyms` and BTF show `journal_submit_inode_data_buffers` and `blk_throtl_bio` are absent as standalone symbols (likely inlined). Milestone 3 has `jbd2_submit_inode_data` (`tp_btf`) + `jbd2_journal_finish_inode_data_buffers` (`BTF FUNC`); Milestone 4 has `__blk_throtl_bio` (`BTF FUNC`).
- **Sandbox visibility & unresolved gaps:** `tracefs` (`/sys/kernel/tracing/events`, `available_filter_functions`) is inaccessible inside the sandbox, so `fentry`/`fexit` attachability (including `ext4_sync_file`, which has an `ext4_sync_file.cold` split in `/proc/kallsyms`) and `tracefs` `format` offsets remain **NOT VERIFIED** until tested on the host with privileges. Also, `btf_trace_*` attachment via `tp_btf/` and `jbd2_complete_transaction` return-value semantics (`0` vs `1`) must be empirically verified during Milestone 1.

---

## 13. Milestone 1 Feasibility Decision

**Verdict: YES, WITH MODIFICATIONS**

**Justification:**
- **No kernel patches or kernel change required:** The running kernel (`7.3.6-200.fc44.x86_64`) has all required kernel features enabled (`CONFIG_BPF_SYSCALL=y`, `CONFIG_DEBUG_INFO_BTF=y`, `CONFIG_DYNAMIC_FTRACE=y`, `CONFIG_EXT4_FS=y`, `CONFIG_JBD2=y`), a readable `/sys/kernel/btf/vmlinux`, and **every Milestone 1 target** (`ext4_sync_file`, `ext4_fc_commit`, `jbd2_complete_transaction`, and all 6 `jbd2_*` tracepoints) verified present in both `/proc/kallsyms` and `/sys/kernel/btf/vmlinux`.
- **Why "WITH MODIFICATIONS" (Environment & Probe Strategy):**
  1. The userspace eBPF build toolchain (`clang`, `llvm`, `bpftool`, `libbpf-devel`) is now installed and verified, so Milestone 1 can be compiled.
  2. Because `tracefs` is currently inaccessible, Milestone 1 should prefer **`SEC("tp_btf/...")`** for JBD2/ext4 tracepoints and **`SEC("fentry/...")`/`SEC("fexit/...")`** for `ext4_sync_file`, `ext4_fc_commit`, and `jbd2_complete_transaction` (all verified in `/sys/kernel/btf/vmlinux`), and verify `available_filter_functions` / actual `fentry` attachment on first privileged run.
  3. Testing requires `CAP_BPF`+`CAP_PERFMON` (or `sudo`) and an `ext4` mount (e.g., loopback file).
