# Hy4-Flash CUDA UAF Bypass Matrix — Execution Summary

- Date: 2026-12-25 ~09:44 CST
- Environment: Ubuntu 24.04, 4 × RTX 4090 48 GB (SM89), closed-source `libcuda.so.615.71.09` (sha256 `85a8cc8c…00b4d9`), open kernel module 615.71.09 from [`Duanyll/open-gpu-kernel-modules`](https://github.com/Duanyll/open-gpu-kernel-modules) locally rebuilt with the 48 GB / P2P unlock
- Runner: private `run_matrix.sh` (not included): 22 cases, 33 s total, `MALLOC_PERTURB_=165`, gdb breakpoints installed on every case
- Raw results: private evidence archive only (`results/summary.tsv`, per-case console/diag logs); not included

## Matrix results

| # | Label | Result | CHILD_SKIP | FREE_A_WITH_CHILDREN | Verdict |
|---:|---|---|---:|---:|---|
| 1 | baseline_c2_r1_w2 | CRASH | 1 | 1 | EXPECTED |
| 2 | baseline_c4_r8_w4 | CRASH | 24 | 24 | EXPECTED |
| 3 | matrix_default_c2_r1_w2 | CRASH | 1 | 1 | EXPECTED |
| 4 | A1_perctx_c4_r1 | CLEAN | 0 | 0 | PASS |
| 5 | A1_perctx_c4_r8 | CLEAN | 0 | 0 | PASS |
| 6 | A2_shared_own_c2_r2 | CRASH | 1 | 1 | EXPECTED |
| 7 | A2_shared_own_c4_r4 | CRASH | 3 | 3 | EXPECTED |
| 8 | B1_register_shared_c2_r1 | CRASH | 1 | 1 | FAIL |
| 9 | B1_register_shared_c4_r8 | CRASH | 24 | 24 | FAIL |
| 10 | B1_register_perctx_c4_r1 | CLEAN | 0 | 0 | PASS |
| 11 | B2_noporta_shared_c2_r1 | CRASH | 1 | 1 | FAIL |
| 12 | B2_noporta_perctx_c4_r1 | CLEAN | 0 | 0 | PASS |
| 13 | B3_ready4096_shared_c2_r1 | CRASH | 1 | 1 | FAIL |
| 14 | B3_ready2M_shared_c2_r1 | CRASH | 1 | 1 | FAIL |
| 15 | C1_destroy_others_c2_r1 | CRASH | 1 | 1 | FAIL |
| 16 | C1_destroy_others_c4_r8 | CRASH | 8 | 8 | FAIL |
| 17 | C2_skip_free_c2_r1 | CRASH | 1 | 1 | FAIL |
| 18 | C2_skip_free_c4_r8 | CRASH | 24 | 24 | FAIL |
| 19 | D_event_shared_c2_r1 | CLEAN | 0 | 0 | PASS |
| 20 | D_event_shared_c4_r8 | CLEAN | 0 | 0 | PASS |
| 21 | D_copy_shared_c2_r1 | CLEAN | 0 | 0 | PASS |
| 22 | D_copy_shared_c4_r8 | CLEAN | 0 | 0 | PASS |

## Passing bypass candidates (CLEAN + 0/0, no crash/hang)

1. **A1 (owner == waiter, per-context allocation/wait/free)** — `A1_perctx_c4_r1`, `A1_perctx_c4_r8`.
2. **B1 register + per-context** — `B1_register_perctx_c4_r1` (`cuMemHostRegister PORTABLE|DEVICEMAP`; still creates P propagation but no C child with owner-only waits).
3. **B2 no-PORTABLE + per-context** — `B2_noporta_perctx_c4_r1` (`cuMemHostAlloc flags=0x2`; owner-only wait).
4. **D event sync** — `D_event_shared_c2_r1`, `D_event_shared_c4_r8` (no `cuStreamWrite/ WaitValue32`).
5. **D copy sync** — `D_copy_shared_c2_r1`, `D_copy_shared_c4_r8` (`cuMemcpyHtoDAsync` from ready host ptr; no stream value ops).

## Failed / non-bypass results and anomalies

- **A2** confirms non-owner single wait creates C: 1 hit (`c2_r2`) and 3 hits (`c4_r4`), both CRASH at `cuCtxDestroy_v2`.
- **B1 register shared** still triggers the UAF (1/1 at 2 contexts, 24/24 at 4 contexts × 8): registration of a portable 4 B host buffer does not avoid the propagation/child record path when cross-context waits are used.
- **B2 flags=2 shared** did not error; cross-context wait on non-PORTABLE mapped buffer still succeeded and crashed with 1/1. Only combining with per-context ownership (case 12) is clean.
- **B3** ready buffer sizes 4096 B and 2 MiB both still crash with 1/1: defect is not restricted to the 4 B / `0x200` suballocator bin.
- **C1 destroy-non-owner-first** crashed inside the first non-owner `cuCtxDestroy_v2` before any context-destroy line printed; `c2_r1` had 1/1, `c4_r8` had 8/8 (only first non-owner's 8 children, crash before reaching free/owner destroy). Crash site `libcuda+0x46878e`. Disposing non-owner contexts does not cleanly remove the child records first.
- **C2 skip-ready-free** crashed inside final `cuCtxDestroy_v2` (`libcuda+0x46878e`, `ctxprobe_matrix.c:555`) with 1/1 (`c2_r1`) and 24/24 (`c4_r8`): skipping `cuMemFreeHost` does not avoid the bug; context-destroy internal reclaim still walks the same child-skip path. (4 B × ready host buffers intentionally leaked in this variant.)
- All CLEAN cases show `DIAG_INSTALLED` in their diag files and exact `DIAG_COUNTS_EXIT {"child_skip": 0, "free_with_children": 0}`; gdb exit code 1 on clean runs is the known benign gdb batch exit status.
- P-propagation still observed in clean cases (e.g. A1 perctx 8/36 hits at `0x3431e0`), but no C-record/child-skip hits.

## Production isolation and restoration

- Pre-run: the production service was already `failed (core-dump)` since 04:15 CST; gateway `/running` was empty; GPUs showed 1 MiB each. Gateway was stopped cleanly; gateway HTTP 000 and service failed were confirmed before the matrix.
- Post-run restore: gateway started; `/health` OK; a benign request succeeded (HTTP 200); waited for `ExecStartPost` warm completion.
- Final verified state:
  - Gateway `/health` = OK; `/running` includes `Hy4-Flash` `state: ready`.
  - `hy4-flare.service` = active, `Result=success`.
  - Backend `http://localhost:8075/health` = `{"status":"ok"}`.
  - GPUs = `48517 MiB, 48517 MiB, 48517 MiB, 48517 MiB`.
  - Warm log count increased 41 → 42; latest `Hy4 TP4-8192 … 14/14，耗时 4.22 秒` (14/14, 4.22 s).
  - No leftover gdb/ctxprobe/matrix processes.
