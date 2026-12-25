# Hy4-Flash SM89 TP4 Shutdown SEGV — Root Cause, Workaround, and Validation

English | [简体中文](README.zh-CN.md)

This repository documents a reproducible shutdown `SIGSEGV` in the Hy4-Flash SM89 TP4 deployment (Flare v0.7.10), the root cause in the closed-source NVIDIA user-mode driver `libcuda.so.615.71.09`, a minimal standalone CUDA Driver API reproducer, a Flare-side workaround patch, and the validation/deployment evidence for that patch.

## Summary

| Item | Result |
|---|---|
| Symptom | Intermittent `SIGSEGV` (or hang) during `hy4-flare` shutdown, inside `cuCtxDestroy_v2` in `libcuda.so.615.71.09` |
| Root cause | Use-after-free in closed-source `libcuda.so.615.71.09`: a 4-byte mapped pinned-host `cuMemHostAlloc(size=4, flags=3)` buffer with cross-context stream waits leaves orphaned child records after `cuMemFreeHost`; `cuCtxDestroy_v2` later dereferences the freed parent |
| Flare trigger | `Engram::Staging.ready`: 8 × 4-byte mapped host buffers (4 tables × 2 frames × 1 lane), waited by all 4 rank contexts |
| Crash sites | `libcuda.so.615.71.09` ELF offsets `0x4637da`, `0x46878e`, `0x380b70`; hang observed at `0x463396` |
| Fix | A1: one `ready` mapping per waiting rank, allocated in that rank's `execution_context` (owner == waiter), eliminating cross-context wait child records |
| Patch | [`patch/hy4-engram-per-rank-ready.patch`](patch/hy4-engram-per-rank-ready.patch), SHA-256 `b0367e5e4da8c0e6b21c0ce0295dd261487958ab07cbbaa6bf0abd886c923f05` |
| Base | Flare v0.7.10 (`94820e10a32ce33f981276e3a321e67b62901800`) + Hy4 runtime port (`89b7ab26c21bf85db1f97ecb5d36b6cc5a55b5a2`) |
| Validation | gdb zero-UAF gate (`child_skip=0`, `free_with_children=0`); debug 5/5 perturb + 10/10 default; stripped production artifact 10/10 default + 2/2 perturb; 14/14 warm; 0 kernel segfaults |
| Deployment | 2026-12-25 maintenance window: backup, atomic install, gateway restart, final health checks passed |
| Reproducer | 2 contexts / 1 ready buffer / 2 waiters: `CHILD_SKIP=1`, deterministic `SIGSEGV` at `libcuda` base + `0x4637da` under `MALLOC_PERTURB_=165` |

## Incident timeline

- **2026-12-23**: shutdown `SIGSEGV` observed after the v0.7.10 rollout; kernel logs record intermittent `libcuda.so.615.71.09` faults.
- **2026-12-24**: live gdb capture isolated the crash to `cuCtxDestroy_v2`; VMM/P2P teardown, module-unload, read-only shared-host KV, and ABI hypotheses were tested and ruled out.
- **2026-12-25 early**: diagnostics mapped all 24 child-skip hits to the 8 `Engram::Staging.ready` buffers; standalone `ctxprobe_wait` reproduced the crash 16/16 under `MALLOC_PERTURB_=165`.
- **2026-12-25 09:44–10:34**: 22-case bypass matrix selected A1; isolated debug and stripped builds passed validation; the patch was deployed in a maintenance window and production was verified healthy.

Full timeline: [`docs/timeline.md`](docs/timeline.md).

## Root cause (summary)

`cuMemHostAlloc(size=4, PORTABLE|DEVICEMAP)` creates a mapped pinned-host allocation `H`. The driver's propagation path (`0x3431e0`) creates one parent record `P` per other compatible context/engine entry (4 contexts → 3 `P`; 2 contexts → 1 `P`). Cross-context `cuStreamWaitValue32_v2`/`cuStreamWriteValue32_v2` operations create child record `C` under `P` with flags `C_B+0x132 = 0x80` and `C+0x168 = P`. On `cuMemFreeHost`, the driver frees `P` at `0x468842/0x46884f` but at `0x468751` skips child `C` because `0x80` lacks bit `0x2`, leaving `C+0x168` dangling. Later `cuCtxDestroy_v2` walks orphan `C` and dereferences the freed `P`, producing a NULL/poison-pointer fault or a spinlock hang depending on allocator reuse.

Hit formula: `max(0, wait_contexts - 1)` per 4-byte ready buffer. Production: 4 contexts × 8 ready buffers × (4 − 1) = 24 hits. `MALLOC_PERTURB_=165` makes the standalone reproducer deterministic.

Details, pointer chains, crash instruction decoding, and ruled-out hypotheses: [`docs/root-cause-analysis.md`](docs/root-cause-analysis.md).

## Fix (summary)

A1 splits each staging frame's single 4-byte `ready` word into one mapped host buffer per waiting rank, allocated while that rank's `execution_context` is current. The host signal writes the generation to every per-rank word; each rank waits only on its own word, so `owner == waiter`. This removes the cross-context wait child records and drops `CHILD_SKIP` / `FREE_A_WITH_CHILDREN` to 0 without changing synchronization semantics or teardown ordering.

Why A1 was chosen over alternatives (B1/B2/B3/C1/C2/D): [`docs/fix.md`](docs/fix.md). The patch changes 4 files under `helios/src/` and adds 128 bytes of host memory per model (4 × 8 × 4 B).

## Repository layout

| Path | Contents |
|---|---|
| [`README.zh-CN.md`](README.zh-CN.md) | Simplified Chinese translation of this README |
| [`docs/root-cause-analysis.md`](docs/root-cause-analysis.md) | Technical root cause, pointer chains, crash offsets, ruled-out hypotheses, environment |
| [`docs/timeline.md`](docs/timeline.md) | 2026-12-23 → 2026-12-25 discovery, root cause, matrix, patch, validation, deployment |
| [`docs/fix.md`](docs/fix.md) | A1 design, changed files, patch application/build instructions, A1 vs B/C/D matrix |
| [`reproducer/ctxprobe_wait.c`](reproducer/ctxprobe_wait.c) | Standalone CUDA Driver API reproducer (exact copy from archived evidence) |
| [`reproducer/compile-and-run.sh`](reproducer/compile-and-run.sh) | Build script and exact 2-context/1-ready/2-wait run command |
| [`reproducer/README.md`](reproducer/README.md) | Reproducer usage, expected `CHILD_SKIP=1` + `SIGSEGV`, driver-version caveat |
| [`reproducer/gdb_count.py`](reproducer/gdb_count.py), [`reproducer/capture_case.gdb`](reproducer/capture_case.gdb) | Optional gdb instrumentation for hit counters and crash backtrace |
| [`patch/hy4-engram-per-rank-ready.patch`](patch/hy4-engram-per-rank-ready.patch) | Exact A1 patch (4 files) |
| [`validation/SUMMARY.md`](validation/SUMMARY.md) | Sanitized 22-case bypass matrix summary |
| [`validation/VALIDATION.md`](validation/VALIDATION.md) | Sanitized isolated debug and stripped-artifact validation report |
| [`validation/DEPLOYMENT.md`](validation/DEPLOYMENT.md) | Sanitized maintenance-window deployment report |
| [`SECURITY.md`](SECURITY.md) | Sanitization/security notes and reporting guidance |
| [`LICENSE`](LICENSE) | Apache License 2.0 |

## Reproduce

Requirements: Linux x86-64, CUDA driver headers and `libcuda` (tested with `libcuda.so.615.71.09` / CUDA 13.4 UMD), at least 2 GPUs for `--context-mode device`, and idle GPUs in a maintenance window.

```bash
cd reproducer
./compile-and-run.sh
# equivalent manual build + run:
gcc -O2 -Wall -o ctxprobe_wait ctxprobe_wait.c -I/usr/local/cuda/include -lcuda
MALLOC_PERTURB_=165 ./ctxprobe_wait \
  --contexts 2 --context-mode device --ctx-flags 0x18 \
  --ready 1 --wait-contexts 2 --cycles 1
```

Expected: 1 `CHILD_SKIP` and 1 `FREE_A_WITH_CHILDREN` hit, then `SIGSEGV` inside `cuCtxDestroy_v2` at `libcuda` base + `0x4637da` (fault near `0x960`). Offsets and behavior are specific to the driver version; see [`reproducer/README.md`](reproducer/README.md).

## Apply the fix and build

The patch applies to a Flare v0.7.10 source tree with the Hy4 runtime port applied (base commits above), from the repository root containing `helios/`:

```bash
git apply --check /path/to/hy4-engram-per-rank-ready.patch
git apply /path/to/hy4-engram-per-rank-ready.patch
cargo build --release --bin flare --manifest-path flare-cli/Cargo.toml --offline
```

Deployment notes and the exact artifact hashes from the validated build are in [`docs/fix.md`](docs/fix.md) and [`validation/DEPLOYMENT.md`](validation/DEPLOYMENT.md).

## Validation highlights

- **Bypass matrix (22 cases)**: A1 per-context (`A1_perctx_c4_r1`, `A1_perctx_c4_r8`) and D event/copy sync were CLEAN with `CHILD_SKIP=0` / `FREE_A_WITH_CHILDREN=0`; A2, B1/B2 shared, B3, C1, and C2 crashed with 1/1 to 24/24 hits.
- **Isolated debug build**: gdb gate `child_skip=0`, `free_with_children=0`; 5/5 `MALLOC_PERTURB_=165` + 10/10 default stress runs clean; warm 14/14 in 4.35–4.39 s; 0 kernel segfaults.
- **Stripped production artifact** (`d6b69dea…`): 10/10 default + 2/2 perturb clean; warm 14/14 in 4.33–4.57 s; 0 kernel segfaults.
- **Post-deployment**: gateway `/health` OK, Hy4-Flash `ready`, service `active/Result=success`, backend health ok, 4 GPUs at 48517 MiB, warm 14/14, `journalctl -k` segfaults = 0.

## Disclaimer and ownership

- The fault is a user-space use-after-free in **closed-source** `libcuda.so.615.71.09`. The patch is a **Flare-side workaround** that avoids the triggering pattern; it does **not** fix the driver. Any driver or CUDA upgrade must be re-tested against the reproducer and the validation gates.
- The test environment used an open NVIDIA kernel module (615.71.09) downloaded from the public repository [`Duanyll/open-gpu-kernel-modules`](https://github.com/Duanyll/open-gpu-kernel-modules) and locally rebuilt with the 48 GB / P2P unlock, together with the stock closed-source 615.71.09 / CUDA 13.4 user-mode library. Testing on a stock NVIDIA driver is still required to rule out any interaction with the rebuilt kernel module.
- Crash offsets and instruction sequences are specific to `libcuda.so.615.71.09` and may differ in other driver versions.
- The reproducer creates CUDA contexts and pinned host memory and is expected to crash the calling process. Run it only on idle GPUs in an approved maintenance window.
- This is an independent incident report. It is not affiliated with or endorsed by NVIDIA or the upstream Flare/Hy4 project owners. Third-party names and trademarks belong to their respective owners.

Security and sanitization notes: [`SECURITY.md`](SECURITY.md).

## License

Licensed under the [Apache License, Version 2.0](LICENSE). See [`LICENSE`](LICENSE) for the full text.
