# StallTrace — Milestone 1 Code Review & Validation Plan

**Target Kernel:** `7.3.6-200.fc44.x86_64`  
**Status:** Code reviewed & compiled; **Stage A PASSED** on host; **Stage B pending approval**.

---

## 1. Code Review Findings

Reviewed files:
- `src/bpf/fsync_jbd2.bpf.c`
- `src/common/events.h`
- `src/userspace/main.c`
- `tests/fsync_bench.c`
- `Makefile`

### Verification Checklist
| Area | Assessment | Notes |
|---|---|---|
| BPF map definitions | **PASS** | `rb` (`BPF_MAP_TYPE_RINGBUF`, 1 MiB); `active_fsync`, `active_txn_wait`, `active_fc` (`BPF_MAP_TYPE_HASH`, 16,384 entries, `u64 pid_tgid` key). |
| Event structure layouts | **PASS** | Fixed-width types (`st_u8`/`st_u32`/`st_u64`/`st_s32`); explicit `pad` fields; 8-byte aligned across all 5 event structs. |
| PID/TID handling | **PASS** | `pid = pid_tgid >> 32` (tgid), `tid = (st_u32)pid_tgid` (kernel thread ID). |
| Cgroup ID capture | **PASS** | `bpf_get_current_cgroup_id()` captured in `fentry/ext4_sync_file`. |
| Device & inode extraction | **PASS** | `ext4_sync_file`: `inode->i_sb->s_dev`, `inode->i_ino`. `jbd2`: `journal->j_fs_dev->bd_dev` with fallback to `journal->j_dev->bd_dev`. |
| Transaction ID capture | **PASS** | `tid_t` from `jbd2_complete_transaction` / `ext4_fc_commit` args, `transaction->t_tid` in JBD2 tracepoints, and `i_sync_tid`/`i_datasync_tid` via `container_of(inode, struct ext4_inode_info, vfs_inode)`. |
| Entry/exit timestamp pairing | **PASS** | `bpf_ktime_get_ns()` paired by `pid_tgid` in inflight hash maps; `BPF_ANY` overwrites stale entries if an exit probe is missed. |
| Return-value handling | **PASS** | `ret` captured via `fexit` on all three probed functions. |
| Ring-buffer loss accounting | **PASS** | `__sync_fetch_and_add(&dropped_events, 1)` in `.bss` whenever `bpf_ringbuf_reserve()` returns `NULL`; reported by userspace. |
| BPF verifier compatibility | **PASS (compile)** | Uses `BPF_CORE_READ` / `BPF_CORE_READ_BITFIELD_PROBED`; null checks before dereferencing `inode` and `fs_dev`. Runtime verifier load pending host privileges. |
| Userspace memory management | **PASS** | Dynamic arrays (`txns`, `waiters`, `fsyncs`) freed in `free_correlator()`. |
| Transaction table eviction/reuse | **LIMITED** | Epochs handle `tid_t` reuse after `end_commit`, but `MAX_TRANSACTIONS=4096` and `MAX_STANDALONE=4096` have no eviction (drop with warning once full). |
| Concurrent `fsync` & 1-to-many waiters | **PASS** | Keyed by `(pid, tid)` for thread-local nesting and `(dev, txn_id)` for transaction waiter fan-out (`txn_record.waiters[]`). |
| Unmatched & ambiguous events | **PASS** | Nested `wait_matches > 1` or `fc_matches > 1` marked `FSYNC_OUTCOME_AMBIGUOUS`; unattached waits reported by `flush_unmatched_pending()`. |

### Non-Critical Defects / Observations Found
1. **Dead struct fields in `src/userspace/main.c`:** `correlator.unmatched_waits`, `num_unmatched_waits`, `unmatched_fcs`, and `num_unmatched_fcs` (lines 133–137) are declared but unused (`flush_unmatched_pending()` scans `pending[]` directly).
2. **`ALREADY_COMMITTED` edge case when lifecycle is incomplete:** In `handle_fsync()` (`src/userspace/main.c:389-394`), if `tid_geq(j_commit_seq_entry, txn_id)` is true *and* `find_txn_for_wait()` returns a `txn_record` whose `has_start`/`has_end` is incomplete (so overlap check falls back to `!t->completed` or `best`), the `fsync` is classified as `FSYNC_OUTCOME_TXN_WAIT` with `[ALREADY_COMMITTED]` tag on the waiter rather than `FSYNC_OUTCOME_ALREADY_COMMITTED`.
3. **Fixed capacity limits:** `MAX_PENDING_WAITS`, `MAX_TRANSACTIONS`, and `MAX_STANDALONE` are capped at `4096`, and `pending[]` uses a linear scan. Sufficient for Milestone 1 controlled tests, not for long-running production traces.

---

## 2. Attachment Strategy (`7.3.6-200.fc44.x86_64`)

| Target | Primary Probe | Risk / Kernel Detail | Verified Fallback (BTF) |
|---|---|---|---|
| `ext4_sync_file` | `fentry` / `fexit` | `/proc/kallsyms` shows `ext4_sync_file.cold`. A `.cold` tail-call can skip `fexit`, or ftrace may reject attachment. | `tp_btf/ext4_sync_file_enter(struct file *, int)` & `tp_btf/ext4_sync_file_exit(struct inode *, int)` |
| `ext4_fc_commit` | `fentry` / `fexit` | `T` symbol in `kallsyms`, present in BTF `FUNC`. | `tp_btf/ext4_fc_commit_start(struct super_block *, tid_t)` & `tp_btf/ext4_fc_commit_stop(struct super_block *, int, int, tid_t)` |
| `jbd2_complete_transaction` | `fentry` / `fexit` | `T` symbol in `kallsyms`, present in BTF `FUNC`. | `kprobe/jbd2_complete_transaction` & `kretprobe/jbd2_complete_transaction` |
| `jbd2_*` lifecycle & stats | `tp_btf/jbd2_*` | All 6 `btf_trace_jbd2_*` typedefs verified in `/sys/kernel/btf/vmlinux`. | Raw `tracepoint/jbd2/*` (requires `tracefs` format verification) |

---

## 3. Transaction Correlation Logic

- **Thread-context nesting (`(pid, tid)` + `[start_ns, end_ns]`):** Links synchronous `jbd2_complete_transaction` / `ext4_fc_commit` calls to their enclosing `ext4_sync_file` call without relying on timestamp proximity across threads.
- **Primary transaction join (`(dev, txn_id)` + epoch):** Groups all concurrent `fsync` waiters under the same `(dev, txn_id)` transaction record and attaches JBD2 lifecycle phases (`start_commit` -> `commit_locking` -> `commit_flushing` -> `commit_logging` -> `end_commit`) and `jbd2_run_stats`.
- **Outcome classification:**
  - `FSYNC_OUTCOME_TXN_WAIT`: Enclosing `fsync` -> `jbd2_complete_transaction` -> matched to `(dev, txn_id)` transaction. Reports `fsync` duration separately from `txn_wait` duration.
  - `FSYNC_OUTCOME_FAST_COMMIT`: `ext4_fc_commit` without `jbd2_complete_transaction`.
  - `FSYNC_OUTCOME_FC_FALLBACK`: Both `ext4_fc_commit` and `jbd2_complete_transaction` inside one `ext4_sync_file`.
  - `FSYNC_OUTCOME_ALREADY_COMMITTED`: `tid_geq(j_commit_seq_entry, txn_id)` with no active overlapping commit.
  - `FSYNC_OUTCOME_NO_WAIT`: `ext4_sync_file` completed without calling `jbd2_complete_transaction` or `ext4_fc_commit`.
  - `FSYNC_OUTCOME_AMBIGUOUS`: Multiple waits or fast commits nested inside one `ext4_sync_file`.

---

## 4. Stage A Results (PASSED on Host)

Executed `sudo ./build/stalltrace -d 2` on the Fedora host (`7.3.6-200.fc44.x86_64`):
- **BPF verifier & loading:** All 12 intended BPF programs loaded without verifier errors.
- **Attachments (`bpftool prog show` & `bpftool link show`):** All 12 programs and all 12 links verified present (`fentry`/`fexit` on `ext4_sync_file`, `jbd2_complete_transaction`, `ext4_fc_commit`, plus all 6 `tp_btf/jbd2_*` tracepoints).
- **`ext4_sync_file.cold` note:** `fentry/ext4_sync_file` and `fexit/ext4_sync_file` attached cleanly on `7.3.6-200.fc44.x86_64`; no fallback integration is required at this stage.

---

## 5. Safe Host Runtime Test Procedure — Stage B (Awaiting User Approval)

Uses `mktemp -d` (no `mktemp -u`), installs the `EXIT` cleanup `trap` immediately after creating `TEST_DIR`, pre-checks disk space and mountpoint state, tracks `MOUNTED` state so only a mount created by this script is unmounted, uses `exec` inside `sudo sh -c` to record the real `stalltrace` PID separately from the `sudo` wrapper PID, bounds `stalltrace` runtime (`ST_DURATION=30`, `ST_WAIT_TIMEOUT=35`), prints exit statuses separately, and preserves diagnostic logs on every failure:

```bash
#!/usr/bin/env bash
set -euo pipefail

REQ_MB=512
IMG_SIZE_MB=256
ST_DURATION=30
ST_WAIT_TIMEOUT=35

AVAIL_MB="$(df -BM --output=avail /tmp | tail -n 1 | tr -dc '0-9')"
if [ -z "$AVAIL_MB" ] || [ "$AVAIL_MB" -lt "$REQ_MB" ]; then
	echo "ERROR: Insufficient space in /tmp (${AVAIL_MB:-0}M < ${REQ_MB}M)" >&2
	exit 1
fi

TEST_DIR="$(mktemp -d /tmp/stalltrace-m1-XXXXXX)"
TEST_IMG="$TEST_DIR/ext4.img"
TEST_MNT="$TEST_DIR/mnt"
ST_LOG="$TEST_DIR/stalltrace.log"
ST_PID_FILE="$TEST_DIR/stalltrace.pid"
MOUNTED=0
SUDO_PID=""
ST_PID=""

cleanup() {
	local rc=$?
	if [ -f "$ST_PID_FILE" ]; then
		ST_PID="$(tr -dc '0-9' < "$ST_PID_FILE" || true)"
	fi
	if [ -n "$ST_PID" ] && sudo kill -0 "$ST_PID" 2>/dev/null; then
		sudo kill -TERM "$ST_PID" 2>/dev/null || true
	fi
	if [ -n "$SUDO_PID" ] && kill -0 "$SUDO_PID" 2>/dev/null; then
		wait "$SUDO_PID" 2>/dev/null || true
	fi
	if [ "$rc" -ne 0 ] && [ -f "$ST_LOG" ]; then
		mkdir -p build
		cp -f "$ST_LOG" build/stage-b-failure.log || true
		echo "Diagnostic log preserved at build/stage-b-failure.log" >&2
	fi
	if [ "$MOUNTED" -eq 1 ] && mountpoint -q "$TEST_MNT"; then
		if ! sudo umount "$TEST_MNT"; then
			echo "ERROR: Failed to unmount $TEST_MNT; leaving $TEST_DIR and $TEST_IMG intact" >&2
			return
		fi
		MOUNTED=0
	fi
	if [ "$MOUNTED" -eq 0 ] && [ -n "$TEST_DIR" ] && [ -d "$TEST_DIR" ]; then
		if [ -d "$TEST_MNT" ] && mountpoint -q "$TEST_MNT"; then
			echo "ERROR: $TEST_MNT is still mounted; refusing to remove $TEST_DIR" >&2
			return
		fi
		rm -rf -- "$TEST_DIR"
	fi
}
trap cleanup EXIT

mkdir -m 0755 "$TEST_MNT"
if mountpoint -q "$TEST_MNT"; then
	echo "ERROR: $TEST_MNT is already a mountpoint" >&2
	exit 1
fi

truncate -s "${IMG_SIZE_MB}M" "$TEST_IMG"
mkfs.ext4 -F -O fast_commit "$TEST_IMG"
sudo mount -o loop "$TEST_IMG" "$TEST_MNT"
MOUNTED=1
sudo chown "$USER":"$USER" "$TEST_MNT"

sudo sh -c 'echo "$$" > "$1"; exec ./build/stalltrace -v -d "$2" >"$3" 2>&1' \
	_ "$ST_PID_FILE" "$ST_DURATION" "$ST_LOG" &
SUDO_PID=$!

# Wait briefly for the real stalltrace PID file (up to 5s)
for _ in $(seq 1 50); do
	if [ -s "$ST_PID_FILE" ]; then
		ST_PID="$(tr -dc '0-9' < "$ST_PID_FILE" || true)"
		break
	fi
	if ! kill -0 "$SUDO_PID" 2>/dev/null; then
		break
	fi
	sleep 0.1
done

if ! kill -0 "$SUDO_PID" 2>/dev/null ||
   [ -z "$ST_PID" ] ||
   ! sudo kill -0 "$ST_PID" 2>/dev/null; then
	echo "ERROR: stalltrace exited prematurely or failed to start" >&2
	[ -f "$ST_LOG" ] && cat "$ST_LOG" >&2
	exit 1
fi

BENCH_RC=0
./build/fsync_bench "$TEST_MNT" || BENCH_RC=$?

ST_RC=0
timeout "$ST_WAIT_TIMEOUT" tail --pid="$SUDO_PID" -f /dev/null 2>/dev/null || true
if kill -0 "$SUDO_PID" 2>/dev/null; then
	echo "ERROR: stalltrace did not exit within ${ST_WAIT_TIMEOUT}s; sending SIGTERM to PID $ST_PID" >&2
	sudo kill -TERM "$ST_PID" 2>/dev/null || true
	wait "$SUDO_PID" || true
	ST_RC=124
else
	wait "$SUDO_PID" || ST_RC=$?
fi
SUDO_PID=""
ST_PID=""

cat "$ST_LOG"
echo "Benchmark exit status : $BENCH_RC"
echo "StallTrace exit status: $ST_RC"
if [ "$BENCH_RC" -ne 0 ] || [ "$ST_RC" -ne 0 ]; then
	exit 1
fi
```

---

## 6. Pass / Fail Criteria

| Criterion | Verified By |
|---|---|
| 1. Actual probe attachment | Stage A exits 0 with no libbpf/verifier errors |
| 2. Repeated `fsync()` capture | `fsync_bench` `[1/4]` produces `ST_EVENT_FSYNC` (`datasync=0`) |
| 3. `fdatasync()` capture | `fsync_bench` `[2/4]` produces `ST_EVENT_FSYNC` (`datasync=1`) |
| 4. Transaction ID association | `FSYNC` + `TXN_WAIT` joined by `(pid, tid)` and `(dev, txn_id)` |
| 5. JBD2 phase association | `start/locking/flushing/logging/end` all `yes` on full commits |
| 6. Multiple `fsync` waiters | `fsync_bench` `[4/4]` shows `Waiters (N)` with `N > 1` sharing a `tid` (when concurrent commits coalesce) |
| 7. No-write `fsync` handling | `fsync_bench` `[3/4]` classified as `NO_TXN_WAIT` or `ALREADY_COMMITTED` (never attached to a new commit) |
| 8. Event-loss reporting | `Dropped events (BPF) : 0` (or explicit warning if `> 0`) |
| 9. Fast Commit classification | `FAST_COMMIT` / `FC_FALLBACK` reported when `ext4_fc_commit` is exercised |
