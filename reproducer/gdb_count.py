import gdb
import json
import os
import time

# ctxprobe-wait counter: 0x468751 / 0x468842 hits, plus lightweight
# 0x46a380 flagged (a&0x80) C-record count and 0x3431e0 P-propagation count.

_TRACE_PATH = os.environ.get("HF_TRACE_FILE") or "/tmp/hy4-ctxprobe-wait.diag"
try:
    _f = open(_TRACE_PATH, "w", buffering=1)
except Exception:
    _f = open("/tmp/hy4-ctxprobe-wait-fallback.diag", "w", buffering=1)

counts = {"child_skip": 0, "free_with_children": 0, "bt_dumps": 0}
gdb._hf_counts = counts
crec_counts = {"total_calls": 0, "flagged": 0, "exact80": 0, "logged": 0, "a_hist": {}}
pprop_count = {"hits": 0, "logged": 0}
_installed = False
_base = None
_ev = 0


def next_ev():
    global _ev
    _ev += 1
    return _ev


def log(msg):
    try:
        line = "%s mono_ns=%d %s\n" % (time.strftime("%Y-%m-%dT%H:%M:%S"), time.monotonic_ns(), msg)
        _f.write(line)
        _f.flush()
    except Exception:
        pass


def read_bytes(addr, n):
    try:
        inf = gdb.selected_inferior()
        return bytes(inf.read_memory(addr, n))
    except Exception:
        return None


def read_u64(addr):
    b = read_bytes(addr, 8)
    return int.from_bytes(b, "little") if b is not None else None


def read_u16(addr):
    b = read_bytes(addr, 2)
    return int.from_bytes(b, "little") if b is not None else None


def read_u8(addr):
    b = read_bytes(addr, 1)
    return b[0] if b is not None else None


def fmt(v):
    return "NULL" if v is None else "0x%x" % v


def reg(name):
    try:
        v = gdb.parse_and_eval("$" + name)
        return int(v) & 0xFFFFFFFFFFFFFFFF
    except Exception:
        return None


def thread_info():
    try:
        t = gdb.selected_thread()
        tid = t.ptid[1] if t and len(t.ptid) > 1 and t.ptid[1] is not None else t.num
        return str(tid), str(t.name) if t.name else "?"
    except Exception:
        return "?", "?"


def add_or_none(a, b):
    if a is None or b is None:
        return None
    return (a + b) & 0xFFFFFFFFFFFFFFFF


def p_fields(P):
    fields = []
    if P is None:
        return fields
    for off, name in [(0x50, "P50"), (0x58, "P58"), (0x78, "P78"), (0x148, "P148"), (0x168, "P168")]:
        fields.append("%s=%s" % (name, fmt(read_u64(P + off))))
    PB = read_u64(P + 0x48)
    fields.append("PB=%s" % fmt(PB))
    if PB is not None:
        fields.extend([
            "PBa0=%s" % fmt(read_u64(PB + 0xa0)),
            "PB132=%s" % fmt(read_u8(PB + 0x132)),
            "PB2e0=%s" % fmt(read_u64(PB + 0x2e0)),
        ])
    peff = add_or_none(read_u64(PB + 0xa0) if PB is not None else None, read_u64(P + 0x50))
    fields.append("Peff=%s" % fmt(peff))
    return fields


def c_fields(C):
    fields = []
    if C is None:
        return fields
    for off, name in [(0x50, "C50"), (0x58, "C58"), (0x78, "C78"), (0x168, "C168"), (0x1f8, "C1f8")]:
        fields.append("%s=%s" % (name, fmt(read_u64(C + off))))
    CB = read_u64(C + 0x48)
    fields.append("CB=%s" % fmt(CB))
    if CB is not None:
        fields.extend([
            "CBa0=%s" % fmt(read_u64(CB + 0xa0)),
            "CB132=%s" % fmt(read_u8(CB + 0x132)),
            "CB2e0=%s" % fmt(read_u64(CB + 0x2e0)),
        ])
    ceff = add_or_none(read_u64(CB + 0xa0) if CB is not None else None, read_u64(C + 0x50))
    fields.append("Ceff=%s" % fmt(ceff))
    return fields


def maybe_bt(label, ev):
    if counts["bt_dumps"] >= 4:
        return
    counts["bt_dumps"] += 1
    try:
        out = gdb.execute("bt 9", to_string=True)
        log("BT_BEGIN label=%s ev=%d\n%sBT_END label=%s ev=%d" % (label, ev, out, label, ev))
    except Exception as e:
        log("BT_ERR label=%s ev=%d err=%s" % (label, ev, e))


class ChildSkipBP(gdb.Breakpoint):
    def __init__(self, addr):
        super().__init__("*0x%x" % addr, internal=True)

    def stop(self):
        counts["child_skip"] += 1
        hit = counts["child_skip"]
        ev = next_ev()
        try:
            if hit <= 30:
                P = reg("r12")
                C = reg("rax")
                tid, tname = thread_info()
                log("CHILD_SKIP ev=%d hit=%d thread=%s tid=%s P=%s C=%s" % (ev, hit, tname, tid, fmt(P), fmt(C)))
                log("CHILD_SKIP_P ev=%d hit=%d %s" % (ev, hit, " ".join(p_fields(P))))
                log("CHILD_SKIP_C ev=%d hit=%d %s" % (ev, hit, " ".join(c_fields(C))))
                maybe_bt("CHILD_SKIP", ev)
        except Exception as e:
            log("CHILD_SKIP_ERR ev=%d err=%s" % (ev, e))
        return False


class FreeCheckBP(gdb.Breakpoint):
    def __init__(self, addr):
        super().__init__("*0x%x" % addr, internal=True)

    def stop(self):
        try:
            P = reg("r12")
            if P is None:
                return False
            children = read_u64(P + 0x148)
            if not children:
                return False
            counts["free_with_children"] += 1
            hit = counts["free_with_children"]
            ev = next_ev()
            if hit <= 30:
                tid, tname = thread_info()
                log("FREE_A_WITH_CHILDREN ev=%d hit=%d thread=%s tid=%s P=%s children=%s" %
                    (ev, hit, tname, tid, fmt(P), fmt(children)))
                log("FREE_A_WITH_CHILDREN_P ev=%d hit=%d %s" % (ev, hit, " ".join(p_fields(P))))
                log("FREE_A_WITH_CHILDREN_C ev=%d hit=%d %s" % (ev, hit, " ".join(c_fields(children))))
        except Exception as e:
            log("FREE_A_ERR ev=%d err=%s" % (_ev, e))
        return False


class PPropBP(gdb.Breakpoint):
    def __init__(self, addr):
        super().__init__("*0x%x" % addr, internal=True)

    def stop(self):
        pprop_count["hits"] += 1
        if pprop_count["logged"] < 1:
            pprop_count["logged"] += 1
            try:
                tid, tname = thread_info()
                log("P_PROP hit=%d tid=%s thread=%s rdi=%s rsi=%s" %
                    (pprop_count["hits"], tid, tname, fmt(reg("rdi")), fmt(reg("rsi"))))
                out = gdb.execute("bt 8", to_string=True)
                log("P_PROP_BT_BEGIN\n%sP_PROP_BT_END" % out)
            except Exception as e:
                log("P_PROP_ERR err=%s" % e)
        return False


class CRecordBP(gdb.Breakpoint):
    def __init__(self, addr):
        super().__init__("*0x%x" % addr, internal=True)

    def stop(self):
        try:
            crec_counts["total_calls"] += 1
            rsi = reg("rsi")
            if rsi is None:
                return False
            a = read_u8(rsi + 0xa)
            key = fmt(a)
            crec_counts["a_hist"][key] = crec_counts["a_hist"].get(key, 0) + 1
            if a is None or not (a & 0x80):
                return False
            crec_counts["flagged"] += 1
            if a == 0x80:
                crec_counts["exact80"] += 1
            n = crec_counts["flagged"]
            if crec_counts["logged"] < 3:
                crec_counts["logged"] += 1
                tid, tname = thread_info()
                b0 = read_u8(rsi)
                b2 = read_u8(rsi + 2)
                b3 = read_u8(rsi + 3)
                a8 = read_u64(rsi + 0xa8)
                log("CREC_FLAGGED hit=%d total_calls=%d tid=%s thread=%s rsi=%s rdi=%s rdx=%s rcx=%s rax=%s b0=%s b2=%s b3=%s a=%s a8=%s" %
                    (n, crec_counts["total_calls"], tid, tname, fmt(rsi), fmt(reg("rdi")), fmt(reg("rdx")),
                     fmt(reg("rcx")), fmt(reg("rax")), fmt(b0), fmt(b2), fmt(b3), fmt(a), fmt(a8)))
                try:
                    out = gdb.execute("bt 10", to_string=True)
                    log("CREC_BT_BEGIN hit=%d\n%sCREC_BT_END hit=%d" % (n, out, n))
                except Exception as e:
                    log("CREC_BT_ERR hit=%d err=%s" % (n, e))
        except Exception as e:
            log("CREC_ERR total_calls=%d err=%s" % (crec_counts["total_calls"], e))
        return False


def find_libcuda_base():
    try:
        pid = gdb.selected_inferior().pid
        with open("/proc/%d/maps" % pid, "r") as f:
            for line in f:
                if "libcuda.so" not in line:
                    continue
                parts = line.split()
                if len(parts) >= 6 and parts[2] == "00000000":
                    return int(parts[0].split("-")[0], 16)
    except Exception:
        pass
    return None


def install():
    global _installed, _base
    if _installed:
        return True
    base = find_libcuda_base()
    if base is None:
        return False
    _base = base
    ChildSkipBP(base + 0x468751)
    FreeCheckBP(base + 0x468842)
    PPropBP(base + 0x3431e0)
    CRecordBP(base + 0x46a380)
    _installed = True
    log("DIAG_INSTALLED base=0x%x breakpoints=0x468751,0x468842 pprop=0x3431e0 crec=0x46a380" % base)
    return True


def on_new_objfile(event):
    try:
        fn = event.new_objfile.filename or ""
        if "libcuda.so" in fn and not _installed:
            install()
    except Exception:
        pass


def on_cont(event):
    if not _installed:
        install()


def on_exited(event):
    try:
        log("DIAG_COUNTS_EXIT %s" % json.dumps(counts, sort_keys=True))
        log("DIAG_CREC_COUNTS_EXIT %s" % json.dumps(crec_counts, sort_keys=True))
        log("DIAG_PPROP_COUNT %s" % json.dumps(pprop_count, sort_keys=True))
    except Exception:
        pass


gdb.events.new_objfile.connect(on_new_objfile)
gdb.events.cont.connect(on_cont)
gdb.events.exited.connect(on_exited)
log("DIAG_SCRIPT_LOADED path=%s" % _TRACE_PATH)
