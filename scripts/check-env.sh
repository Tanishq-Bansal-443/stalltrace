#!/usr/bin/env bash
# scripts/check-env.sh — Read-only environment preflight check for StallTrace.
#
# This script inspects the local Linux environment for eBPF, BTF, kernel
# configuration, toolchain, cgroup v2, ext4, tracepoint, and kernel function
# availability. It does NOT install packages, modify kernel settings, change
# cgroups, mount filesystems, or require sudo.

set -u

ok()   { printf '  [OK]      %s\n' "$1"; }
warn() { printf '  [WARN]    %s\n' "$1"; }
miss() { printf '  [MISSING] %s\n' "$1"; }
priv() { printf '  [UNAVAIL] %s (requires elevated privileges or unreadable)\n' "$1"; }
info() { printf '  [INFO]    %s\n' "$1"; }

KREL="$(uname -r)"
ARCH="$(uname -m)"

printf '=== StallTrace Environment Preflight ===\n'
printf 'Date:   %s\n' "$(date -Is)"
printf 'User:   %s (uid=%s)\n' "$(id -un)" "$(id -u)"
printf 'Kernel: %s\n' "$KREL"
printf 'Arch:   %s\n\n' "$ARCH"

# 1. BTF availability
printf '%s\n' '--- 1. BTF Availability ---'
for btf in /sys/kernel/btf/vmlinux /sys/kernel/btf/ext4 /sys/kernel/btf/jbd2; do
    if [ -r "$btf" ]; then
        sz="$(wc -c < "$btf" 2>/dev/null || echo '?')"
        ok "$btf (readable, ${sz} bytes)"
    elif [ -e "$btf" ]; then
        priv "$btf exists but is not readable"
    else
        info "$btf not present (may be built into vmlinux or module not loaded)"
    fi
done
printf '\n'

# 2. Kernel configuration
printf '%s\n' '--- 2. Kernel Configuration ---'
CFG_SRC=""
CFG_CMD=""
if [ -r /proc/config.gz ]; then
    CFG_SRC="/proc/config.gz"
    CFG_CMD="zcat /proc/config.gz"
elif [ -r "/boot/config-${KREL}" ]; then
    CFG_SRC="/boot/config-${KREL}"
    CFG_CMD="cat /boot/config-${KREL}"
elif [ -r "/lib/modules/${KREL}/config" ]; then
    CFG_SRC="/lib/modules/${KREL}/config"
    CFG_CMD="cat /lib/modules/${KREL}/config"
elif [ -r "/lib/modules/${KREL}/build/.config" ]; then
    CFG_SRC="/lib/modules/${KREL}/build/.config"
    CFG_CMD="cat /lib/modules/${KREL}/build/.config"
fi

if [ -n "$CFG_SRC" ]; then
    ok "Kernel config source: $CFG_SRC"
    for sym in \
        CONFIG_BPF \
        CONFIG_BPF_SYSCALL \
        CONFIG_BPF_JIT \
        CONFIG_DEBUG_INFO_BTF \
        CONFIG_DEBUG_INFO_BTF_MODULES \
        CONFIG_FTRACE \
        CONFIG_FUNCTION_TRACER \
        CONFIG_DYNAMIC_FTRACE \
        CONFIG_KPROBES \
        CONFIG_EXT4_FS \
        CONFIG_JBD2 \
        CONFIG_CGROUPS \
        CONFIG_BLK_CGROUP \
        CONFIG_BLK_DEV_THROTTLING \
        CONFIG_CGROUP_WRITEBACK
    do
        val="$($CFG_CMD 2>/dev/null | grep -E "^${sym}=" | head -n1 || true)"
        if [ -n "$val" ]; then
            info "$val"
        else
            unset_val="$($CFG_CMD 2>/dev/null | grep -E "^# ${sym} is not set" | head -n1 || true)"
            if [ -n "$unset_val" ]; then
                warn "$unset_val"
            else
                info "$sym: not found in config"
            fi
        fi
    done
else
    priv "No readable kernel config (/proc/config.gz, /boot/config-${KREL}, /lib/modules/${KREL}/build/.config)"
fi
printf '\n'

# 3. Toolchain and libraries
printf '%s\n' '--- 3. Toolchain & Libraries ---'
for tool in clang llc llvm-strip bpftool gcc make pkg-config git; do
    if command -v "$tool" >/dev/null 2>&1; then
        ver="$("$tool" --version 2>/dev/null | head -n1 || true)"
        ok "$tool: $(command -v "$tool") (${ver})"
    else
        miss "$tool"
    fi
done

if command -v pkg-config >/dev/null 2>&1; then
    if pkg-config --exists libbpf 2>/dev/null; then
        ok "libbpf (pkg-config): $(pkg-config --modversion libbpf 2>/dev/null)"
    else
        warn "libbpf not found via pkg-config"
    fi
fi

for hdr in /usr/include/bpf/libbpf.h /usr/include/linux/bpf.h /usr/include/bpf/bpf.h; do
    if [ -r "$hdr" ]; then
        ok "Header: $hdr"
    else
        miss "Header: $hdr"
    fi
done
printf '\n'

# 4. cgroup v2 and ext4
printf '%s\n' '--- 4. cgroup v2 & ext4 ---'
if [ -d /sys/fs/cgroup ]; then
    fstype="$(stat -fc %T /sys/fs/cgroup 2>/dev/null || echo 'unknown')"
    if [ "$fstype" = "cgroup2fs" ]; then
        ok "/sys/fs/cgroup is cgroup2fs (unified cgroup v2)"
    else
        warn "/sys/fs/cgroup filesystem type is '$fstype' (expected cgroup2fs)"
    fi
    if [ -r /sys/fs/cgroup/cgroup.controllers ]; then
        ok "Root cgroup.controllers: $(cat /sys/fs/cgroup/cgroup.controllers)"
    else
        priv "/sys/fs/cgroup/cgroup.controllers"
    fi
else
    miss "/sys/fs/cgroup"
fi

if grep -qw ext4 /proc/filesystems 2>/dev/null; then
    ok "ext4 supported in /proc/filesystems"
else
    warn "ext4 not currently listed in /proc/filesystems (may be an unloaded module)"
fi

if [ -r /proc/mounts ]; then
    ext4_mounts="$(awk '$3 == "ext4" {print $2 " (" $1 ")"}' /proc/mounts | head -n 5)"
    if [ -n "$ext4_mounts" ]; then
        info "Active ext4 mounts (up to 5):"
        printf '%s\n' "$ext4_mounts" | sed 's/^/           /'
    else
        info "No active ext4 mounts found in /proc/mounts"
    fi
fi
printf '\n'

# 5. Tracepoints (tracefs / debugfs)
printf '%s\n' '--- 5. Tracepoint Availability ---'
TRACEFS=""
for candidate in /sys/kernel/tracing /sys/kernel/debug/tracing; do
    if [ -d "$candidate/events" ] && [ -r "$candidate/events" ]; then
        TRACEFS="$candidate"
        break
    fi
done

TP_LIST=(
    "syscalls/sys_enter_fsync"
    "syscalls/sys_exit_fsync"
    "syscalls/sys_enter_fdatasync"
    "syscalls/sys_exit_fdatasync"
    "ext4/ext4_sync_file_enter"
    "ext4/ext4_sync_file_exit"
    "jbd2/jbd2_start_commit"
    "jbd2/jbd2_commit_locking"
    "jbd2/jbd2_commit_flushing"
    "jbd2/jbd2_commit_logging"
    "jbd2/jbd2_end_commit"
    "jbd2/jbd2_run_stats"
    "jbd2/jbd2_handle_start"
    "jbd2/jbd2_handle_stats"
    "writeback/writeback_single_inode"
    "writeback/writeback_wait"
    "block/block_rq_issue"
    "block/block_rq_complete"
)

if [ -n "$TRACEFS" ]; then
    ok "Readable tracefs at $TRACEFS"
    for tp in "${TP_LIST[@]}"; do
        if [ -d "${TRACEFS}/events/${tp}" ]; then
            ok "tracepoint: $tp"
        else
            miss "tracepoint: $tp"
        fi
    done
else
    priv "tracefs (/sys/kernel/tracing/events or /sys/kernel/debug/tracing/events)"
    if [ -r /proc/kallsyms ]; then
        info "Fallback: checking __tracepoint_* symbols in /proc/kallsyms (formats require tracefs or BTF):"
        for tp in "${TP_LIST[@]}"; do
            tp_name="${tp#*/}"
            if grep -qw "__tracepoint_${tp_name}" /proc/kallsyms 2>/dev/null; then
                ok "tracepoint symbol (kallsyms): $tp"
            else
                miss "tracepoint symbol (kallsyms): $tp"
            fi
        done
    fi
fi
printf '\n'

# 6. Kernel function availability (BTF + kallsyms)
printf '%s\n' '--- 6. Kernel Function Availability ---'
FUNCS=(
    "ext4_sync_file"
    "jbd2_complete_transaction"
    "ext4_fc_commit"
    "jbd2_journal_commit_transaction"
    "journal_submit_inode_data_buffers"
    "journal_finish_inode_data_buffers"
    "__blk_throtl_bio"
    "blk_throtl_bio"
)

if command -v bpftool >/dev/null 2>&1 && [ -r /sys/kernel/btf/vmlinux ]; then
    BTF_FUNCS="$(bpftool btf dump file /sys/kernel/btf/vmlinux 2>/dev/null | grep -E "FUNC '([^']+)'" || true)"
    BTF_EXT4=""
    BTF_JBD2=""
    [ -r /sys/kernel/btf/ext4 ] && BTF_EXT4="$(bpftool btf dump file /sys/kernel/btf/ext4 2>/dev/null | grep -E "FUNC '([^']+)'" || true)"
    [ -r /sys/kernel/btf/jbd2 ] && BTF_JBD2="$(bpftool btf dump file /sys/kernel/btf/jbd2 2>/dev/null | grep -E "FUNC '([^']+)'" || true)"

    for fn in "${FUNCS[@]}"; do
        if printf '%s\n' "$BTF_FUNCS" | grep -qE "FUNC '${fn}'"; then
            ok "BTF (vmlinux): $fn"
        elif printf '%s\n' "$BTF_EXT4" | grep -qE "FUNC '${fn}'"; then
            ok "BTF (ext4): $fn"
        elif printf '%s\n' "$BTF_JBD2" | grep -qE "FUNC '${fn}'"; then
            ok "BTF (jbd2): $fn"
        else
            miss "BTF function not found: $fn"
        fi
    done
else
    warn "Cannot inspect BTF functions (bpftool or /sys/kernel/btf/vmlinux unavailable)"
fi

if [ -r /proc/kallsyms ]; then
    # Note: kptr_restrict may zero addresses, but symbol names are still listed when readable.
    if grep -qE '^[0-9a-fA-F]+ ' /proc/kallsyms 2>/dev/null; then
        ok "/proc/kallsyms is readable"
        for fn in "${FUNCS[@]}"; do
            if grep -qw "$fn" /proc/kallsyms 2>/dev/null; then
                info "kallsyms: $fn present"
            else
                info "kallsyms: $fn not found"
            fi
        done
    else
        priv "/proc/kallsyms (empty or restricted)"
    fi
else
    priv "/proc/kallsyms"
fi
printf '\n'

# 7. BPF privilege check (read-only capability inspection)
printf '%s\n' '--- 7. Current Process Capabilities ---'
if [ -r /proc/self/status ]; then
    grep -E '^(CapEff|NoNewPrivs):' /proc/self/status | sed 's/^/  [INFO]    /'
fi
if [ -r /proc/sys/kernel/unprivileged_bpf_disabled ]; then
    info "kernel.unprivileged_bpf_disabled = $(cat /proc/sys/kernel/unprivileged_bpf_disabled)"
fi
printf '\n=== End of Preflight ===\n'
