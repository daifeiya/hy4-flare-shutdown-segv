# Fix Design — Per-Rank Ready Buffers (A1)

## 1. Summary

The shutdown `SIGSEGV` is caused by cross-context waits on 4-byte mapped pinned-host `Engram::Staging.ready` buffers, which create child records in `libcuda.so.615.71.09` that are not destroyed when `cuMemFreeHost` frees the parent. The A1 workaround makes each waiting rank own its own 4-byte `ready` buffer, allocated while that rank's `execution_context` is current and waited only by that same rank (`owner == waiter`).

Because no cross-context wait occurs on a per-rank buffer, no `B+0x132=0x80` child record is created under the propagated parent, so `CHILD_SKIP` and `FREE_A_WITH_CHILDREN` become 0.

Memory cost: one 4-byte mapped host word per waiting rank per staging frame. For TP4 with 4 tables × 2 frames × 4 ranks = 128 bytes total (4 × 8 × 4 B) instead of 32 bytes.

## 2. Changed files

Patch: [`patch/hy4-engram-per-rank-ready.patch`](../patch/hy4-engram-per-rank-ready.patch)

| File | Change |
|---|---|
| `helios/src/cuda.rs` | Add `mapped_host_buffer_on(context, nbytes)`: runs `allocate_host(nbytes, 3)` with `driver.with_context(context, ...)`, so the buffer is owned by (and freed under) the specified rank context. |
| `helios/src/engram.rs` | `Staging.ready` becomes `Vec<PinnedHost>`; `signal()` stores the generation into every per-rank word. `attach_readers` / `Shared` attachment take `rank_contexts: &[usize]` and validate its length. For a per-rank lane, allocate only that rank's context; for a shared lane, allocate one word per rank context. Reader setup selects `ready[0]` for a per-rank lane and `ready[binding.rank]` for a shared lane. |
| `helios/src/engram/prepared.rs` | Pass `&[manifest.context]` for the single-context prepared path. |
| `helios/src/runtime_core/model.rs` | Build `rank_contexts` from `model.ranks[local].execution_context()` for the loading group's ranks and pass it to `attach_readers`. |

No driver, kernel module, service unit, placement file, or synchronization primitive is changed. `Stream::wait_value`, teardown order, and `H` (host data) mappings stay as before.

## 3. Base and patch provenance

- Base: Flare v0.7.10, upstream commit `94820e10a32ce33f981276e3a321e67b62901800` (NVIDIA/hyperflare-inference).
- Hy4 runtime port: commit `89b7ab26c21bf85db1f97ecb5d36b6cc5a55b5a2`.
- Patch SHA-256: `b0367e5e4da8c0e6b21c0ce0295dd261487958ab07cbbaa6bf0abd886c923f05`.
- The private deployment log records `git apply --check` passing against the original v0.7.10 base source at deployment time. The patch is included verbatim from the validated fix artifact.

## 4. Apply and build

Run from the root of a Flare v0.7.10 + Hy4 runtime port tree (the directory that contains `helios/`):

```bash
git apply --check /path/to/hy4-engram-per-rank-ready.patch
git apply /path/to/hy4-engram-per-rank-ready.patch
```

Build the release binary (from the private deployment procedure; adapt paths and environment to your tree):

```bash
cargo build --release --bin flare --manifest-path flare-cli/Cargo.toml --offline
```

The validated build produced:

- binary size: 50,598,072 bytes, ELF 64-bit PIE x86-64, stripped;
- SHA-256: `d6b69deae719e07f92802a20b12e1c334ffb2d2374d002d99107a9210516cb4a`;
- placement file unchanged: `fe27b19884710410c207e1336ec0008cd026268259bc78a4bebd6c19313ce0b7`;
- previous production binary backup: `c18bab1e280132dd21bdcffd59384e24013737ee1cdc7396160b530b8b5a423a`.

No compiler warnings were introduced; only pre-existing dead-code warnings in `roce_proxy/abi.rs` were reported.

## 5. Why A1 vs alternatives

The 22-case matrix ran each variant in `ctxprobe_wait` under `MALLOC_PERTURB_=165` with gdb breakpoints on the child-skip and free-with-children paths. Verdicts require `CHILD_SKIP=0`, `FREE_A_WITH_CHILDREN=0`, no crash, and no hang.

| Variant | Design | Representative results (CHILD_SKIP / FREE_A_WITH_CHILDREN) | Verdict |
|---|---|---|---|
| **A1 (selected)** | One `ready` per rank, allocated in that rank's context; owner == waiter | `A1_perctx_c4_r1`: CLEAN 0/0; `A1_perctx_c4_r8`: CLEAN 0/0 | **PASS — selected** |
| A2 | Shared allocation, each rank waits its own word (owner != waiter for non-owner ranks) | `c2_r2`: CRASH 1/1; `c4_r4`: CRASH 3/3 | FAIL — confirms owner must equal waiter |
| B1 | `cuMemHostRegister(PORTABLE\|DEVICEMAP)` on aligned malloc instead of `cuMemHostAlloc` | shared: CRASH 1/1 and 24/24; per-context: CLEAN 0/0 | PASS only with per-context; adds registration lifecycle, doesn't avoid propagation by itself |
| B2 | `cuMemHostAlloc` without `PORTABLE` (`flags=2`) | shared: CRASH 1/1; per-context: CLEAN 0/0 | PASS only with per-context; changes mapping semantics and still needs A1 ownership |
| B3 | Enlarge ready buffer to 4096 B or 2 MiB | shared: CRASH 1/1 both | FAIL — not a suballocator-size issue |
| C1 | Destroy non-owner contexts before freeing ready buffers | CRASH 1/1 (`c2_r1`), 8/8 (`c4_r8`) at `0x46878e` | FAIL — crashes in first non-owner destroy before free |
| C2 | Skip `cuMemFreeHost` for ready buffers | CRASH 1/1 (`c2_r1`), 24/24 (`c4_r8`) at `0x46878e` | FAIL — context destroy still walks the skipped-child path; leaks memory |
| D1 | Replace stream value waits with CUDA events | CLEAN 0/0 (`c2_r1`, `c4_r8`) | PASS, but larger semantic change; latency and graph-capture concerns |
| D2 | Replace stream value waits with `cuMemcpyHtoDAsync` ready flags | CLEAN 0/0 (`c2_r1`, `c4_r8`) | PASS, but changes synchronization design and adds device-memory path |

A1 wins because it is the smallest change that fully works: it matches the observed hit formula, requires no synchronization-primitive rewrite, no teardown reordering, no leaked buffers, and adds only 128 bytes for this configuration. D1/D2 remain documented fallbacks if a future driver revision reintroduces a related issue or if cross-context waits are needed elsewhere.

## 6. Validation gates

A candidate must pass all of:

1. **gdb zero-UAF gate** on a debug build: `child_skip=0` and `free_with_children=0` across cold start + warm 14/14 + clean SIGTERM shutdown, with 0 crash signatures and 0 kernel segfaults.
2. **Stress**: cold start + warm 14/14 + SIGTERM, both default malloc and `MALLOC_PERTURB_=165`, all exits 0 with `[ OK ] Shut down server.`, GPUs return to 1 MiB, `journalctl -k` segfaults 0.
3. **Stripped production artifact**: repeat the stress matrix on the exact stripped binary and verify placement hash unchanged.
4. **Post-deployment health**: gateway `/health` OK, model `ready`, service `active/Result=success`, backend health ok, GPUs loaded, warm 14/14, kernel segfaults 0.

Results: all gates passed. See `validation/VALIDATION.md` and `validation/DEPLOYMENT.md`.

## 7. Limitations and residual risk

- This is a workaround, not a driver fix. Closed-source `libcuda.so.615.71.09` still contains the UAF; any other code path that creates a 4-byte mapped pinned-host buffer with cross-context stream waits could still trigger it.
- Validation ran on an environment with an open NVIDIA kernel module (615.71.09) downloaded from the public repository [`Duanyll/open-gpu-kernel-modules`](https://github.com/Duanyll/open-gpu-kernel-modules) and locally rebuilt with the 48 GB / P2P unlock. The reproducer should also be run on a stock driver to confirm the rebuild is not required.
- Crash offsets and behaviors are specific to `libcuda.so.615.71.09`; re-run the reproducer and gates on driver/CUDA upgrades.
