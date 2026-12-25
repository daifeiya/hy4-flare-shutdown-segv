#!/usr/bin/env bash
# Build ctxprobe_wait.c and run the validated 2-context / 1-ready / 2-wait case.
# Usage: ./compile-and-run.sh [--compile-only]
#
# WARNING: the program intentionally triggers a SIGSEGV in cuCtxDestroy_v2 on
# the affected driver. Run only on idle GPUs in an approved maintenance window.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cuda_home="${CUDA_HOME:-/usr/local/cuda}"
cc="${CC:-gcc}"

if [[ ! -f "$here/ctxprobe_wait.c" ]]; then
    echo "error: ctxprobe_wait.c not found in $here" >&2
    exit 2
fi

include_flags=()
if [[ -f "$cuda_home/include/cuda.h" ]]; then
    include_flags+=("-I$cuda_home/include")
fi

echo "building $here/ctxprobe_wait" >&2
"$cc" -O2 -Wall -o "$here/ctxprobe_wait" "$here/ctxprobe_wait.c" "${include_flags[@]}" -lcuda

if [[ "${1:-}" == "--compile-only" ]]; then
    echo "compile-only: built $here/ctxprobe_wait" >&2
    exit 0
fi

echo "WARNING: running reproducer; expected to SIGSEGV in cuCtxDestroy_v2" >&2
set +e
MALLOC_PERTURB_=165 "$here/ctxprobe_wait" \
  --contexts 2 --context-mode device --ctx-flags 0x18 \
  --ready 1 --wait-contexts 2 --cycles 1
rc=$?
set -e
echo "ctxprobe_wait exit status: $rc (expected 139 = SIGSEGV)" >&2
exit "$rc"
