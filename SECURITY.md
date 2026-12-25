# Security and Sanitization Notes

## Intentionally excluded

This repository intentionally contains no authentication credentials, private keys, internal IP addresses, hostnames, usernames, private absolute paths, SSH configuration, gateway details, model weights, or raw personal logs. The validation and deployment reports are sanitized copies; raw evidence remains in a private archive.

The only potentially sensitive model of behavior is the reproducer itself: `reproducer/ctxprobe_wait.c` creates CUDA contexts, streams, a no-op PTX module, and pinned host memory, then intentionally triggers a `SIGSEGV` in `cuCtxDestroy_v2` on the affected driver. Run it only on idle GPUs in an approved maintenance window, never while production workloads are loaded.

## Reporting security issues

Report security concerns privately to the repository owner rather than opening a public issue with private environment details, host information, or logs. The driver UAF should be reported to NVIDIA through its appropriate support/security channel; the reproducer and root-cause analysis in this repository contain the technical details needed for such a report.

## Scope of the fix

The patch in `patch/hy4-engram-per-rank-ready.patch` is a Flare-side workaround that avoids the triggering cross-context wait pattern on 4-byte mapped pinned-host buffers. It does **not** fix the closed-source `libcuda.so.615.71.09` use-after-free. Re-run the reproducer and validation gates after any driver or CUDA upgrade.
