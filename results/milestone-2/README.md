# StallTrace — Milestone 2 Stage 5 Experimental Artifacts

Raw output preserved verbatim from the final controlled Stage 5 experiment executed on a single Fedora 44 Workstation host.

## Environment

- **OS:** Fedora 44 Workstation
- **Kernel:** `7.3.6-200.fc44.x86_64`
- **Filesystem:** `ext4` loopback image (`256 MiB`, mount option `-o nodelalloc`)
- **Block device:** `/dev/loop2` (`7:2`, discovered dynamically at runtime)
- **cgroup v2:** Dedicated temporary hierarchy with `+io +memory` enabled in `cgroup.subtree_control`
- **Script:** [stage5-m2-final.sh](../../scripts/stage5-m2-final.sh)

## Files

| Artifact | Description |
|---|---|
| `baseline.log` / `baseline-a-lat.csv` | Condition A: No `io.max`, App A (`fsync`) + App B (8 MiB async buffered writeback). |
| `throttled.log` / `throttled-a-lat.csv` | Condition B: App B `io.max wbps=524288`, App A (`fsync`) + App B writeback. |
| `throttled_idle.log` / `throttled_idle-a-lat.csv` | Condition C: App B `io.max wbps=524288`, App B idle (negative control), App A (`fsync`). |
| `dynamic_remove.log` / `dynamic_remove-a-lat.csv` | Condition D: Starts throttled (`wbps=524288`) + App B writeback; removes `io.max` mid-run (`wbps=max`). |
| `dynamic_remove-intervention-ns.txt` | Exact `CLOCK_MONOTONIC` timestamp (`15093022432187`) when `io.max` was removed in Condition D. |

## Measured Summary

| Condition | App A `fsync` p50 | App A `fsync` p95 | App A `fsync` max | Mapped TG Enq / Pops | `COMPLETE_CROSS_CGROUP` | Drops / Errors |
|---|---:|---:|---:|---:|---:|---:|
| Baseline (`CG_B=32425`) | `1.104 ms` | `1.402 ms` | `1.416 ms` | `0 / 0` | `0` | `0` |
| Throttled (`CG_B=33445`, `wbps=524288`) | `1.395 ms` | `2153.077 ms` | `12146.119 ms` | `96 / 96` | `2` (`tid=2, 3`) | `0` |
| Throttled idle (`CG_B=34523`) | `1.182 ms` | `1.319 ms` | `1.416 ms` | `0 / 0` | `0` | `0` |
| Dynamic remove (`CG_B=35543`) — Before (`n=2`) | `906.600 ms` | `906.600 ms` | `4644.596 ms` | `96 / 96` (total) | `3` (`tid=2, 3, 4`) | `0` |
| Dynamic remove (`CG_B=35543`) — After (`n=28`) | `1.230 ms` | `1.453 ms` | `1.513 ms` | — | — | `0` |

*Notes:*
- `INO_B=14` was created inside `appB` so initial `inode->i_wb` ownership matched `CG_B_ID` on 100% of observed writeback BIOs (`33/33` in baseline, `33/33` in throttled, `34/34` in dynamic removal).
- Pre-intervention sample size in Condition D is small (`n=2`) because the first two `fsync()` calls stalled across the 6-second removal mark.
- These artifacts reflect one Fedora host and loopback `ext4` configuration (`-o nodelalloc`); cumulative `throtl_sum` across parallel BIOs in raw logs is not wall-clock stall duration.

## Reproduction

```bash
make build
make test
./scripts/stage5-m2-final.sh
```
