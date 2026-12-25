# Hy4-Flash Flare v0.7.10 Shutdown SEGV Fix — Deployment Report

Date: 2026-12-25 (CST). Hostname, IP, username, and private absolute paths are omitted. Maintenance window: 10:19–10:34 CST.

## 1. Stripped production build

- Source: `$WORK/v0710-20261225-segv/src` (isolated A1 patch: 4 files).
- Command (with the toolchain environment loaded):

  ```bash
  CARGO_TARGET_DIR=$WORK/v0710-20261225-segv/target \
  CARGO_BUILD_JOBS=6 \
  cargo build --release --bin flare --manifest-path flare-cli/Cargo.toml --offline
  ```

  Default release profile, no debug/strip override.
- Result: `BUILD_RC=0` in 3m15.7s; only pre-existing 4 dead-code warnings in `roce_proxy/abi.rs`.
- Artifact: `$WORK/v0710-20261225-segv/target/release/flare`
  - size 50,598,072 bytes
  - SHA-256 `d6b69deae719e07f92802a20b12e1c334ffb2d2374d002d99107a9210516cb4a`
  - `file`: ELF 64-bit LSB pie executable, x86-64, dynamically linked, BuildID `78ed755548261ba58c0a71b9bf616c5f9fae1335`, **stripped**

## 2. Maintenance window stop

- Recorded baseline: production active, backend health ok, gateway OK, GPUs 48517 MiB.
- Stopped the gateway to unload Hy4-Flash cleanly (gateway unreachable afterward).
- Service became `inactive/dead`, `Result=success`, `ExecMainStatus=0`; no flare process; GPUs 1 MiB each.
- Did not force-kill anything; did not touch the production binary before validation.

## 3. Stripped artifact validation on alternate port 18075

- Exact stripped artifact copied to `$WORK/v0710-20261225-segv/run/flare` with matching placement `fe27b198...`.
- **10/10 default malloc PASS**: all cold start + warm 14/14 + SIGTERM exited 0, `[ OK ] Shut down server.`, 0 log crash signatures, 0 `journalctl -k` segfaults, GPUs returned 1 MiB; warm timings 4.33–4.57 s (run 1 cold first run 4.57 s, others 4.33–4.36 s).
- **2/2 `MALLOC_PERTURB_=165` PASS**: warm 4.38 s both; same clean/exit/GPU/journal checks.
- Logs/TSVs kept in the private evidence archive; table appended to `validation/VALIDATION.md`.
- Gate: **PASS**.

## 4. Deployment

- Backup created before install: `$WORK/flare.v0.7.10-c18bab1e.bak`
  - SHA-256 `c18bab1e280132dd21bdcffd59384e24013737ee1cdc7396160b530b8b5a423a` (verified equal to original).
  - Earlier v0.7.3 rollback binary also retained.
- Installed stripped artifact atomically via `flare.new.tmp` + `mv`, mode `0755` and ownership preserved.
- Production current:
  - `$WORK/flare` SHA-256 `d6b69deae719e07f92802a20b12e1c334ffb2d2374d002d99107a9210516cb4a`, stripped, 50,598,072 bytes.
  - `$WORK/flare.placement.json` unchanged, SHA-256 `fe27b19884710410c207e1336ec0008cd026268259bc78a4bebd6c19313ce0b7`.
- `ignition.toml`, service unit, and gateway config unchanged.

## 5. Patch export and provenance

- Exported all 4 changed files as `hy4-engram-per-rank-ready.patch` (SHA-256 `b0367e5e4da8c0e6b21c0ce0295dd261487958ab07cbbaa6bf0abd886c923f05`; the private deployment log records `git apply --check` passing against the original v0.7.10 base source).
- The private work repository retained uncommitted status/manifest/README updates and the isolated `v0710-20261225-segv/` worktree at deployment time; none of those private repository files are included here.
- `tools/verify-manifest.sh` reported all entries OK (`VERIFY_RC=0`) in the private work repository.

## 6. Production activation and final verification

- Started gateway; `/health` OK.
- Benign `Hy4-Flash` request through gateway succeeded in 53.6 s (cold start; production stripped binary loaded).
- Final checks:
  - gateway `/health` = `OK`; `/running` shows `Hy4-Flash` `state=ready`.
  - `hy4-flare.service` `active/running`, `Result=success`, `ExecMainStatus=0`.
  - backend `:8075/health` `{"status":"ok"}`.
  - 4 GPUs each `48517 MiB`.
  - warm 14/14 verified (`0.35 s` second pass after `ExecStartPost` warm).
  - production process is the installed `flare run ...` binary; no candidate/gdb/stress processes.
  - `journalctl -k` segfaults since 10:19 = 0.
  - backup `$WORK/flare.v0.7.10-c18bab1e.bak` retained, SHA-256 `c18bab1e...`.

## 7. Result

**DEPLOYMENT SUCCESSFUL.** All stripped validation gates passed and production is running the patched stripped binary. Rollback path remains `$WORK/flare.v0.7.10-c18bab1e.bak` plus the original placement; no backup deleted.

## 8. Notes

- The fix is a Flare-side workaround; the driver-side UAF remains in `libcuda.so.615.71.09` and must be re-tested on driver/CUDA upgrades.
- No credentials, private keys, internal IPs, hostnames, or model weights are included in this report or repository.
