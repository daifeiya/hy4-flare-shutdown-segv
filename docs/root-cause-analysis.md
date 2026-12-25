# Root Cause Analysis — Hy4-Flash SM89 TP4 Shutdown SEGV

## 1. Executive summary

During graceful shutdown (`SIGTERM`) of the Flare v0.7.10 Hy4-Flash SM89 TP4 service, the process intermittently segfaulted or hung inside `cuCtxDestroy_v2` in the closed-source NVIDIA user-mode driver `libcuda.so.615.71.09`.

The confirmed root cause is a **use-after-free (UAF) in closed-source `libcuda.so.615.71.09`**, triggered by:

1. a 4-byte mapped pinned-host allocation `cuMemHostAlloc(size=4, flags=3)` (Flare `Engram::Staging.ready`, 8 buffers),
2. cross-context CUDA stream value operations (`cuStreamWriteValue32_v2` / `cuStreamWaitValue32_v2`) targeting that buffer from contexts other than the allocating context,
3. `cuMemFreeHost` freeing the parent propagation record `P` while skipping its child record `C`, leaving `C+0x168` dangling, and
4. later `cuCtxDestroy_v2` traversing `C` and dereferencing the freed `P`.

The failure is **not** caused by CUDA module unload, VMM/P2P mapping cleanup order, a read-only shared-host KV mapping, or a CUDA 13.2/13.4 ABI mismatch. An earlier module-unload attribution was withdrawn once all child-skip hits were shown to occur before the first `cuModuleUnload`.

## 2. Environment (sanitized)

| Component | Value |
|---|---|
| OS | Ubuntu 24.04, Linux x86-64 |
| GPU | 4 × NVIDIA RTX 4090 48 GB (SM89), TP4 in one process |
| Kernel module | Open NVIDIA kernel module 615.71.09 downloaded from the public repository [`Duanyll/open-gpu-kernel-modules`](https://github.com/Duanyll/open-gpu-kernel-modules) and locally rebuilt with the 48 GB VRAM / P2P unlock; `iommu=pt`; single-card capacity reported as 49140 MiB, BAR1 32768 MiB |
| User-mode driver | Closed-source `libcuda.so.615.71.09` (CUDA 13.4 UMD), unmodified NVIDIA binary |
| Application | Flare v0.7.10 + Hy4 runtime port (`89b7ab26`) |
| Workload | 4 ranks/contexts, Engram tables, resident graphs, VMM/P2P mappings, host prefix cache |
| Diagnostic method | Live `gdb` breakpoints on `libcuda` ELF offsets, pointer-chain dumps, `MALLOC_PERTURB_=165`, standalone CUDA Driver API reproducer |

Hostnames, IP addresses, usernames, and private paths are intentionally omitted. The crashing library is the stock closed-source user-mode component. Testing on a stock kernel module/driver is still required to rule out an interaction with the locally rebuilt kernel module.

## 3. Trigger in Flare

`Engram::Staging` in `helios/src/engram.rs` originally held:

```rust
struct Staging {
    data: PinnedHost,
    ready: PinnedHost,   // 4 bytes, cuMemHostAlloc(size=4, flags=3)
    error: Mutex<Option<Error>>,
}
```

For Hy4-Flash TP4 at startup:

- 4 Engram tables,
- `STAGING_FRAMES = 2`,
- `lanes = 1` per table,

giving **8** `ready` buffers. Each was allocated with `cuMemHostAlloc` using `CU_MEMHOSTALLOC_PORTABLE | CU_MEMHOSTALLOC_DEVICEMAP` (`flags=3`) while the first rank's context was current, then waited on by **all 4 rank contexts** via `Stream::wait_value` (`cuStreamWaitValue32_v2`).

The 12,976,128-byte `data` sibling buffers did not hit the child-skip condition; the bug is specific to the 4-byte ready mappings and stream value operations on them.

## 4. UAF mechanism

### 4.1 Record creation and propagation

1. `cuMemHostAlloc(size=4, flags=3)` creates the host allocation `H`.
2. Driver path `0x3431e0` propagates `H` into context-level engine entries (`0x342020` / `0x341c60`), creating one parent record `P` per other compatible context/engine entry:
   - 4 contexts → 3 `P` per ready buffer,
   - 2 contexts → 1 `P` per ready buffer.
3. Cross-context stream value operations create child records `C` under `P` with:
   - `C_B + 0x132 = 0x80` (flag byte; bit `0x2` is clear),
   - `C + 0x168 = P`.

### 4.2 Free path skips the child

On `cuMemFreeHost` (Flare `PinnedHost::drop`), the driver runs through:

```text
0x390200 -> 0x39f2d0 -> 0x2241a0 -> 0x3413d0 -> 0x340e30 -> 0x466f30 -> 0x468590
```

At `0x468842` / `0x46884f` the parent `P` is freed. For the child list, the check at `0x468744` (`test [C_B+0x132], 0x2`) is clear for `0x80`, so `0x468751` **skips** child `C`. `C+0x168` still points to the freed `P`.

Hit formula per 4-byte ready buffer:

```text
hits = max(0, wait_contexts - 1)
```

For production TP4: 8 ready buffers × (4 waiting contexts − 1) = **24** child-skip hits, exactly what live gdb counters observed.

### 4.3 Crash during context destruction

Later `cuCtxDestroy_v2` cleanup traverses orphan `C` and dereferences the freed parent `P`:

```text
0x374190 -> 0x3791e0 -> 0x2ad730 -> 0x2ab7a0 -> 0x467e50 -> 0x466f30 -> 0x468590
```

Since the freed `P` chunk may have been reused or poisoned, the observed outcomes vary:

| Offset (ELF) | Instruction / path | Observed fault or symptom |
|---|---|---|
| `0x4637da` | `mov 0x2e0(%rax),%rax; call *0x960(%rax)` | fault at `0x960` when field is NULL; `0x10000095f` when field is `0xffffffff`; garbage variants in kernel log |
| `0x46878e` | `mov 0x2e0(%rax),%rdi` after loading `[ [r12+0x168] + 0x48 ]` | fault at `0x2e0` when `Q = 0`; fault at `0xc0` when propagated to `0x380b70` |
| `0x380b70` | `mov (%rdi),%eax` with `rdi = 0xc0` | crash after the same `0x46878e` call sequence |
| `0x463396` | `pthread_spin_lock` inside `libcuda` | hang during context destroy (captured after forced `SIGTRAP`) |

All three fault sites dereference a pointer/field at `+0x2e0` (or a value derived from it), consistent with a freed or zeroed parent structure. Other threads were idle in `poll`/`pthread_cond_timedwait`; crashes occurred on the main thread in `cuCtxDestroy_v2`. No double destroy was observed; every destroyed `CUcontext` pointer was distinct.

### 4.4 Pointer-chain evidence

**Production binary crash (`0x46878e`, fault `0x2e0`):**

```text
r12 = A = 0x...037bd0 (the 0x238-byte record)
[r12+0x168] = L = 0x... (non-NULL)
[L+0x48]    = Q = 0
[Q+0x2e0]       -> fault at 0x2e0
rbx (context) +0xe0 = 0, +0x2e0 = 0
r14 +0x168 = 0, +0x2e0 = 0
```

**Instrumented crash with `MALLOC_PERTURB_=165` (`0x46878e`):**

```text
L = 0x...ed70
[L+0x48]   = 0xa5a5a5a5a5a5a5a5
L chunk header: size = 0x1201, tcache-like words at L+0/8, L+0x10 onward 0xa5 poison
```

This is direct evidence that `L` (the parent record) was freed and then reused/poisoned before `cuCtxDestroy_v2` read it. The same run reported `CHILD_SKIP=24` (`B132=0x80`) and `FREE_A_WITH_CHILDREN=0`.

**Default-malloc run:** `[L+0x48] = 0`, producing the NULL-based fault at `0x2e0`. Crash site, stack, and counts were otherwise identical. Intermittency is therefore decided by allocator reuse/content after the deterministic UAF, not by whether the UAF occurred.

### 4.5 Deterministic minimal reproducer

A standalone CUDA Driver API program (`reproducer/ctxprobe_wait.c`) reproduces the UAF without Flare:

- creates 2 contexts (`cuCtxCreate_v2` flags `0x18`), streams, and a no-op module per context;
- allocates one 4-byte mapped host buffer via `cuMemHostAlloc(4, flags=3)` on context 0;
- issues `cuStreamWriteValue32_v2` + `cuStreamWaitValue32_v2` on both contexts' streams;
- frees the host buffer with `cuMemFreeHost`;
- destroys both contexts with `cuCtxDestroy_v2`.

Exact command:

```bash
MALLOC_PERTURB_=165 ./ctxprobe_wait \
  --contexts 2 --context-mode device --ctx-flags 0x18 \
  --ready 1 --wait-contexts 2 --cycles 1
```

Observed:

- 1 `CHILD_SKIP` hit and 1 `FREE_A_WITH_CHILDREN` hit under gdb instrumentation;
- deterministic `SIGSEGV` in `cuCtxDestroy_v2` at `libcuda` ELF `0x4637da` (fault near `0x960`);
- 16/16 destroy-enabled hit cases crashed during the verification window (including cycles 3/10/50/100 and direct no-gdb runs);
- controls were clean: `--no-destroy` is clean **with** hits; `--no-wait`, `--wait-contexts 1`, and `--contexts 1` are clean with no hits;
- runtime ~1.1 s under gdb / ~1.8 s direct.

## 5. Ruled-out hypotheses

| Hypothesis | Evidence against |
|---|---|
| `cuModuleUnload` cleanup UAF | All 24 `CHILD_SKIP` / `FREE_A_WITH_CHILDREN` hits occur before the first `cuModuleUnload`; zero hits during unload. Earlier module-unload attribution was withdrawn. |
| VMM unmap order / cleanup omissions | 2540 `cuMemUnmap`, 1356 `cuMemRelease`, 1 `cuMemAddressFree`, 132 `cuGraphExecDestroy`, 132 `cuGraphDestroy` all returned 0; unmap-order, host-split mapping, and resident-graph replays ran ~700 clean cycles. |
| Normal multi-location mapping children | All drained; `child_head=0`. The 24 hits map to the 8 `Engram::Staging.ready` frees (3 hits each), not to the 12,976,128-byte `data` siblings or the VMM mapping plan. |
| Host-prefix `DeviceHostParts` drop | Prefix-cache-off A/B removed exactly 4 host-prefix chunks (2536 vs 2540 maps/unmaps) with no effect on the UAF. |
| Read-only/protected shared-host KV | Production had 2540 `cuMemSetAccess` descriptors, all `flags=3` RW; zero `PROT_READ`. Minimal read-only host mappings were clean with 0 hits. |
| Module load/unload context mismatch | Flare sets the rank context before module load and before unload; no mismatch observed. |
| CUDA 13.2/13.4 ABI mismatch | The crash is in the single closed-source 615.71.09 UMD library, reproducible with a minimal driver-API program; no ABI mismatch path implicated. |
| Concurrent loader/VMM setup race | Multithreaded load-phase replays (200 cycles, ~1.7M checked calls) were clean; crash occurs on the main thread during serial context destruction. |
| Mapping size / suballocator bin (`0x200`) | 4096-byte and 2 MiB ready buffers still crashed 1/1; defect is not limited to the 4-byte allocation size, though the 4-byte ready buffer is the production trigger. |
| `cuMemHostRegister` / removing `PORTABLE` / teardown order / skipping free (as standalone fixes) | Matrix cases B1/B2 shared, C1, and C2 still crashed (1/1 to 24/24). Only per-context ownership (A1), D event/copy sync, and B1/B2 **combined with** per-context ownership were clean. |

## 6. Key evidence references

Private evidence archive (not included in this repository):

- **Root-cause package** `hy4-segv-rootcause-20261224`:
  - `README.md` (§ "Root cause", stages 2–9, §18 closure),
  - `NOTES-sanitized.md`,
  - `gdb-diagnostic-v2/` … `gdb-diagnostic-v8/` (live counters and pointer dumps),
  - `dmesg-segfault-history.txt` (kernel records 2026-12-23 20:23 → 2026-12-24 21:01),
  - `minimal-repro/host-free-uaf/ctxprobe-wait/` (reproducer source, logs, live-run README).
- **Fix package** `hy4-segv-fix-20261225`:
  - `SUMMARY.md` (22-case bypass matrix),
  - `VALIDATION.md` (isolated debug + stripped-artifact validation),
  - `DEPLOYMENT.md` (maintenance-window deployment),
  - `hy4-engram-per-rank-ready.patch` (sha256 `b0367e5e…`).
- **Production kernel logs**: `libcuda.so.615.71.09` faults at `0x4637da`, `0x46878e`, `0x380b70`, and hangs during `cuCtxDestroy_v2`.

Sanitized copies are in `validation/`. Offsets and behavior are specific to `libcuda.so.615.71.09`; other driver versions may differ or not reproduce.

## 7. Conclusion and remaining risk

- The Flare-side A1 workaround eliminates the triggering pattern (`owner == waiter`) and passed all validation gates, including zero-UAF gdb counters, stress runs with and without `MALLOC_PERTURB_=165`, warm 14/14 checks, and clean production deployment.
- The underlying UAF remains present in closed-source `libcuda.so.615.71.09`. Re-run the reproducer and validation gates after any driver or CUDA upgrade.
- Suggested driver fixes: recursively destroy skipped children, clear/detach `C+0x168` before freeing `P`, or keep `P` alive by refcount.
