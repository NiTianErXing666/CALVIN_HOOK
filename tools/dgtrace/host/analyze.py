#!/usr/bin/env python3
"""QTRB v2 trace analyzer for dgtrace.

Usage:
  analyze.py TRACE.bin --out DIR [--writer 0xd890] [--record 0x104f8]
             [--mem-max N] [--top 30]

Outputs under DIR:
  summary.json      counts, module base, top call targets
  top_targets.md    call-target census with arg samples
  calls.csv         every CALL record (module-relative offsets)
  fieldwrites.csv   calls to --writer: field, type, value, pc
  records.csv       calls to --record: kind, slot, pc
  mem.csv           MEM/MEMPC records (capped by --mem-max)

The parser follows qtrace/device/trace_format.h (little endian, STR interning).
"""
import argparse
import collections
import json
import os
import struct
import sys

K_META, K_STR, K_INSN, K_MEM, K_CALL, K_RET, K_JNI, K_JNIRET = 0, 1, 2, 3, 4, 5, 6, 7
K_END, K_TRUNC, K_BLOCK, K_MEMPC = 8, 9, 10, 11


class Reader:
    def __init__(self, data):
        self.d = data
        self.o = 0

    def u8(self):
        v = self.d[self.o]
        self.o += 1
        return v

    def u16(self):
        v = struct.unpack_from("<H", self.d, self.o)[0]
        self.o += 2
        return v

    def u32(self):
        v = struct.unpack_from("<I", self.d, self.o)[0]
        self.o += 4
        return v

    def u64(self):
        v = struct.unpack_from("<Q", self.d, self.o)[0]
        self.o += 8
        return v

    def raw(self, n):
        v = self.d[self.o:self.o + n]
        self.o += n
        return v

    def s(self):
        n = self.u16()
        if n == 0:
            return ""
        return self.raw(n).decode("utf-8", "replace")


def parse(path):
    data = open(path, "rb").read()
    if data[:4] != b"QTRB":
        raise SystemExit(f"{path}: not QTRB")
    r = Reader(data)
    r.o = 4
    version = 0
    strtab = {}
    meta = {}
    calls = []
    mems = []
    counts = collections.Counter()
    end = None
    seq = 0
    while r.o < len(data):
        try:
            kind = r.u8()
            if kind == K_STR:
                sid = r.u32()
                strtab[sid] = r.s()
            elif kind == K_META:
                version = r.u8()
                r.u16()
                meta["version"] = version
                meta["pid"] = r.u32()
                meta["tid"] = r.u32()
                meta["module"] = r.s()
                meta["target"] = r.s()
                meta["sig"] = r.s()
                meta["modules"] = r.s()
                if version >= 2:
                    meta["module_base"] = r.u64()
                    meta["tramp"] = r.u64()
                    meta["target_off"] = r.u32()
                    meta["patch_insns"] = r.u32()
            elif kind == K_INSN:
                r.u32()
                seq += 1
                r.u64(); r.u32(); r.u32()
                nchg = r.u8()
                r.raw(nchg * 17)
                r.u8()
                counts["insn"] += 1
            elif kind == K_MEM:
                r.u32()
                op = r.u8()
                addr = r.u64()
                size = r.u32()
                has = r.u8()
                # The value word is always present; has_value only says whether
                # the access fits a word (skipping it desyncs the stream).
                val = r.u64()
                if not has:
                    val = None
                s = r.s()
                counts["mem"] += 1
                if len(mems) < 2000000:
                    mems.append((None, op, addr, size, val, s))
            elif kind == K_CALL:
                r.u32()
                seq += 1
                pc = r.u64()
                tgt = r.u64()
                sym = r.u32()
                args = [r.u64() for _ in range(8)]
                ns = r.u8()
                strings = {}
                for _ in range(ns):
                    idx = r.u8()
                    strings[idx] = r.s()
                calls.append((seq, pc, tgt, sym, args, strings))
                counts["call"] += 1
            elif kind == K_RET:
                r.u32()
                seq += 1
                r.u64(); r.u64()
                has = r.u8()
                if has:
                    r.raw(16)
                r.s()
                counts["ret"] += 1
            elif kind == K_JNI:
                r.u32()
                n = r.u16()
                for _ in range(n):
                    r.u8(); r.u8(); r.s()
                counts["jni"] += 1
            elif kind == K_JNIRET:
                r.u32(); r.s()
                counts["jniret"] += 1
            elif kind == K_END:
                reason = r.u32(); insns = r.u64(); ret = r.u64(); s = r.s()
                end = {"reason": strtab.get(reason, f"#{reason}"), "insns": insns,
                       "ret": ret, "text": s}
                counts["end"] += 1
            elif kind == K_TRUNC:
                r.u64()
                counts["trunc"] += 1
            elif kind == K_BLOCK:
                r.u32()
                seq += 1
                r.u64(); r.u64()
                nchg = r.u8()
                r.raw(nchg * 17)
                counts["block"] += 1
            elif kind == K_MEMPC:
                seq += 1
                pc = r.u64(); op = r.u8(); addr = r.u64(); size = r.u32()
                has = r.u8()
                val = r.u64()
                if not has:
                    val = None
                counts["mem_pc"] += 1
                if len(mems) < 2000000:
                    mems.append((pc, op, addr, size, val, ""))
            else:
                counts[f"unknown_{kind}"] += 1
                break
        except (IndexError, struct.error):
            counts["parse_eof"] += 1
            break
    return {"meta": meta, "calls": calls, "mems": mems, "counts": counts,
            "end": end, "strings": strtab, "size": len(data), "version": version}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("trace")
    ap.add_argument("--out", required=True)
    ap.add_argument("--writer", default="auto")
    ap.add_argument("--record", default="auto")
    ap.add_argument("--mem-max", type=int, default=200000)
    ap.add_argument("--top", type=int, default=30)
    ap.add_argument("--filter", default="", help="regex over decoded call strings")
    ap.add_argument("--targets", default="", help="comma-separated module offsets")
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    t = parse(args.trace)
    meta = t["meta"]
    base = meta.get("module_base", 0)
    module = meta.get("module", "?")
    calls = t["calls"]

    def off(addr):
        return addr - base if base and addr >= base else None

    by_tgt = collections.Counter()
    samples = {}
    for seq, pc, tgt, sym, a, strs in calls:
        key = off(tgt)
        key = key if key is not None else f"ext:{t['strings'].get(sym, hex(tgt))}"
        by_tgt[key] += 1
        samples.setdefault(key, (seq, pc - base, a))

    # CSV: calls
    with open(os.path.join(args.out, "calls.csv"), "w") as f:
        f.write("seq,pc_off,tgt_off,tgt_sym,a0,a1,a2,a3,a4,a5,a6,a7,strings\n")
        for seq, pc, tgt, sym, a, strs in calls:
            to = off(tgt)
            f.write(f"{seq},{pc-base:#x},{to if to is not None else ''},"
                    f"{t['strings'].get(sym,'')},{','.join(hex(x) for x in a)},"
                    f"{json.dumps(strs, ensure_ascii=False)}\n")

    # top targets
    with open(os.path.join(args.out, "top_targets.md"), "w") as f:
        f.write(f"# {os.path.basename(args.trace)} — call targets\n\n")
        f.write(f"module={module} base={hex(base)} end={t['end']} "
                f"counts={dict(t['counts'])}\n\n")
        f.write("| # | target offset | calls | sample pc | sample args |\n")
        f.write("|---|---|---:|---|---|\n")
        for i, (key, n) in enumerate(by_tgt.most_common(args.top), 1):
            if isinstance(key, str):
                f.write(f"| {i} | {key} | {n} | - | - |\n")
                continue
            seq, pc, a = samples[key]
            f.write(f"| {i} | {key:#x} | {n} | {pc:#x} | "
                    f"{' '.join(hex(x) for x in a[:6])} |\n")

    # auto pick writer/record: writer = most frequent in-module target whose
    # sampled x1 looks like a byte-sized field and x2 like a small type.
    # Writer heuristic: an in-module target whose second argument spans many
    # byte-sized field numbers and whose third argument is a small type. This
    # separates the real slot writer from helpers that always pass one field.
    per_tgt_fields = collections.defaultdict(set)
    for seq, pc, tgt, sym, a, strs in calls:
        o = off(tgt)
        if o is None or not (0 <= a[1] < 0x100) or not (0 <= a[2] < 8):
            continue
        per_tgt_fields[o].add(a[1])

    def pick(name):
        if name == "writer":
            best = None
            for key, n in by_tgt.most_common():
                if not isinstance(key, int):
                    continue
                distinct = len(per_tgt_fields.get(key, ()))
                if distinct >= 8 and n >= 50:
                    score = distinct
                    if best is None or score > best[0]:
                        best = (score, key)
            return best[1] if best else None
        # record: writer not needed; evidence comes from the field-25/3 pair
        return None

    writer = pick("writer") if args.writer == "auto" else int(args.writer, 0)
    record = pick("record") if args.record == "auto" else int(args.record, 0)

    if writer is not None:
        with open(os.path.join(args.out, "fieldwrites.csv"), "w") as f:
            f.write("seq,pc_off,ctx,field,type,value\n")
            for seq, pc, tgt, sym, a, strs in calls:
                if off(tgt) != writer:
                    continue
                f.write(f"{seq},{pc-base:#x},{a[0]:#x},{a[1]},{a[2]},{a[3]:#x}\n")
    if record is not None:
        with open(os.path.join(args.out, "records.csv"), "w") as f:
            f.write("seq,pc_off,ctx,kind,slot\n")
            for seq, pc, tgt, sym, a, strs in calls:
                if off(tgt) != record:
                    continue
                f.write(f"{seq},{pc-base:#x},{a[0]:#x},{a[1]},{a[2]}\n")

    # filtered calls / selected targets (handy on multi-GB init traces)
    import re as _re
    pat = _re.compile(args.filter, _re.I) if args.filter else None
    want_targets = {int(x, 0) for x in args.targets.split(",") if x.strip()}
    fpath = os.path.join(args.out, "filtered_calls.csv")
    with open(fpath, "w") as f:
        f.write("seq,pc_off,tgt_off,args,strings\n")
        n = 0
        for seq, pc, tgt, sym, a, strs in calls:
            to = off(tgt)
            text = " ".join(str(v) for v in strs.values())
            if pat is not None and not pat.search(text):
                continue
            if want_targets and to not in want_targets:
                continue
            f.write(f"{seq},{pc-base:#x},{to if to is not None else ''},"
                    f"{' '.join(hex(x) for x in a[:6])},"
                    f"{json.dumps(strs, ensure_ascii=False)}\n")
            n += 1
            if n >= 20000:
                break

    # memory
    with open(os.path.join(args.out, "mem.csv"), "w") as f:
        f.write("pc_off,op,addr,size,value,text\n")
        for pc, op, addr, size, val, s in t["mems"][:args.mem_max]:
            po = (pc - base) if (pc and base and pc >= base) else ""
            f.write(f"{po if po == '' else hex(po)},{'w' if op else 'r'},"
                    f"{addr:#x},{size},{'' if val is None else hex(val)},"
                    f"{json.dumps(s, ensure_ascii=False)}\n")

    summary = {
        "trace": os.path.abspath(args.trace),
        "size": t["size"],
        "version": t["version"],
        "meta": meta,
        "counts": dict(t["counts"]),
        "end": t["end"],
        "writer": writer,
        "record": record,
        "top_targets": [{"target": k if isinstance(k, str) else hex(k), "calls": n}
                        for k, n in by_tgt.most_common(args.top)],
    }
    with open(os.path.join(args.out, "summary.json"), "w") as f:
        json.dump(summary, f, indent=1, ensure_ascii=False)
    print(json.dumps({k: v for k, v in summary.items() if k != "top_targets"},
                     ensure_ascii=False))
    print("top:", [(x["target"], x["calls"]) for x in summary["top_targets"][:10]])


if __name__ == "__main__":
    main()
