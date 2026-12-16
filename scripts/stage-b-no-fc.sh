#!/usr/bin/env bash
set -euo pipefail

REQ_MB=512
IMG_SIZE_MB=256
ST_DURATION=30
ST_WAIT_TIMEOUT=35
OUT_LOG="build/stage-b-no-fc.log"
FAIL_LOG="build/stage-b-no-fc-failure.log"

AVAIL_MB="$(df -BM --output=avail /tmp | tail -n 1 | tr -dc '0-9')"
if [ -z "$AVAIL_MB" ] || [ "$AVAIL_MB" -lt "$REQ_MB" ]; then
	echo "ERROR: Insufficient space in /tmp (${AVAIL_MB:-0}M < ${REQ_MB}M)" >&2
	exit 1
fi

TEST_DIR="$(mktemp -d /tmp/stalltrace-m1-nofc-XXXXXX)"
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
		cp -f "$ST_LOG" "$FAIL_LOG" || true
		echo "Diagnostic log preserved at $FAIL_LOG" >&2
	fi
	if [ "$MOUNTED" -eq 1 ] && mountpoint -q "$TEST_MNT"; then
		if ! sudo umount "$TEST_MNT"; then
			echo "ERROR: Failed to unmount $TEST_MNT; leaving $TEST_DIR and $TEST_IMG intact" >&2
			exit 1
		fi
		MOUNTED=0
	fi
	if [ "$MOUNTED" -eq 0 ] && [ -n "$TEST_DIR" ] && [ -d "$TEST_DIR" ]; then
		if [ -d "$TEST_MNT" ] && mountpoint -q "$TEST_MNT"; then
			echo "ERROR: $TEST_MNT is still mounted; refusing to remove $TEST_DIR" >&2
			exit 1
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
mkfs.ext4 -F -O ^fast_commit "$TEST_IMG"

# Verify fast_commit is disabled before mounting
FEATURES="$(dumpe2fs -h "$TEST_IMG" 2>/dev/null | grep -i '^Filesystem features:')"
echo "$FEATURES"
if printf '%s\n' "$FEATURES" | grep -qw 'fast_commit'; then
	echo "ERROR: fast_commit feature is unexpectedly enabled on $TEST_IMG" >&2
	exit 1
fi

sudo mount -o loop "$TEST_IMG" "$TEST_MNT"
MOUNTED=1
sudo chown "$USER":"$(id -gn)" "$TEST_MNT"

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

mkdir -p build
cp -f "$ST_LOG" "$OUT_LOG"
cat "$ST_LOG"
echo "Saved verbose log to  : $OUT_LOG"
echo "Benchmark exit status : $BENCH_RC"
echo "StallTrace exit status: $ST_RC"
if [ "$BENCH_RC" -ne 0 ] || [ "$ST_RC" -ne 0 ]; then
	exit 1
fi
