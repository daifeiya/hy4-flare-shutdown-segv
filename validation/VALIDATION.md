# Hy4-Flash Flare v0.7.10 Shutdown SEGV Fix — Isolated Validation Report

Date: 2026-12-25 (CST). Hostname, IP, username, and private absolute paths are omitted.

Candidate: `$WORK/v0710-20261225-segv/run/flare` (copied from isolated debug build)

- SHA-256: `e8315afcd89639b8fe21f6c5de8bdd8ac91a1b156b5d141c60b27655137b4753`
- Size: 921,680,208 bytes; ELF x86-64 with debug_info, not stripped
- Placement: `flare.placement.json` SHA-256 `fe27b19884710410c207e1336ec0008cd026268259bc78a4bebd6c19313ce0b7` (matches production)
- Patch: isolated A1 per-rank `Staging.ready` buffers, each allocated in its rank's `execution_context()`

Production binary `$WORK/flare` was never modified:

`c18bab1e280132dd21bdcffd59384e24013737ee1cdc7396160b530b8b5a423a`

## 1. Baseline and window preparation

- Baseline: `hy4-flare.service` active, backend `:8075/health` `{"status":"ok"}`, gateway health OK, GPUs 48517 MiB each.
- Stopped the gateway to unload `Hy4-Flash` cleanly (gateway unreachable during validation).
- Service stopped cleanly by unload: `inactive/dead`, `Result=success`, `ExecMainStatus=0`; no flare process; all 4 GPUs at 1 MiB.
- Logs/artifacts: private evidence archive.

## 2. GDB zero-UAF gate

Run: debug candidate under `gdb -batch` with diagnostic breakpoints (`0x468751`, `0x468842`; see `reproducer/gdb_count.py`) and `MALLOC_PERTURB_=165`, alternate port 18075.

- Startup: health ready after ~62 s (log `Startup complete 56.4s`); `HY4_API` warm 14/14: **6.89 s** (shell 6.96 s).
- Stop: SIGTERM sent; clean shutdown `[ OK ] Shut down server. 9.9s`; inferior exited normally (`GDB_RC=1` only because the gdb script issued `bt` after normal exit).
- Diagnostics (`DIAG_COUNTS_EXIT`): **`child_skip = 0`, `free_with_children = 0`**, `bt_dumps = 0`.
- Other counters: `CRecord total_calls=48310`, `flagged=32`, `exact80=32`; `P_PROP hits=148` (expected, no skipped frees).
- Log scan: 0 crash signatures; GPUs returned to 1 MiB; `journalctl -k` segfaults 0.
- Gate: **PASS**.

## 3. Stress matrix (sequential, no gdb)

All runs: cold start + 14/14 warm + SIGTERM; alternate port 18075; same production env (`PREFIX_CACHE_MEMORY=16G`, `MAX_CONCURRENCY=4`, etc.). `shutdown_ok=2` counts both pending and `[ OK ]` lines in logs.

### 3.1 `MALLOC_PERTURB_=165` — 5/5 PASS

| mode | idx | start | end | health | warm_rc | warm14 | warm_sec | stop | exit_code | shutdown_ok | log_seg | gpu_max_mib | klog_seg |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| perturb | 1 | 09:58:09 | 09:59:11 | 1 | 0 | yes | 4.38 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| perturb | 2 | 09:59:11 | 10:00:14 | 1 | 0 | yes | 4.38 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| perturb | 3 | 10:00:14 | 10:01:17 | 1 | 0 | yes | 4.38 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| perturb | 4 | 10:01:17 | 10:02:23 | 1 | 0 | yes | 4.39 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| perturb | 5 | 10:02:23 | 10:03:28 | 1 | 0 | yes | 4.37 | clean_wait | 0 | 2 | 0 | 1 | 0 |

### 3.2 Default malloc — 10/10 PASS

| mode | idx | start | end | health | warm_rc | warm14 | warm_sec | stop | exit_code | shutdown_ok | log_seg | gpu_max_mib | klog_seg |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| default | 1 | 10:03:31 | 10:04:34 | 1 | 0 | yes | 4.36 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| default | 2 | 10:04:34 | 10:05:36 | 1 | 0 | yes | 4.35 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| default | 3 | 10:05:36 | 10:06:39 | 1 | 0 | yes | 4.35 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| default | 4 | 10:06:39 | 10:07:42 | 1 | 0 | yes | 4.36 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| default | 5 | 10:07:42 | 10:08:44 | 1 | 0 | yes | 4.36 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| default | 6 | 10:08:44 | 10:09:47 | 1 | 0 | yes | 4.35 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| default | 7 | 10:09:47 | 10:10:50 | 1 | 0 | yes | 4.36 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| default | 8 | 10:10:50 | 10:11:53 | 1 | 0 | yes | 4.36 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| default | 9 | 10:11:53 | 10:12:55 | 1 | 0 | yes | 4.36 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| default | 10 | 10:12:55 | 10:13:58 | 1 | 0 | yes | 4.37 | clean_wait | 0 | 2 | 0 | 1 | 0 |

Summary: 15/15 stress runs exited 0, logged `[ OK ] Shut down server.`, zero log crash signatures, all GPUs returned to 1 MiB, `journalctl -k` segfaults 0 across the whole validation window. Warm 14/14 timing on the debug candidate was 4.35–4.39 s (consistent with production baseline 4.2–4.5 s).

## 4. Production restoration

- Verified no candidate/gdb/stress processes and GPUs at 1 MiB.
- Started gateway; `/health` → `OK`; a benign gateway request to `Hy4-Flash` succeeded in 45.4 s (cold start unloaded model), `/running` shows `Hy4-Flash` `state=ready`.
- Original `$WORK/flare` loaded; SHA-256 still `c18bab1e...`.
- Final state: `hy4-flare.service` `active/running`, `Result=success`, `ExecMainStatus=0`; backend `:8075/health` ok; 4 GPUs `48517 MiB`; warm 14/14 verified (0.35 s after `ExecStartPost` warm); gateway `/health` OK and `/running` Hy4-Flash ready; only production flare process present.
- No production binary, `ignition.toml`, service unit, or repository files were modified.

## 5. Raw evidence

Raw logs and per-run TSVs remain in the private evidence archive (not included):

- gdb run logs and diagnostics;
- `stress-perturb.tsv`, `stress-default.tsv`, per-run logs and warm logs;
- scripts/env (`env.sh`, `gdb_case.gdb`, `run_gdb.sh`, `stress.sh`).

Overall result: **ALL GATES PASSED** (GDB zero-UAF, 5/5 perturb, 10/10 default, production restored).

## 6. Stripped production artifact validation (2026-12-25 10:19–10:32)

Built from isolated patched source with default release profile (`strip="symbols"`), `CARGO_BUILD_JOBS=6`, isolated target:

- binary: `$WORK/v0710-20261225-segv/run/flare`
- SHA-256: `d6b69deae719e07f92802a20b12e1c334ffb2d2374d002d99107a9210516cb4a`
- size: 50,598,072 bytes; `file`: ELF 64-bit ... stripped
- placement: `fe27b19884710410c207e1336ec0008cd026268259bc78a4bebd6c19313ce0b7` (unchanged)

### 6.1 Default malloc — 10/10 PASS

| idx | start | end | health | warm_rc | warm14 | warm_sec | stop | exit | shutdown_ok | log_seg | gpu_max_mib | klog_seg |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 10:19:34 | 10:20:37 | 1 | 0 | yes | 4.57 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| 2 | 10:20:37 | 10:21:42 | 1 | 0 | yes | 4.36 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| 3 | 10:21:42 | 10:22:44 | 1 | 0 | yes | 4.35 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| 4 | 10:22:44 | 10:23:49 | 1 | 0 | yes | 4.36 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| 5 | 10:23:49 | 10:24:52 | 1 | 0 | yes | 4.35 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| 6 | 10:24:52 | 10:25:56 | 1 | 0 | yes | 4.33 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| 7 | 10:25:56 | 10:26:59 | 1 | 0 | yes | 4.35 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| 8 | 10:26:59 | 10:28:02 | 1 | 0 | yes | 4.36 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| 9 | 10:28:02 | 10:29:04 | 1 | 0 | yes | 4.35 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| 10 | 10:29:04 | 10:30:05 | 1 | 0 | yes | 4.36 | clean_wait | 0 | 2 | 0 | 1 | 0 |

### 6.2 `MALLOC_PERTURB_=165` — 2/2 PASS (optional)

| idx | start | end | health | warm_rc | warm14 | warm_sec | stop | exit | shutdown_ok | log_seg | gpu_max_mib | klog_seg |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 10:30:07 | 10:31:10 | 1 | 0 | yes | 4.38 | clean_wait | 0 | 2 | 0 | 1 | 0 |
| 2 | 10:31:10 | 10:32:12 | 1 | 0 | yes | 4.38 | clean_wait | 0 | 2 | 0 | 1 | 0 |

Raw logs (`stripped-default*.log`, `stripped-perturb*.log`, TSVs) remain in the private evidence archive.
