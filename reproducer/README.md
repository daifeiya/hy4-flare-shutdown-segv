# Minimal Reproducer — `ctxprobe_wait`

Standalone CUDA Driver API reproducer for the `libcuda.so.615.71.09` shutdown UAF.

It creates two CUDA contexts, allocates one 4-byte mapped pinned-host buffer (`cuMemHostAlloc(size=4, flags=3)`), issues stream write/wait value operations from both contexts, frees the host buffer, and destroys the contexts. On the affected driver this leaves an orphaned child record whose freed parent is dereferenced during `cuCtxDestroy_v2`.

## Requirements

- Linux x86-64
- CUDA driver headers (`cuda.h`) and linkable `libcuda` (`-lcuda`)
- At least 2 visible GPUs for `--context-mode device`
- Idle GPUs in an approved maintenance window

The source is an exact copy of the archived evidence (`ctxprobe_wait.c`). `capture_case.gdb` was adjusted only to source `gdb_count.py` from the current directory instead of an absolute placeholder path.

## Build

```bash
cd reproducer
./compile-and-run.sh --compile-only

# or manually:
gcc -O2 -Wall -o ctxprobe_wait ctxprobe_wait.c -I/usr/local/cuda/include -lcuda
```

`CUDA_HOME` defaults to `/usr/local/cuda`; override it if headers live elsewhere. If `-lcuda` is not found, install the CUDA toolkit/driver development symlink or pass an appropriate `-L` path.

## Exact reproduction command

```bash
MALLOC_PERTURB_=165 ./ctxprobe_wait \
  --contexts 2 --context-mode device --ctx-flags 0x18 \
  --ready 1 --wait-contexts 2 --cycles 1
```

Or run the wrapper after building:

```bash
./compile-and-run.sh
```

The wrapper compiles with `gcc` and runs the exact command above. It intentionally does not suppress the expected crash exit status.

## Expected result

- One child-skip event and one free-with-children event are observed (`CHILD_SKIP=1`, `FREE_A_WITH_CHILDREN=1`).
- A `SIGSEGV` occurs inside `cuCtxDestroy_v2` at **`libcuda` base + `0x4637da`** (the `call *0x960(%rax)` family; fault address near `0x960`, or `0x10000095f` / garbage variants depending on allocator contents).
- Runtime is roughly 1–2 seconds.
- On 2026-12-25, 16/16 destroy-enabled hit cases crashed (including cycles 3/10/50/100 and direct no-gdb runs).

Example stdout shape:

```text
CTXWAIT_CASE begin contexts=2 mode=device ctx_flags=0x18 ...
CTX_CREATE cycle=1 ci=0 device=0 flags=0x18 ctx=0x...
...
PAIR cycle=1 pair=0 data=(nil) data_dev=0x0 ready=0x... ready_dev=0x...
WAIT cycle=1 ci=0 ctx=0x... stream=0x... ready_wait_count=1 synchronized=1
WAIT cycle=1 ci=1 ctx=0x... stream=0x... ready_wait_count=1 synchronized=1
FREE cycle=1 pair=0 which=ready ptr=0x... size=4 rc=0
CTX_DESTROY cycle=1 ci=0 ctx=0x... rc=0
CRASH_SIGNAL sig=11 name=Segmentation fault cycle=1 phase=cuCtxDestroy_v2
```

The crashing context index can vary; the fault is in `cuCtxDestroy_v2` on the `libcuda.so.615.71.09` offsets listed above.

## Optional gdb counters and backtrace

Run from this directory so `capture_case.gdb` can source `gdb_count.py`:

```bash
MALLOC_PERTURB_=165 gdb -batch -nx -x capture_case.gdb --args ./ctxprobe_wait \
  --contexts 2 --context-mode device --ctx-flags 0x18 \
  --ready 1 --wait-contexts 2 --cycles 1
```

The diagnostic script installs breakpoints at `libcuda` base + `0x468751` (child skip), `0x468842` (free with children), `0x3431e0` (P propagation), and `0x46a380` (C record check). It logs to `$HF_TRACE_FILE` (default `/tmp/hy4-ctxprobe-wait.diag`).

Expected diagnostic lines:

```text
DIAG_INSTALLED base=0x... breakpoints=0x468751,0x468842 pprop=0x3431e0 crec=0x46a380
CHILD_SKIP ev=... hit=1 ...
FREE_A_WITH_CHILDREN ev=... hit=1 ...
DIAG_COUNTS_EXIT {"bt_dumps": ..., "child_skip": 1, "free_with_children": 1}
```

A gdb batch exit code of 1 on a clean/control run is a known benign status from the script's post-run `bt` command.

## Controls

| Command variation | Expected |
|---|---|
| `--no-destroy` | Process exits cleanly; `CHILD_SKIP` / `FREE_A_WITH_CHILDREN` hits still occur (UAF created, not triggered) |
| `--no-wait` | Clean; 0 hits |
| `--wait-contexts 1` | Clean; 0 hits (owner == waiter) |
| `--contexts 1` | Clean; 0 hits |
| default allocation, no `MALLOC_PERTURB_` | Crash is still possible but less deterministic; `MALLOC_PERTURB_=165` makes hit/reuse behavior deterministic |

## Driver-version caveat

All offsets (`0x4637da`, `0x46878e`, `0x380b70`, `0x463396`, `0x468751`, `0x468842`, `0x3431e0`, `0x46a380`) are ELF/file offsets relative to the specific `libcuda.so.615.71.09` (CUDA 13.4 UMD) tested. They will differ on other driver builds, and other builds may not exhibit the same behavior. The source program itself is version-independent CUDA Driver API usage.

## Safety

- The program creates CUDA contexts, streams, a no-op PTX module, and pinned host memory, then intentionally crashes the calling process.
- It does not modify files or persistent device state, but do not run it while a production model is loaded (memory/context activity may disturb the service).
- Run only on idle GPUs in an approved maintenance window.
