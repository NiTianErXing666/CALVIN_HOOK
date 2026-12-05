#!/usr/bin/env python3
"""Annotate xdec IL with qtrace dataflow facts.

qtrace records *what actually happened*: executed PC, register deltas, memory
reads/writes with values, call arguments and returns. xdec lifts the same PCs
into a typed SSA IR. This tool joins them by module offset and writes one JSON
document per trace:

    qtrace_ir.py trace.bin --image libfoo.so --entry 0x780 -o trace.ir.json

Each instruction carries both views:

    {"pc": 0x7b0, "asm": "bl ...", "il": ["%16 = call:i64 ..."],
     "ssa": ["%16 = call:i64 ..."], "regs": {"x0": [0, ...]},
     "mem": [{"op": "r", "addr": ..., "size": 8, "value": ...}],
     "call": {"target": ..., "args": [...], "strings": {"x0": "\"/proc/self/maps\""}}}

The IL comes from `xdec observe --to ssa --out DIR` (or `--il DIR` to reuse a
dump). Only the executed path is annotated; the IL may contain more blocks
(static discovery) - those are kept in `lifted_blocks` for reference.
"""

from __future__ import annotations

import argparse
import bisect
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

KIND_META, KIND_STR, KIND_INSN, KIND_MEM, KIND_CALL, KIND_RET = 0, 1, 2, 3, 4, 5
KIND_JNI, KIND_JNIRET, KIND_END, KIND_TRUNC = 6, 7, 8, 9


class Reader:
    def __init__(self, data: bytes):
        self.data = data
        self.at = 0
        self.strings = [""]

    def read(self, n: int) -> bytes:
        if self.at + n > len(self.data):
            raise EOFError("truncated QTRB")
        out = self.data[self.at:self.at + n]
        self.at += n
        return out

    def u8(self) -> int:
        return self.read(1)[0]

    def u16(self) -> int:
        return struct.unpack("<H", self.read(2))[0]

    def u32(self) -> int:
        return struct.unpack("<I", self.read(4))[0]

    def u64(self) -> int:
        return struct.unpack("<Q", self.read(8))[0]

    def string(self) -> str:
        n = self.u16()
        return self.read(n).decode("utf-8", "replace") if n else ""

    def set_string(self, sid: int, value: str) -> None:
        if len(self.strings) <= sid:
            self.strings.extend([""] * (sid + 1 - len(self.strings)))
        self.strings[sid] = value

    def s(self, sid: int) -> str:
        return self.strings[sid] if sid < len(self.strings) else ""


def parse_qtrb(path: Path):
    data = path.read_bytes()
    if data[:4] != b"QTRB":
        raise SystemExit(f"{path}: not a QTRB trace")
    r = Reader(data[4:])
    meta = {"version": 0}
    events = []  # in file order: ("insn"|"mem"|"call"|"ret"|"end"|"jni", record)
    while r.at < len(r.data):
        kind = r.u8()
        if kind == KIND_META:
            meta["version"] = r.u8()
            r.u16()
            meta["pid"] = r.u32()
            meta["tid"] = r.u32()
            meta["module"] = r.string()
            meta["target"] = r.string()
            meta["signature"] = r.string()
            meta["modules"] = r.string()
            if meta["version"] >= 2:
                meta["base"] = r.u64()
                meta["tramp"] = r.u64()
                meta["target_off"] = r.u32()
                meta["patch"] = r.u32()
        elif kind == KIND_STR:
            sid = r.u32()
            r.set_string(sid, r.string())
        elif kind == KIND_INSN:
            rec = {"n": r.u32(), "pc": r.u64(), "sym_id": r.u32(),
                   "asm_id": r.u32()}
            nchg = r.u8()
            rec["chg"] = [(r.u8(), r.u64(), r.u64()) for _ in range(nchg)]
            rec["flags"] = r.u8()
            rec["sym"] = r.s(rec["sym_id"])
            rec["asm"] = r.s(rec["asm_id"])
            events.append(("insn", rec))
        elif kind == KIND_MEM:
            rec = {"n": r.u32(), "write": bool(r.u8()), "addr": r.u64(),
                   "size": r.u32(), "has_value": bool(r.u8()), "value": r.u64()}
            rec["text"] = r.string()
            events.append(("mem", rec))
        elif kind == KIND_CALL:
            rec = {"n": r.u32(), "pc": r.u64(), "target": r.u64(),
                   "sym_id": r.u32(), "args": [r.u64() for _ in range(8)]}
            nstr = r.u8()
            rec["strings"] = {r.u8(): r.string() for _ in range(nstr)}
            rec["sym"] = r.s(rec["sym_id"])
            events.append(("call", rec))
        elif kind == KIND_RET:
            rec = {"n": r.u32(), "pc": r.u64(), "x0": r.u64(),
                   "has_q0": bool(r.u8())}
            if rec["has_q0"]:
                rec["q0"] = (r.u64(), r.u64())
            rec["text"] = r.string()
            events.append(("ret", rec))
        elif kind == KIND_JNI:
            rec = {"n": r.u32(), "args": []}
            for _ in range(r.u16()):
                rec["args"].append({"index": r.u8(), "type": chr(r.u8() or 63),
                                    "text": r.string()})
            events.append(("jni", rec))
        elif kind == KIND_JNIRET:
            events.append(("jniret", {"n": r.u32(), "text": r.string()}))
        elif kind == KIND_END:
            reason = r.s(r.u32())
            insns = r.u64()
            ret = r.u64()
            text = r.string()
            events.append(("end", {"reason": reason, "insns": insns,
                                   "ret": ret, "text": text}))
        elif kind == KIND_TRUNC:
            events.append(("trunc", {"total": r.u64()}))
        else:
            break
    return meta, events


# ---------------------------------------------------------------------------
# xdec IL dump parsing.

BLOCK_RE = re.compile(r"^\s*block\s+(\S+)\s+@(0x[0-9a-fA-F]+)\.\.(0x[0-9a-fA-F]+)")
PC_RE = re.compile(r"^\s*@(0x[0-9a-fA-F]+)\s*$")
FUNC_RE = re.compile(r"^function\s+@(0x[0-9a-fA-F]+)")


def parse_il(path: Path):
    """Returns (blocks, pc_ops, function_entry).

    blocks: list of {"name","start","end"} in file order.
    pc_ops: pc -> [ops] from the last block that mentioned it.
    """
    blocks = []
    pc_ops: dict[int, list[str]] = {}
    current_block = None
    current_pc = None
    entry = None
    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.rstrip()
        if line.startswith("function @"):
            m = FUNC_RE.match(line)
            if m:
                entry = int(m.group(1), 16)
            continue
        m = BLOCK_RE.match(line)
        if m:
            current_block = {"name": m.group(1), "start": int(m.group(2), 16),
                             "end": int(m.group(3), 16)}
            blocks.append(current_block)
            current_pc = current_block["start"]
            pc_ops.setdefault(current_pc, [])
            continue
        m = PC_RE.match(line)
        if m:
            current_pc = int(m.group(1), 16)
            pc_ops.setdefault(current_pc, [])
            continue
        if current_block is None or line.strip() in ("", "}"):
            continue
        if line.startswith("  ") and current_pc is not None:
            pc_ops[current_pc].append(line.strip())
    return blocks, pc_ops, entry


def run_xdec_observe(xdec: Path, image: Path, entry: int, out_dir: Path,
                     to: str = "ssa", tracedb: Path | None = None) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    cmd = [str(xdec), "observe", str(image), hex(entry), "--to", to,
           "--out", str(out_dir)]
    if tracedb is not None:
        cmd += ["--engine", str(tracedb)]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout + proc.stderr)
        raise SystemExit(f"xdec observe failed ({proc.returncode})")


def pick_stage(dump: Path) -> tuple[Path, Path]:
    """(lifted, ssa) dump files inside an observe directory."""
    files = sorted(dump.glob("*.il"))
    lifted = dump / "00-lifted.il"
    ssa = dump / "11-ssa-post-stack.il"
    if not lifted.exists():
        lifted = next((f for f in files if "lifted" in f.name), files[0])
    if not ssa.exists():
        candidates = [f for f in files if "ssa" in f.name]
        ssa = candidates[-1] if candidates else lifted
    return lifted, ssa


# ---------------------------------------------------------------------------
# Trace reconstruction.

MNEMONIC_RE = re.compile(r"^([A-Za-z0-9_.]+)")


def mnemonic(asm: str) -> str:
    m = MNEMONIC_RE.match(asm.strip())
    return m.group(1) if m else "?"


def is_branch(mn: str) -> bool:
    return (mn == "b" or mn.startswith("b.") or mn in
            ("cbz", "cbnz", "tbz", "tbnz", "br", "braa", "brab", "brx", "ret"))


def map_offset(pc: int, base: int, tramp: int, patch: int,
               target_off: int) -> int | None:
    if tramp and tramp <= pc < tramp + 64:
        slot = (pc - tramp) // 4
        if slot >= max(patch, 1):
            return None  # generated branch back into the body
        return target_off + slot * 4
    if base and pc >= base:
        return pc - base
    return None


def split_invocations(events, meta):
    """Groups instruction events by End boundaries and attaches mem/call/ret.

    Returns [{"enter","exit","returned","reason","insns":[insn-dict], "jni":...}]
    The mem/call/ret events are attached to the instruction whose writer
    counter (n) matches.
    """
    invocations = []
    current = {"insns": [], "by_n": {}, "jni": [], "jniret": []}
    for kind, rec in events:
        if kind == "insn":
            insn = {
                "n": rec["n"], "raw_pc": rec["pc"], "asm": rec["asm"],
                "sym": rec["sym"], "flags": rec["flags"], "regs": {},
                "mem": [], "call": None, "ret": None,
                "pc": map_offset(rec["pc"], meta.get("base", 0),
                                 meta.get("tramp", 0), meta.get("patch", 0),
                                 meta.get("target_off", 0)),
            }
            for reg, before, after in rec["chg"]:
                insn["regs"][reg] = [before, after]
            current["insns"].append(insn)
            current["by_n"].setdefault(rec["n"], []).append(insn)
        elif kind == "mem":
            for insn in current["by_n"].get(rec["n"], [])[-1:]:
                insn["mem"].append({
                    "op": "w" if rec["write"] else "r",
                    "addr": rec["addr"], "size": rec["size"],
                    "value": rec["value"] if rec["has_value"] else None,
                    "text": rec["text"] or None,
                })
        elif kind == "call":
            for insn in current["by_n"].get(rec["n"], [])[-1:]:
                base = meta.get("base", 0)
                target = rec["target"]
                insn["call"] = {"target": target, "sym": rec["sym"],
                                "target_off": (target - base
                                               if base and target >= base else None),
                                "args": rec["args"],
                                "strings": {str(k): v for k, v
                                            in rec["strings"].items()}}
        elif kind == "ret":
            for insn in current["by_n"].get(rec["n"], [])[-1:]:
                insn["ret"] = {"x0": rec["x0"], "text": rec["text"] or None}
                if rec.get("has_q0"):
                    insn["ret"]["q0"] = list(rec.get("q0", (0, 0)))
        elif kind == "jni":
            current["jni"].append(rec)
        elif kind == "jniret":
            current["jniret"].append(rec)
        elif kind == "end":
            current["returned"] = rec["reason"] == "return"
            current["reason"] = rec["reason"]
            current["ret"] = rec["ret"]
            current["end_insns"] = rec["insns"]
            invocations.append(current)
            current = {"insns": [], "by_n": {}, "jni": [], "jniret": []}
    if current["insns"]:
        current.update({"returned": False, "reason": "unfinished", "ret": 0,
                        "end_insns": len(current["insns"])})
        invocations.append(current)
    for i, inv in enumerate(invocations, 1):
        inv["id"] = i
        inv["enter"] = inv["insns"][0]["n"] if inv["insns"] else 0
        inv["exit"] = inv["insns"][-1]["n"] + 1 if inv["insns"] else 0
        kept = [ins for ins in inv["insns"] if ins["pc"] is not None]
        inv["skipped_rows"] = len(inv["insns"]) - len(kept)
        inv["insns"] = kept
        inv["mapped"] = kept
        inv["unique_pcs"] = len({ins["pc"] for ins in kept})
        for ins in inv["insns"]:
            del ins["raw_pc"]
        del inv["by_n"]
    return invocations


def build_facts(meta, invocations, blocks, lifted_ops, ssa_ops, image, entry):
    block_by_pc = {}
    for b in blocks:
        for pc in range(b["start"], b["end"], 4):
            block_by_pc[pc] = b["name"]

    total_exec = 0
    unique_pcs = set()
    branches = 0
    for inv in invocations:
        seq = inv["mapped"]
        for ins in seq:
            ins["il"] = lifted_ops.get(ins["pc"], [])
            ins["ssa"] = ssa_ops.get(ins["pc"], [])
            if ins["pc"] in block_by_pc:
                ins["block"] = block_by_pc[ins["pc"]]
            total_exec += 1
            unique_pcs.add(ins["pc"])
        for a, b in zip(seq, seq[1:]):
            mn = mnemonic(a["asm"])
            if is_branch(mn) or b["pc"] != a["pc"] + 4:
                a["taken_to"] = b["pc"]
                a["flow"] = ("call" if a["flags"] & 1 else
                             "ret" if a["flags"] & 2 else
                             "branch")
                branches += 1
    lifted = len(lifted_ops)
    inside = len(unique_pcs & set(lifted_ops))
    doc = {
        "tool": "qtrace_ir",
        "version": 1,
        "trace": {
            "module": meta.get("module", ""),
            "target": meta.get("target", ""),
            "signature": meta.get("signature", ""),
            "pid": meta.get("pid", 0),
            "tid": meta.get("tid", 0),
            "module_base": meta.get("base", 0),
            "target_off": meta.get("target_off", 0),
            "patch_insns": meta.get("patch", 0),
        },
        "image": str(image) if image else None,
        "function": {"entry": entry, "lifted_instructions": lifted},
        "lifted_blocks": blocks,
        "invocations": invocations,
        "stats": {
            "invocations": len(invocations),
            "executed_instructions": total_exec,
            "unique_pcs": len(unique_pcs),
            "executed_inside_function": inside,
            "executed_outside_function": len(unique_pcs) - inside,
            "lifted_instructions": lifted,
            "coverage": (inside / lifted) if lifted else 0.0,
            "observed_transfers": branches,
        },
    }
    return doc


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("trace")
    ap.add_argument("--image", help="binary xdec lifts (needed for IL)")
    ap.add_argument("--entry", help="function VA, e.g. 0x780")
    ap.add_argument("--xdec", default=os.environ.get("XDEC_BIN"),
                    help="xdec binary (default: $XDEC_BIN or "
                         "tools/xdec/build/bin/xdec)")
    ap.add_argument("--il", help="reuse an existing xdec observe dump")
    ap.add_argument("--tracedb", help="tracedb engine dir (pass --engine to xdec observe)")
    ap.add_argument("--to", default="ssa", help="observe maturity (default ssa)")
    ap.add_argument("-o", "--out", required=True)
    args = ap.parse_args()

    trace_path = Path(args.trace)
    meta, events = parse_qtrb(trace_path)
    if meta.get("version", 0) < 2:
        raise SystemExit("trace is QTRB v1; re-trace with the current libqtrace")
    invocations = split_invocations(events, meta)

    blocks, lifted_ops, ssa_ops = [], {}, {}
    entry = int(args.entry, 0) if args.entry else meta.get("target_off", 0)
    if args.image and args.entry:
        dump = Path(args.il) if args.il else None
        tmp = None
        if dump is None:
            tmp = tempfile.TemporaryDirectory(prefix="qtrace-il-")
            dump = Path(tmp.name)
            xdec = args.xdec
            if xdec is None:
                guess = Path(__file__).resolve().parents[3] / "tools" / "xdec" / "build" / "bin" / "xdec"
                xdec = str(guess)
            if not Path(xdec).exists():
                raise SystemExit("xdec not found; pass --xdec")
            run_xdec_observe(Path(xdec), Path(args.image), entry, dump, args.to,
                             Path(args.tracedb) if args.tracedb else None)
        lifted_path, ssa_path = pick_stage(dump)
        blocks, lifted_ops, _ = parse_il(lifted_path)
        _, ssa_ops, _ = parse_il(ssa_path)
        if tmp is not None:
            tmp.cleanup()
    elif args.il:
        blocks, lifted_ops, _ = parse_il(pick_stage(Path(args.il))[0])
        _, ssa_ops, _ = parse_il(pick_stage(Path(args.il))[1])

    doc = build_facts(meta, invocations, blocks, lifted_ops, ssa_ops,
                      args.image, entry)
    Path(args.out).write_text(json.dumps(doc, indent=1) + "\n", encoding="utf-8")
    s = doc["stats"]
    print(f"{args.out}: {s['invocations']} invocation(s), "
          f"{s['executed_instructions']} executed insns, {s['unique_pcs']} unique, "
          f"coverage {s['coverage']:.1%} of {s['lifted_instructions']} lifted, "
          f"{s['observed_transfers']} observed transfers")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
