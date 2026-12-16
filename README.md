# StallTrace

**Causal root-cause tracing of ext4 fsync stalls under cgroup I/O throttling using eBPF.**

StallTrace is an experimental Linux systems project investigating cross-cgroup I/O interference on shared ext4 filesystems.

It aims to trace the relationship between application-level fsync operations, JBD2 journal transactions, inode writeback waits, and cgroup-level I/O throttling.

The objective is to identify and explain the kernel-level mechanisms responsible for unexpectedly high fsync latency.

## Project goals

- Trace fsync and fdatasync operations.
- Associate waiting processes with JBD2 transactions.
- Investigate journal commit delays and inode writeback waits.
- Attribute relevant I/O activity to cgroups.
- Investigate block-layer throttling and its contribution to latency.
- Validate suspected interference through controlled experiments.

## Technology

- Linux
- eBPF
- C
- libbpf
- ext4
- JBD2
- cgroup v2

## Current status

Research and feasibility analysis completed. Implementation and experimental validation are pending.

**This project is under active development. Causal attribution is a research and engineering objective, not yet an established capability.**