#!/usr/bin/env bash
# StallTrace — Milestone 2 Stage 3 Controlled blk-throttle Experiment
#
# Runs two bounded runs on dedicated temporary loopback ext4 mounts (-o nodelalloc)
# and a dedicated temporary cgroup v2 hierarchy:
#   1. baseline  : Cgroup A (fsync) + Cgroup B (buffered writes + writeback), NO io.max
#   2. throttled : Cgroup A (fsync) + Cgroup B (buffered writes + writeback), io.max wbps limit on B
#
# Key requirements for real cgroup v2 buffered-writeback throttling:
#   - Both '+io' and '+memory' must be enabled in cgroup.subtree_control so
#     CONFIG_CGROUP_WRITEBACK attributes B's dirty folios to B's blkcg/wb.
#   - App B triggers asynchronous buffered writeback via sync_file_range()
#     (so dirty data actually hits the block layer during the trace window
#     instead of sitting in page cache for dirty_expire_centisecs).
#   - Dynamically discovers loop device and major:minor; never hardcodes /dev/loop0.
#   - Verifies io.max, cgroup.procs, cgroup IDs, and appB io.stat delta.
#   - Cleans up stalltrace_m2, temporary mount, loop device, and cgroups on exit.
set -euo pipefail

IMG_SIZE_MB=256
ST_DURATION=25
WBPS_LIMIT="${WBPS_LIMIT:-524288}"    # 512 KiB/s write throttle on Cgroup B
B_WRITE_MB="${B_WRITE_MB:-8}"         # 8 MiB buffered writeback from Cgroup B (~16s at 512 KiB/s)
CG_ROOT="/sys/fs/cgroup"
CG_BASE="$CG_ROOT/stalltrace-m2-s3-$$"
OUT_DIR="${OUT_DIR:-/tmp/stalltrace-m2-s3}"

mkdir -p "$OUT_DIR"

if [ ! -f ./build/stalltrace_m2 ]; then
	echo "ERROR: ./build/stalltrace_m2 not found; run 'make build' first." >&2
	exit 1
fi

for ctrl in io memory; do
	if ! grep -qw "$ctrl" "$CG_ROOT/cgroup.controllers"; then
		echo "ERROR: cgroup v2 '$ctrl' controller not available in $CG_ROOT/cgroup.controllers" >&2
		exit 1
	fi
done

run_mode() {
	local mode="$1"   # "baseline" or "throttled"
	local log_file="$OUT_DIR/${mode}.log"
	local lat_a_file="$OUT_DIR/${mode}-a-lat.txt"
	local b_pid_file="$OUT_DIR/${mode}-b.pid"
	local a_pid_file="$OUT_DIR/${mode}-a.pid"
	local test_dir loop_dev="" majmin="" mount_done=0 st_pid="" b_pid=""

	test_dir="$(mktemp -d "/tmp/stalltrace-s3-${mode}-XXXXXX")"

	cleanup_mode() {
		if [ -n "${st_pid:-}" ] && sudo kill -0 "$st_pid" 2>/dev/null; then
			sudo kill -TERM "$st_pid" 2>/dev/null || true
			wait "$st_pid" 2>/dev/null || true
		fi
		if [ -n "${b_pid:-}" ] && kill -0 "$b_pid" 2>/dev/null; then
			wait "$b_pid" 2>/dev/null || true
		fi
		if [ "${mount_done:-0}" -eq 1 ] && [ -n "${test_dir:-}" ] && mountpoint -q "$test_dir/mnt"; then
			sudo umount "$test_dir/mnt" || echo "WARN: umount failed for $test_dir/mnt" >&2
			mount_done=0
		fi
		if [ -n "${loop_dev:-}" ] && [ -b "$loop_dev" ]; then
			sudo losetup -d "$loop_dev" 2>/dev/null || true
			loop_dev=""
		fi
		for sub in "$CG_BASE/appA" "$CG_BASE/appB" "$CG_BASE"; do
			if [ -d "$sub" ]; then
				sudo rmdir "$sub" 2>/dev/null || true
			fi
		done
		if [ "${mount_done:-0}" -eq 0 ] && [ -n "${test_dir:-}" ] && [ -d "$test_dir" ]; then
			rm -rf -- "$test_dir"
		fi
	}
	trap cleanup_mode EXIT

	mkdir -m 0755 "$test_dir/mnt"
	truncate -s "${IMG_SIZE_MB}M" "$test_dir/ext4.img"
	mkfs.ext4 -F "$test_dir/ext4.img" >/dev/null

	loop_dev="$(sudo losetup --find --show "$test_dir/ext4.img")"
	majmin="$(lsblk -no MAJ:MIN "$loop_dev" | tr -d '[:space:]')"
	sudo mount -o nodelalloc "$loop_dev" "$test_dir/mnt"
	mount_done=1
	sudo chown "$USER":"$USER" "$test_dir/mnt"

	sudo mkdir -p "$CG_BASE/appA" "$CG_BASE/appB"
	sudo sh -c "echo '+io +memory' > '$CG_BASE/cgroup.subtree_control'"

	local cg_a_id cg_b_id
	cg_a_id="$(stat -c '%i' "$CG_BASE/appA")"
	cg_b_id="$(stat -c '%i' "$CG_BASE/appB")"

	if [ "$mode" = "throttled" ]; then
		sudo sh -c "echo '$majmin wbps=$WBPS_LIMIT' > '$CG_BASE/appB/io.max'"
	fi

	echo "=== MODE=$mode LOOP=$loop_dev MAJ:MIN=$majmin CG_A_ID=$cg_a_id CG_B_ID=$cg_b_id ==="
	echo "parent cgroup.controllers     : $(cat "$CG_BASE/cgroup.controllers")"
	echo "parent cgroup.subtree_control : $(cat "$CG_BASE/cgroup.subtree_control")"
	echo "appB io.max                   : $(cat "$CG_BASE/appB/io.max" 2>/dev/null || echo '(none)')"
	echo "appB io.stat (before)         : $(cat "$CG_BASE/appB/io.stat" 2>/dev/null || echo '(empty)')"

	if [ "$mode" = "throttled" ]; then
		if ! grep -q "^${majmin} " "$CG_BASE/appB/io.max"; then
			echo "ERROR: io.max not configured on expected device $majmin" >&2
			exit 1
		fi
	fi

	touch "$test_dir/mnt/a.dat" "$test_dir/mnt/b.dat"
	local ino_a ino_b
	ino_a="$(stat -c '%i' "$test_dir/mnt/a.dat")"
	ino_b="$(stat -c '%i' "$test_dir/mnt/b.dat")"
	echo "INO_A=$ino_a INO_B=$ino_b LOG=$log_file"

	sudo ./build/stalltrace_m2 -v -d "$ST_DURATION" > "$log_file" 2>&1 &
	st_pid=$!
	sleep 2

	# Cgroup B: sustained buffered writes + sync_file_range writeback initiation (no fsync)
	rm -f "$b_pid_file" "$a_pid_file"
	sudo sh -c "echo \$\$ > '$CG_BASE/appB/cgroup.procs' && echo \$\$ > '$b_pid_file' && exec python3 - '$test_dir/mnt/b.dat' '$B_WRITE_MB'" <<'EOF' &
import ctypes, os, sys, time
libc = ctypes.CDLL("libc.so.6", use_errno=True)
libc.sync_file_range.argtypes = [ctypes.c_int, ctypes.c_longlong, ctypes.c_longlong, ctypes.c_uint]
libc.sync_file_range.restype = ctypes.c_int
SYNC_FILE_RANGE_WAIT_BEFORE = 1
SYNC_FILE_RANGE_WRITE = 2
SYNC_FILE_RANGE_WAIT_AFTER = 4

def sfr(fd, off, n, flags):
    rc = libc.sync_file_range(fd, off, n, flags)
    if rc != 0:
        err = ctypes.get_errno()
        raise OSError(err, os.strerror(err))

fd = os.open(sys.argv[1], os.O_WRONLY)
total_mb = int(sys.argv[2])
chunk = 256 * 1024
buf = b"B" * chunk
off = 0
for _ in range((total_mb * 1024 * 1024) // chunk):
    n = os.write(fd, buf)
    # Initiate async buffered writeback for the chunk just written
    sfr(fd, off, n, SYNC_FILE_RANGE_WRITE)
    off += n
    time.sleep(0.05)
# Ensure writeback completes within the run window while staying in appB
sfr(fd, 0, off, SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER)
os.close(fd)
EOF
	b_pid=$!

	# Confirm App B is actually inside appB cgroup while running
	for _ in $(seq 1 20); do
		[ -s "$b_pid_file" ] && break
		sleep 0.05
	done
	echo "appB cgroup.procs (during)    : $(tr '\n' ' ' < "$CG_BASE/appB/cgroup.procs")"
	if [ -z "$(cat "$CG_BASE/appB/cgroup.procs" 2>/dev/null || true)" ]; then
		echo "WARN: appB/cgroup.procs was empty at snapshot time" >&2
	fi

	# Cgroup A: latency-sensitive 4 KiB write + fsync loop (20 iterations)
	sudo sh -c "echo \$\$ > '$CG_BASE/appA/cgroup.procs' && echo \$\$ > '$a_pid_file' && exec python3 - '$test_dir/mnt/a.dat' '$lat_a_file'" <<'EOF'
import os, sys, time
fd = os.open(sys.argv[1], os.O_WRONLY)
buf = b"A" * 4096
lats = []
for _ in range(20):
    os.write(fd, buf)
    t0 = time.monotonic_ns()
    os.fsync(fd)
    lats.append((time.monotonic_ns() - t0) / 1e6)
    time.sleep(0.1)
os.close(fd)
lats.sort()
with open(sys.argv[2], "w") as out:
    out.write(f"n={len(lats)} min={lats[0]:.3f}ms p50={lats[(len(lats)-1)//2]:.3f}ms "
              f"p95={lats[((len(lats)-1)*95)//100]:.3f}ms max={lats[-1]:.3f}ms\n")
EOF

	wait "$b_pid"; b_pid=""
	echo "appB io.stat (after)          : $(cat "$CG_BASE/appB/io.stat" 2>/dev/null || echo '(empty)')"
	if ! grep -q "^${majmin} " "$CG_BASE/appB/io.stat" 2>/dev/null; then
		echo "DIAG: appB io.stat has NO entry for device $majmin (writeback may not be attributed to appB)" >&2
	fi

	wait "$st_pid"; st_pid=""

	echo "--- App A fsync latency ($mode) ---"
	cat "$lat_a_file"
	echo "--- StallTrace M2 summary ($mode) ---"
	grep -E "Dropped events|Unknown M2|BPF inode errors|BPF txn ctx errors|Stage 1|Stage 2|BPF bio|Stage 3|BPF throtl|Chain summary" "$log_file"

	echo "--- Writeback attribution check for INO_B=$ino_b ($mode) ---"
	grep -E "\[M2_BIO_INODE\].*ino=${ino_b} " "$log_file" | head -n 5 || true
	if grep -q "BPF throtl counters.*enqueues=0 " "$log_file" && [ "$mode" = "throttled" ]; then
		echo "DIAG: throttled run observed enqueues=0 on $majmin (see appB io.stat and wb_blkcg/bio_blkcg above)" >&2
	fi

	cleanup_mode
	trap - EXIT
}

run_mode baseline
run_mode throttled
echo "Logs saved under $OUT_DIR"
