#!/usr/bin/env bash
# StallTrace — Milestone 2 Stage 5: Final Controlled Causal Validation Matrix
#
# Conditions (all on dedicated loopback ext4 -o nodelalloc + dedicated cgroup v2):
#   A. baseline       : No io.max, App A (fsync) + App B (buffered writes + sync_file_range)
#   B. throttled      : appB io.max wbps=524288, App A (fsync) + App B (buffered writes + sync_file_range)
#   C. throttled_idle : appB io.max wbps=524288, App B idle (negative control), App A (fsync)
#   D. dynamic_remove : Starts throttled wbps=524288 + concurrent B writeback, removes io.max
#                       mid-run and compares App A fsync latency before vs. after removal.
#
# Key correctness properties:
#   - Both a.dat and b.dat are CREATED inside appA and appB respectively (never in parent shell),
#     so initial inode->i_wb ownership belongs to the intended cgroup.
#   - Enables both '+io' and '+memory' in cgroup.subtree_control (required for CONFIG_CGROUP_WRITEBACK).
#   - Uses buffered writes + async sync_file_range(SYNC_FILE_RANGE_WRITE) — no O_DIRECT, no B fsync/sync.
#   - Uses monotonic timestamps (time.monotonic_ns) for App A latencies and Condition D intervention.
#   - Safe cleanup under set -u for BPF tracer, workers, loop mount, loop device, and cgroups.
set -euo pipefail

IMG_SIZE_MB=256
ST_DURATION="${ST_DURATION:-30}"
WBPS_LIMIT="${WBPS_LIMIT:-524288}"      # 512 KiB/s
B_WRITE_MB="${B_WRITE_MB:-8}"           # 8 MiB async buffered writeback
A_ITERS="${A_ITERS:-20}"                # App A fsync iterations (Conditions A/B/C)
D_A_ITERS="${D_A_ITERS:-30}"            # App A fsync iterations (Condition D)
D_REMOVE_AFTER="${D_REMOVE_AFTER:-6}"   # Seconds after start before removing io.max in Condition D
CG_ROOT="/sys/fs/cgroup"
CG_BASE="$CG_ROOT/stalltrace-m2-s5-$$"
OUT_DIR="${OUT_DIR:-/tmp/stalltrace-m2-s5}"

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

run_condition() {
	local cond="$1"
	local use_throttle="$2"   # 0 or 1
	local run_b="$3"          # 0 or 1
	local dyn_remove="$4"     # 0 or 1
	local a_iters="$5"

	local log_file="$OUT_DIR/${cond}.log"
	local lat_csv="$OUT_DIR/${cond}-a-lat.csv"
	local ino_a_file="$OUT_DIR/${cond}-ino-a.txt"
	local ino_b_file="$OUT_DIR/${cond}-ino-b.txt"
	local b_pid_file="$OUT_DIR/${cond}-b.pid"
	local interv_file="$OUT_DIR/${cond}-intervention-ns.txt"

	# Initialize globals used by EXIT trap so cleanup is safe under set -u.
	TEST_DIR="$(mktemp -d "/tmp/stalltrace-s5-${cond}-XXXXXX")"
	LOOP_DEV=""
	MOUNT_DONE=0
	ST_PID=""
	B_PID=""
	DYN_PID=""

	cleanup_cond() {
		if [ -n "${DYN_PID:-}" ] && kill -0 "$DYN_PID" 2>/dev/null; then
			kill "$DYN_PID" 2>/dev/null || true
			wait "$DYN_PID" 2>/dev/null || true
		fi
		if [ -n "${ST_PID:-}" ] && sudo kill -0 "$ST_PID" 2>/dev/null; then
			sudo kill -TERM "$ST_PID" 2>/dev/null || true
			wait "$ST_PID" 2>/dev/null || true
		fi
		if [ -n "${B_PID:-}" ] && kill -0 "$B_PID" 2>/dev/null; then
			wait "$B_PID" 2>/dev/null || true
		fi
		if [ "${MOUNT_DONE:-0}" -eq 1 ] && [ -n "${TEST_DIR:-}" ] && mountpoint -q "$TEST_DIR/mnt"; then
			sudo umount "$TEST_DIR/mnt" || echo "WARN: umount failed for $TEST_DIR/mnt" >&2
			MOUNT_DONE=0
		fi
		if [ -n "${LOOP_DEV:-}" ] && [ -b "$LOOP_DEV" ]; then
			sudo losetup -d "$LOOP_DEV" 2>/dev/null || true
			LOOP_DEV=""
		fi
		for sub in "$CG_BASE/appA" "$CG_BASE/appB" "$CG_BASE"; do
			if [ -d "$sub" ]; then
				sudo rmdir "$sub" 2>/dev/null || true
			fi
		done
		if [ "${MOUNT_DONE:-0}" -eq 0 ] && [ -n "${TEST_DIR:-}" ] && [ -d "$TEST_DIR" ]; then
			rm -rf -- "$TEST_DIR"
		fi
	}
	trap cleanup_cond EXIT

	mkdir -m 0755 "$TEST_DIR/mnt"
	truncate -s "${IMG_SIZE_MB}M" "$TEST_DIR/ext4.img"
	mkfs.ext4 -F "$TEST_DIR/ext4.img" >/dev/null

	LOOP_DEV="$(sudo losetup --find --show "$TEST_DIR/ext4.img")"
	local majmin
	majmin="$(lsblk -no MAJ:MIN "$LOOP_DEV" | tr -d '[:space:]')"
	sudo mount -o nodelalloc "$LOOP_DEV" "$TEST_DIR/mnt"
	MOUNT_DONE=1
	sudo chown "$USER":"$USER" "$TEST_DIR/mnt"

	sudo mkdir -p "$CG_BASE/appA" "$CG_BASE/appB"
	sudo sh -c "echo '+io +memory' > '$CG_BASE/cgroup.subtree_control'"

	local cg_a_id cg_b_id
	cg_a_id="$(stat -c '%i' "$CG_BASE/appA")"
	cg_b_id="$(stat -c '%i' "$CG_BASE/appB")"

	if [ "$use_throttle" -eq 1 ]; then
		sudo sh -c "echo '$majmin wbps=$WBPS_LIMIT' > '$CG_BASE/appB/io.max'"
	fi

	echo ""
	echo "======================================================================"
	echo "CONDITION=$cond LOOP=$LOOP_DEV MAJ:MIN=$majmin CG_A_ID=$cg_a_id CG_B_ID=$cg_b_id"
	echo "parent controllers     : $(cat "$CG_BASE/cgroup.controllers")"
	echo "parent subtree_control : $(cat "$CG_BASE/cgroup.subtree_control")"
	echo "appB io.max (initial)  : $(cat "$CG_BASE/appB/io.max" 2>/dev/null || echo '(none)')"
	echo "appB io.stat (before)  : $(cat "$CG_BASE/appB/io.stat" 2>/dev/null || echo '(empty)')"

	if [ "$use_throttle" -eq 1 ] && ! grep -q "^${majmin} " "$CG_BASE/appB/io.max"; then
		echo "ERROR: io.max not configured on $majmin" >&2
		exit 1
	fi

	rm -f "$ino_a_file" "$ino_b_file" "$b_pid_file" "$lat_csv" "$interv_file"

	# Create a.dat inside appA and b.dat inside appB so initial i_wb matches intended cgroup.
	sudo sh -c "echo \$\$ > '$CG_BASE/appA/cgroup.procs' && touch '$TEST_DIR/mnt/a.dat' && stat -c '%i' '$TEST_DIR/mnt/a.dat' > '$ino_a_file'"
	sudo sh -c "echo \$\$ > '$CG_BASE/appB/cgroup.procs' && touch '$TEST_DIR/mnt/b.dat' && stat -c '%i' '$TEST_DIR/mnt/b.dat' > '$ino_b_file'"
	local ino_a ino_b
	ino_a="$(tr -dc '0-9' < "$ino_a_file")"
	ino_b="$(tr -dc '0-9' < "$ino_b_file")"
	echo "INO_A=$ino_a (created in appA) INO_B=$ino_b (created in appB)"

	sudo ./build/stalltrace_m2 -v -d "$ST_DURATION" > "$log_file" 2>&1 &
	ST_PID=$!
	sleep 2

	if [ "$dyn_remove" -eq 1 ]; then
		(
			sleep "$D_REMOVE_AFTER"
			local ts_ns
			ts_ns="$(python3 -c 'import time; print(time.monotonic_ns())')"
			sudo sh -c "echo '$majmin wbps=max' > '$CG_BASE/appB/io.max'"
			echo "$ts_ns" > "$interv_file"
			echo "[DYN] Removed io.max on $majmin at monotonic_ns=$ts_ns"
		) &
		DYN_PID=$!
	fi

	if [ "$run_b" -eq 1 ]; then
		sudo sh -c "echo \$\$ > '$CG_BASE/appB/cgroup.procs' && echo \$\$ > '$b_pid_file' && exec python3 - '$TEST_DIR/mnt/b.dat' '$B_WRITE_MB'" <<'EOF' &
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
    sfr(fd, off, n, SYNC_FILE_RANGE_WRITE)
    off += n
    time.sleep(0.05)
sfr(fd, 0, off, SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER)
os.close(fd)
EOF
		B_PID=$!
		for _ in $(seq 1 20); do
			[ -s "$b_pid_file" ] && break
			sleep 0.05
		done
		echo "appB cgroup.procs (during) : $(tr '\n' ' ' < "$CG_BASE/appB/cgroup.procs")"
	else
		echo "appB cgroup.procs (during) : (idle control)"
	fi

	# App A: repeated 4 KiB write + fsync with monotonic timestamps
	sudo sh -c "echo \$\$ > '$CG_BASE/appA/cgroup.procs' && exec python3 - '$TEST_DIR/mnt/a.dat' '$a_iters' '$lat_csv'" <<'EOF'
import os, sys, time
fd = os.open(sys.argv[1], os.O_WRONLY)
iters = int(sys.argv[2])
buf = b"A" * 4096
with open(sys.argv[3], "w") as out:
    out.write("iter,start_ns,end_ns,dur_ms\n")
    for i in range(iters):
        os.write(fd, buf)
        t0 = time.monotonic_ns()
        os.fsync(fd)
        t1 = time.monotonic_ns()
        out.write(f"{i},{t0},{t1},{(t1 - t0) / 1e6:.3f}\n")
        time.sleep(0.35)
os.close(fd)
EOF

	if [ -n "${B_PID:-}" ]; then
		wait "$B_PID"
		B_PID=""
	fi
	if [ -n "${DYN_PID:-}" ]; then
		wait "$DYN_PID"
		DYN_PID=""
	fi

	echo "appB io.max (after)        : $(cat "$CG_BASE/appB/io.max" 2>/dev/null || echo '(none)')"
	echo "appB io.stat (after)       : $(cat "$CG_BASE/appB/io.stat" 2>/dev/null || echo '(empty)')"

	wait "$ST_PID"
	ST_PID=""

	echo "--- StallTrace M2 Summary ($cond) ---"
	grep -E "Dropped events|Unknown M2|BPF inode errors|BPF txn ctx errors|Stage 1|Stage 2|BPF bio|Stage 3|BPF throtl|Unique BIO submits|Unique throttle intvls|Chain summary" "$log_file"

	echo "--- Attribution & Chain Evidence ($cond) ---"
	python3 - "$cond" "$ino_b" "$cg_a_id" "$cg_b_id" "$lat_csv" "$log_file" "$interv_file" <<'PY'
import collections, csv, os, re, sys

cond, ino_b, cg_a, cg_b, lat_csv, log_path, interv_path = (
    sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]),
    sys.argv[5], sys.argv[6], sys.argv[7]
)

rows = list(csv.DictReader(open(lat_csv)))
durs = sorted(float(r["dur_ms"]) for r in rows)
def pct(vals, p):
    if not vals: return 0.0
    return vals[((len(vals) - 1) * p) // 100]
print(f"App A fsync latency: n={len(durs)} min={durs[0]:.3f}ms p50={pct(durs,50):.3f}ms p95={pct(durs,95):.3f}ms max={durs[-1]:.3f}ms")

if os.path.exists(interv_path) and os.path.getsize(interv_path) > 0:
    interv_ns = int(open(interv_path).read().strip())
    before = sorted(float(r["dur_ms"]) for r in rows if int(r["start_ns"]) < interv_ns)
    after = sorted(float(r["dur_ms"]) for r in rows if int(r["start_ns"]) >= interv_ns)
    print(f"  Before remove (n={len(before)}): p50={pct(before,50):.3f}ms p95={pct(before,95):.3f}ms max={max(before, default=0.0):.3f}ms")
    print(f"  After  remove (n={len(after)}): p50={pct(after,50):.3f}ms p95={pct(after,95):.3f}ms max={max(after, default=0.0):.3f}ms")

text = open(log_path).read()
bio_seqs_b = set()
wb_bio_counts = collections.Counter()
for line in text.splitlines():
    m = re.match(r"\[M2_BIO_INODE\].*\bseq=(\d+).*\bino=(\d+).*\bwb_blkcg=(\d+)\s+bio_blkcg=(\d+)", line)
    if m and int(m.group(2)) == ino_b:
        bio_seqs_b.add(int(m.group(1)))
        wb_bio_counts[(int(m.group(3)), int(m.group(4)))] += 1

print(f"INO_B={ino_b} BIO attribution (wb_blkcg, bio_blkcg) vs CG_B_ID={cg_b}: {dict(wb_bio_counts)}")

tg_counts = collections.Counter()
for line in text.splitlines():
    m = re.match(r"\[M2_THROTL\].*\bseq=(\d+).*\btg_cg=(\d+)", line)
    if m and int(m.group(1)) in bio_seqs_b:
        tg_counts[int(m.group(2))] += 1
print(f"INO_B={ino_b} matched [M2_THROTL] tg_cg counts: {dict(tg_counts)}")

cross_blocks = re.findall(r"Txn .*(?:CORRELATED_CROSS_CGROUP|AMBIGUOUS_OVERLAP)(?:\n  .*){0,7}", text)
if cross_blocks:
    print(f"CORRELATED_CROSS_CGROUP / AMBIGUOUS_OVERLAP chains ({len(cross_blocks)}):")
    for blk in cross_blocks:
        print(blk)
else:
    print("CORRELATED_CROSS_CGROUP / AMBIGUOUS_OVERLAP chains: 0")
PY

	cleanup_cond
	trap - EXIT
}

run_condition baseline       0 1 0 "$A_ITERS"
run_condition throttled      1 1 0 "$A_ITERS"
run_condition throttled_idle 1 0 0 "$A_ITERS"
run_condition dynamic_remove 1 1 1 "$D_A_ITERS"

echo ""
echo "All Stage 5 logs and latency CSVs saved under $OUT_DIR"
