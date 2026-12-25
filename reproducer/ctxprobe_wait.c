/*
 * ctxprobe_wait.c - standalone reproducer for Flare's Engram ready-buffer path:
 *   4 active contexts (default cuCtxCreate_v2 flags=0x18)
 *   -> cuMemHostAlloc(4, flags=3) ready buffers on ctx0 (P children created)
 *   -> Stream::wait_value mimic: cuStreamWriteValue32_v2(...,0,0) +
 *      cuStreamWaitValue32_v2(stream, ready_dev, 0, 1) on each target stream
 *      (C records created via the same cuStreamWaitValue32_v2 path as v8)
 *   -> cuMemFreeHost ready/data -> expected 0x468751/0x468842 hits
 *   -> cuCtxDestroy_v2 (potential 0x4637da SEGV).
 *
 * SAFETY: creates CUDA contexts/streams/modules and pinned host memory.
 * Run ONLY in an approved maintenance window with hy4-flare.service inactive
 * and all GPUs idle.
 */
#define _POSIX_C_SOURCE 200809L
#include <cuda.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern CUresult CUDAAPI cuCtxCreate_v2(CUcontext *pctx, unsigned int flags, CUdevice dev);
extern CUresult CUDAAPI cuCtxDestroy_v2(CUcontext ctx);

static const char PTX_NOOP[] =
    ".version 8.0\n"
    ".target sm_80\n"
    ".address_size 64\n"
    ".visible .entry noop() { ret; }\n";

typedef struct {
    int contexts;
    int same_device;
    unsigned int ctx_flags;
    unsigned int stream_flags;
    int ready;
    bool data;
    size_t data_size;
    int wait_contexts; /* -1 = contexts */
    bool no_wait;
    bool no_destroy;
    int cycles;
} Options;

static Options g_opt;
static volatile sig_atomic_t g_cycle = 0;
static const char *g_phase = "init";

static void set_phase(int c, const char *p) { g_cycle = c; g_phase = p; }

static void crash_handler(int sig) {
    char buf[256];
    int n = snprintf(buf, sizeof(buf),
        "\nCRASH_SIGNAL sig=%d name=%s cycle=%d phase=%s\n",
        sig, strsignal(sig) ? strsignal(sig) : "?", (int)g_cycle, g_phase);
    if (n > 0) {
        ssize_t w = write(STDERR_FILENO, buf, (size_t)n);
        (void)w;
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static void install_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = crash_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    int sigs[] = {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL};
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); ++i) sigaction(sigs[i], &sa, NULL);
}

static const char *cu_name(CUresult rc) {
    const char *s = NULL;
    if (cuGetErrorName(rc, &s) == CUDA_SUCCESS && s) return s;
    return "?";
}

static int check(CUresult rc, const char *op) {
    if (rc == CUDA_SUCCESS) return 0;
    fprintf(stderr, "CUDA_ERROR op=%s rc=%d name=%s phase=%s cycle=%d\n",
            op, (int)rc, cu_name(rc), g_phase ? g_phase : "?", (int)g_cycle);
    fflush(stderr);
    return 1;
}

static void usage(const char *p) {
    fprintf(stdout,
        "Usage: %s [OPTIONS]\n"
        "  --contexts N          contexts/streams (default 4, 1..4)\n"
        "  --context-mode M      device|same (default device; same=all on dev 0)\n"
        "  --ctx-flags N         cuCtxCreate_v2 flags (default 0x18)\n"
        "  --stream-flags N      cuStreamCreate flags (default 1 = NON_BLOCKING)\n"
        "  --ready N             umber of 4B ready buffers (default 8)\n"
        "  --data                also allocate data sibling 12,976,128 B per ready\n"
        "  --data-size N         data sibling size (default 12976128)\n"
        "  --wait-contexts N     contexts/streams that write+wait (default all; 0..contexts)\n"
        "  --no-wait             skip cuStreamWriteValue32/waitValue32 (control)\n"
        "  --no-destroy          do not cuCtxDestroy_v2 per cycle\n"
        "  --cycles N            repeat cycles (default 1)\n", p);
}

static int parse_int(const char *s, long *out) {
    char *e = NULL; errno = 0; long v = strtol(s, &e, 0);
    if (errno || !e || *e || v < 0) return -1;
    *out = v; return 0;
}

static int parse_args(int argc, char **argv) {
    memset(&g_opt, 0, sizeof(g_opt));
    g_opt.contexts = 4;
    g_opt.same_device = 0;
    g_opt.ctx_flags = 0x18;
    g_opt.stream_flags = 1;
    g_opt.ready = 8;
    g_opt.data = false;
    g_opt.data_size = 12976128;
    g_opt.wait_contexts = -1;
    g_opt.no_wait = false;
    g_opt.no_destroy = false;
    g_opt.cycles = 1;
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        long v = 0;
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) { usage(argv[0]); exit(0); }
        else if (!strcmp(a, "--data")) g_opt.data = true;
        else if (!strcmp(a, "--no-wait")) g_opt.no_wait = true;
        else if (!strcmp(a, "--no-destroy")) g_opt.no_destroy = true;
        else if (!strcmp(a, "--contexts") && i + 1 < argc && !parse_int(argv[++i], &v)) g_opt.contexts = (int)v;
        else if (!strcmp(a, "--ctx-flags") && i + 1 < argc && !parse_int(argv[++i], &v)) g_opt.ctx_flags = (unsigned)v;
        else if (!strcmp(a, "--stream-flags") && i + 1 < argc && !parse_int(argv[++i], &v)) g_opt.stream_flags = (unsigned)v;
        else if (!strcmp(a, "--ready") && i + 1 < argc && !parse_int(argv[++i], &v)) g_opt.ready = (int)v;
        else if (!strcmp(a, "--data-size") && i + 1 < argc && !parse_int(argv[++i], &v)) g_opt.data_size = (size_t)v;
        else if (!strcmp(a, "--wait-contexts") && i + 1 < argc && !parse_int(argv[++i], &v)) g_opt.wait_contexts = (int)v;
        else if (!strcmp(a, "--cycles") && i + 1 < argc && !parse_int(argv[++i], &v)) g_opt.cycles = (int)v;
        else if (!strcmp(a, "--context-mode") && i + 1 < argc) {
            const char *m = argv[++i];
            if (!strcmp(m, "device")) g_opt.same_device = 0;
            else if (!strcmp(m, "same")) g_opt.same_device = 1;
            else { fprintf(stderr, "unknown context mode %s\n", m); return -1; }
        } else { fprintf(stderr, "bad arg: %s\n", a); return -1; }
    }
    if (g_opt.contexts < 1 || g_opt.contexts > 4) { fprintf(stderr, "--contexts must be 1..4\n"); return -1; }
    if (g_opt.ready < 0 || g_opt.ready > 64) { fprintf(stderr, "--ready must be 0..64\n"); return -1; }
    if (g_opt.cycles < 1 || g_opt.cycles > 1000) { fprintf(stderr, "--cycles must be 1..1000\n"); return -1; }
    if (g_opt.wait_contexts < -1) { fprintf(stderr, "--wait-contexts must be >=0\n"); return -1; }
    if (g_opt.wait_contexts < 0) g_opt.wait_contexts = g_opt.contexts;
    if (g_opt.wait_contexts > g_opt.contexts) g_opt.wait_contexts = g_opt.contexts;
    return 0;
}

typedef struct { CUcontext ctx; CUstream stream; CUmodule mod; CUfunction fn; int device; int active; } Ctx;
typedef struct {
    void *ready;
    CUdeviceptr ready_dev;
    void *data;
    CUdeviceptr data_dev;
} Pair;

static int run_cycle(int cyc) {
    int errors = 0;
    Ctx c[4];
    memset(c, 0, sizeof(c));
    Pair *pairs = NULL;
    int ctxs_done = 0;
    int ready_done = 0;

    set_phase(cyc, "cuInit");
    CUresult rc = cuInit(0);
    if (check(rc, "cuInit")) return 1;
    int dev_count = 0;
    if (check(cuDeviceGetCount(&dev_count), "cuDeviceGetCount")) return 1;
    if (!g_opt.same_device && dev_count < g_opt.contexts) {
        fprintf(stderr, "CUDA_ERROR device_count=%d < contexts=%d\n", dev_count, g_opt.contexts);
        return 1;
    }

    for (int ci = 0; ci < g_opt.contexts; ++ci) {
        int dev = g_opt.same_device ? 0 : ci;
        set_phase(cyc, "cuCtxCreate_v2");
        CUcontext ctx = NULL;
        rc = cuCtxCreate_v2(&ctx, g_opt.ctx_flags, dev);
        if (check(rc, "cuCtxCreate_v2")) { errors++; break; }
        c[ci].ctx = ctx;
        c[ci].device = dev;
        ctxs_done = ci + 1;
        printf("CTX_CREATE cycle=%d ci=%d device=%d flags=0x%x ctx=%p\n", cyc, ci, dev, g_opt.ctx_flags, (void *)ctx);
        if (check(cuCtxSetCurrent(ctx), "cuCtxSetCurrent")) { errors++; break; }
        set_phase(cyc, "cuStreamCreate");
        rc = cuStreamCreate(&c[ci].stream, g_opt.stream_flags);
        if (check(rc, "cuStreamCreate")) { errors++; break; }
        set_phase(cyc, "cuModuleLoadData");
        rc = cuModuleLoadData(&c[ci].mod, PTX_NOOP);
        if (check(rc, "cuModuleLoadData(noop)")) { errors++; break; }
        if (check(cuModuleGetFunction(&c[ci].fn, c[ci].mod, "noop"), "cuModuleGetFunction(noop)")) { errors++; break; }
        if (check(cuLaunchKernel(c[ci].fn, 1, 1, 1, 1, 1, 1, 0, c[ci].stream, NULL, NULL), "cuLaunchKernel(noop)")) { errors++; break; }
        if (check(cuStreamSynchronize(c[ci].stream), "cuStreamSynchronize(noop)")) { errors++; break; }
        c[ci].active = 1;
        printf("ACTIVITY cycle=%d ci=%d stream=%p mod=%p noop=%p launched=1\n",
               cyc, ci, (void *)c[ci].stream, (void *)c[ci].mod, (void *)c[ci].fn);
    }
    if (errors) goto cleanup;

    pairs = calloc((size_t)g_opt.ready, sizeof(Pair));
    if (!pairs) { fprintf(stderr, "OOM pairs\n"); errors++; goto cleanup; }

    set_phase(cyc, "cuMemHostAlloc");
    if (check(cuCtxSetCurrent(c[0].ctx), "cuCtxSetCurrent(ctx0)")) { errors++; goto cleanup; }
    for (int i = 0; i < g_opt.ready; ++i) {
        if (g_opt.data) {
            void *d = NULL;
            rc = cuMemHostAlloc(&d, g_opt.data_size, CU_MEMHOSTALLOC_PORTABLE | CU_MEMHOSTALLOC_DEVICEMAP);
            if (check(rc, "cuMemHostAlloc(data)")) { errors++; goto cleanup; }
            pairs[i].data = d;
            rc = cuMemHostGetDevicePointer_v2(&pairs[i].data_dev, d, 0);
            if (check(rc, "cuMemHostGetDevicePointer_v2(data)")) { errors++; goto cleanup; }
        }
        void *h = NULL;
        rc = cuMemHostAlloc(&h, 4, CU_MEMHOSTALLOC_PORTABLE | CU_MEMHOSTALLOC_DEVICEMAP);
        if (check(rc, "cuMemHostAlloc(ready)")) { errors++; goto cleanup; }
        pairs[i].ready = h;
        memset(h, 0, 4);
        rc = cuMemHostGetDevicePointer_v2(&pairs[i].ready_dev, h, 0);
        if (check(rc, "cuMemHostGetDevicePointer_v2(ready)")) { errors++; goto cleanup; }
        ready_done = i + 1;
        printf("PAIR cycle=%d pair=%d data=%p data_dev=0x%llx ready=%p ready_dev=0x%llx\n",
               cyc, i, pairs[i].data, (unsigned long long)pairs[i].data_dev, pairs[i].ready,
               (unsigned long long)pairs[i].ready_dev);
    }

    if (!g_opt.no_wait && g_opt.wait_contexts > 0) {
        set_phase(cyc, "cuStreamWriteWaitValue32");
        for (int ci = 0; ci < g_opt.wait_contexts; ++ci) {
            if (check(cuCtxSetCurrent(c[ci].ctx), "cuCtxSetCurrent(wait)")) { errors++; goto cleanup; }
            int launched = 0;
            for (int i = 0; i < g_opt.ready; ++i) {
                rc = cuStreamWriteValue32_v2(c[ci].stream, pairs[i].ready_dev, 0, 0);
                if (check(rc, "cuStreamWriteValue32_v2")) { errors++; goto cleanup; }
                rc = cuStreamWaitValue32_v2(c[ci].stream, pairs[i].ready_dev, 0, 1);
                if (check(rc, "cuStreamWaitValue32_v2")) { errors++; goto cleanup; }
                launched++;
            }
            if (check(cuStreamSynchronize(c[ci].stream), "cuStreamSynchronize(wait)")) { errors++; goto cleanup; }
            printf("WAIT cycle=%d ci=%d ctx=%p stream=%p ready_wait_count=%d synchronized=1\n",
                   cyc, ci, (void *)c[ci].ctx, (void *)c[ci].stream, launched);
        }
    } else {
        printf("WAIT cycle=%d skipped no_wait=%d wait_contexts=%d\n", cyc, (int)g_opt.no_wait, g_opt.wait_contexts);
    }

    set_phase(cyc, "cuMemFreeHost");
    if (check(cuCtxSetCurrent(c[0].ctx), "cuCtxSetCurrent(free)")) { errors++; goto cleanup; }
    for (int i = 0; i < g_opt.ready; ++i) {
        if (pairs[i].data) {
            rc = cuMemFreeHost(pairs[i].data);
            printf("FREE cycle=%d pair=%d which=data ptr=%p size=%zu rc=%d\n", cyc, i, pairs[i].data, g_opt.data_size, (int)rc);
            if (check(rc, "cuMemFreeHost(data)")) errors++;
            pairs[i].data = NULL;
        }
        if (pairs[i].ready) {
            rc = cuMemFreeHost(pairs[i].ready);
            printf("FREE cycle=%d pair=%d which=ready ptr=%p size=4 rc=%d\n", cyc, i, pairs[i].ready, (int)rc);
            if (check(rc, "cuMemFreeHost(ready)")) errors++;
            pairs[i].ready = NULL;
        }
    }

cleanup:
    for (int ci = 0; ci < ctxs_done; ++ci) {
        if (!c[ci].ctx) continue;
        if (check(cuCtxSetCurrent(c[ci].ctx), "cuCtxSetCurrent(cleanup)")) errors++;
        if (c[ci].mod) { cuModuleUnload(c[ci].mod); c[ci].mod = NULL; }
        if (c[ci].stream) { (void)cuStreamDestroy(c[ci].stream); c[ci].stream = NULL; }
    }
    if (pairs) {
        for (int i = 0; i < ready_done; ++i) {
            if (pairs[i].data) (void)cuMemFreeHost(pairs[i].data);
            if (pairs[i].ready) (void)cuMemFreeHost(pairs[i].ready);
        }
        free(pairs);
    }
    if (ctxs_done > 0 && !g_opt.no_destroy) {
        set_phase(cyc, "cuCtxDestroy_v2");
        for (int ci = 0; ci < ctxs_done; ++ci) {
            if (!c[ci].ctx) continue;
            (void)cuCtxSetCurrent(c[ci].ctx);
            rc = cuCtxDestroy_v2(c[ci].ctx);
            printf("CTX_DESTROY cycle=%d ci=%d ctx=%p rc=%d\n", cyc, ci, (void *)c[ci].ctx, (int)rc);
            if (check(rc, "cuCtxDestroy_v2")) errors++;
        }
    } else if (g_opt.no_destroy) {
        printf("NO_DESTROY cycle=%d contexts=%d\n", cyc, ctxs_done);
    }
    printf("CYCLE %d %s ready_allocated=%d errors=%d\n", cyc, errors == 0 ? "CLEAN" : "FAILED", ready_done, errors);
    fflush(stdout);
    return errors;
}

int main(int argc, char **argv) {
    install_handlers();
    if (parse_args(argc, argv)) return 2;
    printf("CTXWAIT_CASE begin contexts=%d mode=%s ctx_flags=0x%x stream_flags=0x%x ready=%d data=%d data_size=%zu wait_contexts=%d no_wait=%d no_destroy=%d cycles=%d\n",
           g_opt.contexts, g_opt.same_device ? "same" : "device", g_opt.ctx_flags, g_opt.stream_flags,
           g_opt.ready, (int)g_opt.data, g_opt.data_size, g_opt.wait_contexts, (int)g_opt.no_wait,
           (int)g_opt.no_destroy, g_opt.cycles);
    fflush(stdout);
    int total_errors = 0;
    for (int cyc = 1; cyc <= g_opt.cycles; ++cyc) {
        int e = run_cycle(cyc);
        total_errors += e;
        if (e) {
            printf("CYCLE %d failed errors=%d; stopping\n", cyc, e);
            fflush(stdout);
            break;
        }
    }
    set_phase(0, "done");
    printf("CTXWAIT_CASE end total_errors=%d\n", total_errors);
    fflush(stdout);
    return total_errors == 0 ? 0 : 1;
}
