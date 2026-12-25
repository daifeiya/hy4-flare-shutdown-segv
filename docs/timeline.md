# Incident Timeline — 2026-12-23 → 2026-12-25

All dates are 2026; times are CST (UTC+8) where recorded. Hostnames, IPs, PIDs, and private paths are omitted. The sequence below is reconstructed from the sanitized root-cause and fix evidence packages.

## 2026-12-23 — first shutdown crashes

- Hy4-Flash SM89 TP4 (Flare v0.7.10 + Hy4 runtime port) is serving on 4 × RTX 4090 48 GB.
- Graceful shutdown (`SIGTERM` to `hy4-flare.service`) intermittently ends in `SIGSEGV` inside `libcuda.so.615.71.09`. Kernel logs show `flare` faults at `libcuda` offsets in the `0x4637da` / `0x46878e` / `0x380b70` family and an occasional NULL-IP fault or hang.
- Over the following day, 5 of 7 recorded stops crash and 2 exit cleanly; failed and clean stops take overlapping wall-clock time (9–15 s vs 8.2–15.1 s), so the crash happens at the end of teardown, not at signal arrival.
- Initial suspicion: VMM/P2P mapping teardown, module unload, or driver internal table exhaustion. Reducing the VMM handle estimate does not change reproduction.

## 2026-12-24 — live gdb capture and hypothesis elimination

- **Stage 2 — live gdb captures**: 22 fresh stop attempts → 2 `SIGSEGV` + 20 clean. Fresh crash sites:
  - debug binary: `libcuda` ELF `0x380b70`, fault `0xc0`, 3rd of 4 `cuCtxDestroy_v2`;
  - production binary: `libcuda` ELF `0x46878e`, fault `0x2e0`, 1st of 4 `cuCtxDestroy_v2`.
  - Main thread only; other threads idle; no double destroy.
  - Pointer chain at `0x46878e`: `[r12+0x168]` non-NULL, `[that+0x48] = 0`, next `+0x2e0` dereference faults.
  - All three known crash sites (`0x380b70`, `0x46878e`, `0x4637da`) dereference a `+0x2e0`-derived field; hang site `0x463396` observed in later diagnostics.
- **Stages 3–5 — driver-API replays**: standalone C replays of VMM/peer mappings, host placement, resident graphs, and multithreaded load phases ran ~700 clean cycles. Negative because they lacked 4-byte mapped pinned-host allocations plus cross-context stream value operations.
- **Stage 6 — instrumented production binary**: both default-malloc and `MALLOC_PERTURB_=165` attempts crashed on the 1st context destroy. Counters: `CHILD_SKIP=24` (`B132=0x80`), `FREE_A_WITH_CHILDREN=0`. With `MALLOC_PERTURB_=165`, the parent chunk showed `size=0x1201` and `0xa5` poison, confirming the parent record had been freed.
- **Stage 7 — 24 multi-mapping diagnostics**: 84 descriptor entries; 59/84 child-vs-parent mismatches; 23/24 parents had ≥1 mismatched child. A clean attempt hung in `pthread_spin_lock` at `0x463396`; another clean run showed `CHILD_SKIP=24`.
- **Stage 8 — read-only shared-host KV attribution**: refuted. Production had 2540 `cuMemSetAccess` descriptors, all RW (`flags=3`), zero read-only; minimal read-only host mappings were clean with 0 hits.
- **Stage 9 — detailed field dumps**: 24 child-skip hits = 8 offsets (`0x0..0xe00`, step `0x200`) × 3 descriptor values. All hits occur before `cuModuleUnload`, and map to the 8 `Engram::Staging.ready` 4-byte buffers (3 hits each); the large `data` siblings have 0 hits. Earlier module-unload attribution is withdrawn.

## 2026-12-25 early — corrected root cause and minimal reproducer

- **Closure (≈01:30 CST)**: corrected root cause confirmed — UAF in `libcuda.so.615.71.09` on 4-byte mapped pinned-host buffers with cross-context stream waits. Root cause documented in the root-cause package (`README.md` § "Root cause", §18).
- **Minimal reproducer** `ctxprobe_wait` verified during the maintenance window:
  - 2 contexts / 1 ready buffer / 2 waiters crashes deterministically under `MALLOC_PERTURB_=165` at `libcuda` base + `0x4637da` after 1 `CHILD_SKIP` + 1 `FREE_A_WITH_CHILDREN` hit;
  - 16/16 destroy-enabled hit cases crashed; `--no-destroy` is clean with hits; no-wait/wait1/1-context controls are clean.
- Production restored to active/ready; no source or driver change yet.

## 2026-12-25 09:44 — bypass matrix (22 cases)

- Ran 22 `ctxprobe_wait` variants under `MALLOC_PERTURB_=165` with gdb hit counters on every case.
- **CLEAN (0/0)**: A1 per-context (`A1_perctx_c4_r1`, `A1_perctx_c4_r8`), B1 per-context, B2 per-context, D event sync, D copy sync.
- **CRASH**: baseline, A2 shared-owner, B1/B2/B3 shared, C1 destroy-others-first, C2 skip-ready-free.
- Selected **A1** (per-rank ready buffers in each rank's `execution_context`): smallest change aligned with the `max(0, wait_contexts-1)` hit formula and requires no sync-primitive or teardown changes.

## 2026-12-25 09:58–10:13 — isolated debug validation

- Built patched debug candidate in an isolated tree; production binary untouched.
- gdb zero-UAF gate: `child_skip=0`, `free_with_children=0`; clean shutdown 9.9 s; warm 14/14 in 6.89 s; 0 kernel segfaults.
- Stress (cold start + warm 14/14 + SIGTERM): 5/5 `MALLOC_PERTURB_=165` and 10/10 default clean; all exits 0 with `[ OK ] Shut down server.`; warm 14/14 in 4.35–4.39 s; zero kernel segfaults.

## 2026-12-25 10:19–10:32 — stripped production artifact build and validation

- Built stripped release binary from isolated patched source (`BUILD_RC=0`, 3m15.7s): 50,598,072 bytes, SHA-256 `d6b69deae719e07f92802a20b12e1c334ffb2d2374d002d99107a9210516cb4a`, placement unchanged (`fe27b198…`).
- Validated on alternate port: 10/10 default malloc + 2/2 `MALLOC_PERTURB_=165` clean; warm 14/14 in 4.33–4.57 s; 0 kernel segfaults.

## 2026-12-25 10:19–10:34 — production deployment

- Maintenance window: gateway stopped/unloaded cleanly, service inactive, GPUs returned to 1 MiB.
- Backup of previous binary created and verified (`c18bab1e…`), then stripped patched artifact installed atomically (mode/ownership preserved).
- Gateway restarted; cold request succeeded; final state: gateway `/health` OK, Hy4-Flash `ready`, service `active/running` with `Result=success`, backend health ok, 4 GPUs at 48517 MiB, warm 14/14, `journalctl -k` segfaults since 10:19 = 0.
- Deployment successful; rollback backup retained.

## Follow-up

- Reproducer should also be run on a stock driver to rule out the locally rebuilt kernel module (downloaded from [`Duanyll/open-gpu-kernel-modules`](https://github.com/Duanyll/open-gpu-kernel-modules) and built with the 48 GB / P2P unlock).
- Re-run validation gates on any driver/CUDA upgrade.
