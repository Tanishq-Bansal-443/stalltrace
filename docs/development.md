# StallTrace Development Guide

This document describes the development workflow, directory conventions, and planned build/test structure for **StallTrace**.

> [!NOTE]
> StallTrace is currently at the **scaffolding / Milestone 0** stage. `make build` is a placeholder until Milestone 1 implementation begins.

---

## 1. Required Development Dependencies

To build and run StallTrace (once Milestone 1 begins), the target Linux environment needs:

- **Kernel:** Linux with BTF enabled (`/sys/kernel/btf/vmlinux`), `ext4`, `JBD2`, `cgroup v2` with `io` controller, and `blk-throttle` (`CONFIG_BLK_DEV_THROTTLING`).
- **Compiler & LLVM:** `clang` and `llvm` (`llc`, `llvm-strip`) for compiling eBPF C programs to BPF bytecode.
- **Userspace C toolchain:** `gcc` (or `clang`), `make`, `pkg-config`.
- **eBPF libraries & tools:** `libbpf` development headers (`libbpf-devel` on Fedora/RHEL, `libbpf-dev` on Debian/Ubuntu) and `bpftool` (for `vmlinux.h` generation and BPF skeleton generation).
- **Runtime privileges:** `CAP_BPF` + `CAP_PERFMON` / `CAP_SYS_ADMIN` (or `sudo`) to load eBPF programs, attach probes, and inspect `tracefs`.

Run the read-only preflight check at any time without elevated privileges:

```bash
make check
```

---

## 2. Repository Layout & Responsibilities

- `src/bpf/` — Kernel-side eBPF programs (`*.bpf.c`). Kept strictly separate from userspace code.
- `src/userspace/` — Userspace loader, ring-buffer consumer, event correlator, and diagnostic report generator.
- `src/common/` — Shared C headers/types defining the ABI between eBPF programs and userspace (e.g., ring-buffer event structs).
- `include/` — Public or userspace-only internal headers.
- `build/` — Generated build artifacts (`vmlinux.h`, `*.bpf.o`, `*.skel.h`, object files, binaries). Ignored by Git except `.gitkeep`.
- `benchmarks/wal/` — Standalone Application A (latency-sensitive WAL + `fsync`) benchmark, independent of tracing code.
- `benchmarks/workloads/` — Standalone Application B (background buffered writer) and experiment harness scripts.
- `tests/unit/` — Userspace unit tests (correlation logic, report formatting, drop handling) that do not require root or live kernel probes.
- `tests/integration/` — Kernel/eBPF integration tests requiring privileges and a controlled `ext4` + `cgroup v2` test environment.
- `scripts/` — Read-only preflight and helper scripts.

---

## 3. Build Workflow

- **Current state:** Only `make help`, `make check`, and `make clean` perform real work; `make build` prints a placeholder notice.
- **Planned Milestone 1+ workflow:**
  1. Generate `build/vmlinux.h` from `/sys/kernel/btf/vmlinux` using `bpftool btf dump file /sys/kernel/btf/vmlinux format c`.
  2. Compile each `src/bpf/*.bpf.c` to `build/*.bpf.o` with `clang -target bpf -O2 -g`.
  3. Generate `build/*.skel.h` skeletons using `bpftool gen skeleton`.
  4. Compile `src/userspace/*.c` with `gcc` and link against `libbpf`, outputting binaries into `build/`.

---

## 4. Testing Workflow

- **Unit tests (`tests/unit/`):** Will test userspace correlation state machines, 1-to-many transaction fan-out, and evidence-ledger generation using synthetic event streams—no root privileges required.
- **Integration tests (`tests/integration/`):** Will load compiled eBPF skeletons against controlled `ext4` + `cgroup v2` workloads and verify correlation against known ground truth.

*(No test targets exist yet; they will be added alongside Milestone 1+ code.)*

---

## 5. Adding a New eBPF Program

When adding a new eBPF component in future milestones:
1. **Verify kernel targets first:** Confirm the function or tracepoint in `/sys/kernel/btf/vmlinux`, `tracefs`, or kernel source, and record it in [docs/research-notes.md](docs/research-notes.md).
2. **Define shared event structs:** Place any ring-buffer event definitions in `src/common/` using fixed-width types (`__u32`, `__u64`, `__s32`) with explicit padding so kernel and userspace layouts match.
3. **Write the eBPF program:** Add `src/bpf/<name>.bpf.c` with `SEC(...)` annotations, license declaration (`GPL`), and explicit ring-buffer drop accounting if an allocation/reserve fails.
4. **Integrate in userspace:** Load via the generated `*.skel.h` in `src/userspace/`, attach explicitly, check all return codes, and handle ring-buffer events.

---

## 6. How Userspace Consumes BPF Events

Userspace components will:
- Use `libbpf`'s `ring_buffer__new()` and `ring_buffer__poll()` to consume structured events from eBPF ring buffers.
- Track per-probe drop counters (via BPF map/atomic counter) so any lost events are surfaced in the final diagnostic report as `NOT CHECKED` / incomplete trace warnings.
- Correlate events by `(dev, tid, ino, pid/tid, cgroup_id, ktime_ns)` in a transaction-oriented state table.

---

## 7. Documenting Kernel-Version Dependencies

Because kernel internal functions (`fentry`/`fexit` targets, inlining, struct fields) can change across kernel releases:
- Document the tested kernel version (e.g., `7.3.6-200.fc44.x86_64`) and any fragile attachment points directly in comments above the relevant `SEC(...)` probe.
- Record all verified and unverified interfaces in [docs/research-notes.md](docs/research-notes.md).
- Never assume CO-RE handles function renames, inlining, or signature changes automatically.
