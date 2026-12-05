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
import json
import mmap
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

KIND_META, KIND_STR, KIND_INSN, KIND_MEM, KIND_CALL, KIND_RET = 0, 1, 2, 3, 4, 5
KIND_JNI, KIND_JNIRET, KIND_END, KIND_TRUNC = 6, 7, 8, 9
KIND_BLOCK = 10
KIND_MEMPC = 11


class Reader:
    def __init__(self, data):
        # `data` is bytes or an mmap: slicing copies only what is read.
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


def open_trace(path: Path):
    """(file, mmap) of a trace. Mapping keeps a multi-hundred-MB trace out of
    the heap: reads are slices, and `max_ends` never touches the tail."""
    f = open(path, "rb")
    try:
        return f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    except (OSError, ValueError):  # empty file, or a filesystem without mmap
        f.seek(0)
        data = f.read()
        return f, data


def parse_qtrb(path: Path, max_ends: int | None = None):
    """Records of one QTRB file. `max_ends` stops reading after that many End
    records (complete invocations), which keeps a huge trace of a hot function
    from being read whole when only the first few calls are wanted.

    A stream that is cut mid-record (the process died, or the file was pulled
    before the last flush) yields the records before the cut and a warning.
    """
    f, data = open_trace(path)
    try:
        if data[:4] != b"QTRB":
            raise SystemExit(f"{path}: not a QTRB trace")
        meta = {"version": 0}
        r = Reader(data[4:])
        box = [[]]  # the records read so far, even when the stream is cut
        try:
            _read_records(r, meta, max_ends, box)
        except EOFError:
            sys.stderr.write(f"{path}: cut inside a record at byte {r.at + 4}; "
                             f"the {len(box[0])} records before it are used\n")
        return meta, box[0]
    finally:
        if isinstance(data, mmap.mmap):
            data.close()
        f.close()


def _read_records(r: Reader, meta: dict, max_ends, box: list) -> None:
    events = box[0]  # in file order: ("insn"|"mem"|"call"|"ret"|"end"|"jni", record)
    ends = 0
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
        elif kind == KIND_BLOCK:
            # trace.granularity = block: one basic block entered.
            rec = {"n": r.u32(), "pc": r.u64(), "end": r.u64()}
            nchg = r.u8()
            rec["chg"] = [(r.u8(), r.u64(), r.u64()) for _ in range(nchg)]
            events.append(("block", rec))
        elif kind == KIND_MEMPC:
            # Block granularity with trace.mem: one access, tagged with the
            # instruction that made it in the block whose record came before.
            rec = {"pc": r.u64(), "write": bool(r.u8()), "addr": r.u64(),
                   "size": r.u32(), "has_value": bool(r.u8()), "value": r.u64()}
            events.append(("mempc", rec))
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
            ends += 1
            if max_ends is not None and ends >= max_ends:
                break
        elif kind == KIND_TRUNC:
            events.append(("trunc", {"total": r.u64()}))
        else:
            break  # a record kind this reader predates: nothing after it is locatable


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
                     to: str = "ssa", tracedb: Path | None = None) -> bool:
    """`xdec observe` into `out_dir`; False when xdec rejects the entry."""
    out_dir.mkdir(parents=True, exist_ok=True)
    cmd = [str(xdec), "observe", str(image), hex(entry), "--to", to,
           "--out", str(out_dir)]
    if tracedb is not None:
        cmd += ["--engine", str(tracedb)]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout + proc.stderr)
        return False
    return True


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


def elf_image_end(path: Path) -> int:
    """Exclusive end of the PT_LOAD segments of an ELF64 image, 0 if not ELF64."""
    with open(path, "rb") as f:
        eh = f.read(64)
        if len(eh) < 64 or eh[:4] != b"\x7fELF" or eh[4] != 2 or eh[5] != 1:
            return 0
        phoff = struct.unpack_from("<Q", eh, 32)[0]
        phentsize, phnum = struct.unpack_from("<HH", eh, 54)
        end = 0
        f.seek(phoff)
        for _ in range(phnum):
            ph = f.read(phentsize)
            if len(ph) < 56:
                break
            if struct.unpack_from("<I", ph, 0)[0] != 1:  # PT_LOAD
                continue
            end = max(end, struct.unpack_from("<Q", ph, 16)[0] +
                      struct.unpack_from("<Q", ph, 40)[0])  # p_vaddr + p_memsz
        return end


def map_offset(pc: int, base: int, tramp: int, patch: int, target_off: int,
               module_end: int = 0) -> int | None:
    if tramp and tramp <= pc < tramp + 64:
        slot = (pc - tramp) // 4
        if slot >= max(patch, 1):
            return None  # generated branch back into the body
        return target_off + slot * 4
    if base and pc >= base:
        offset = pc - base
        if module_end and offset >= module_end:
            # Executed in a module listed in trace.modules: it has no offset
            # in the image being lifted.
            return None
        return offset
    return None


def map_block_end(pc: int, start: int, base: int, tramp: int, patch: int, target_off: int,
                  module_end: int = 0) -> int | None:
    """map_offset() for a block's exclusive end (which no instruction sits at)."""
    if start is None:
        return None
    if tramp and tramp <= pc <= tramp + 64 and tramp <= start < tramp + 64:
        # End inside the hook trampoline: never past the relocated prologue.
        slot = min((pc - tramp) // 4, max(patch, 1))
        return target_off + slot * 4
    if base and pc >= base:
        offset = pc - base
        if module_end and offset > module_end:
            return module_end
        return offset
    return start + 4


def read_meta(path: Path) -> dict:
    """Only the META record of a trace (the first record in the file)."""
    with open(path, "rb") as f:
        head = f.read(1024)
    if head[:4] != b"QTRB":
        raise SystemExit(f"{path}: not a QTRB trace")
    r = Reader(head[4:])
    try:
        if r.u8() != KIND_META:
            raise SystemExit(f"{path}: does not start with a meta record")
    except EOFError:
        raise SystemExit(f"{path}: meta record is cut")
    meta = {"version": r.u8()}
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
    return meta


def split_invocations(events, meta):
    """Groups instruction events by End boundaries and attaches mem/call/ret.

    Returns [{"enter","exit","returned","reason","insns":[insn-dict], "jni":...}]
    The mem/call/ret events are attached to the instruction whose writer
    counter (n) matches.
    """
    invocations = []
    current = {"insns": [], "by_n": {}, "jni": [], "jniret": [], "blocks": [],
               "mempc": []}
    for kind, rec in events:
        if kind == "block":
            start = map_offset(rec["pc"], meta.get("base", 0), meta.get("tramp", 0),
                               meta.get("patch", 0), meta.get("target_off", 0),
                               meta.get("module_end", 0))
            if start is None:
                start = False  # unmapped, but counted below
            end = (map_block_end(rec["end"], start, meta.get("base", 0), meta.get("tramp", 0),
                                 meta.get("patch", 0), meta.get("target_off", 0),
                                 meta.get("module_end", 0)) if start is not False else None)
            current["blocks"].append({"n": rec["n"], "pc": start, "end": end,
                                      "regs": {reg: [before, after]
                                               for reg, before, after in rec["chg"]}})
        elif kind == "insn":
            insn = {
                "n": rec["n"], "raw_pc": rec["pc"], "asm": rec["asm"],
                "sym": rec["sym"], "flags": rec["flags"], "regs": {},
                "mem": [], "call": None, "ret": None,
                "pc": map_offset(rec["pc"], meta.get("base", 0),
                                 meta.get("tramp", 0), meta.get("patch", 0),
                                 meta.get("target_off", 0),
                                 meta.get("module_end", 0)),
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
        elif kind == "mempc":
            # Block granularity: the pc names the instruction, the preceding
            # block record names the block. Attached to `pcs` later.
            current["mempc"].append(rec)
        elif kind == "call":
            for insn in current["by_n"].get(rec["n"], [])[-1:]:
                base = meta.get("base", 0)
                target = rec["target"]
                target_off = target - base if base and target >= base else None
                module_end = meta.get("module_end", 0)
                if target_off is not None and module_end and target_off >= module_end:
                    target_off = None  # a function in another module
                insn["call"] = {"target": target, "sym": rec["sym"],
                                "target_off": target_off,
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
            current = {"insns": [], "by_n": {}, "jni": [], "jniret": [], "blocks": [],
                       "mempc": []}
    if current["insns"] or current["blocks"]:
        current.update({"returned": False, "reason": "unfinished", "ret": 0,
                        "end_insns": len(current["insns"])})
        invocations.append(current)
    for i, inv in enumerate(invocations, 1):
        inv["id"] = i
        del inv["by_n"]
        if inv["blocks"]:
            # Block granularity: no instruction rows, the blocks are the trace.
            kept = [b for b in inv["blocks"] if b["pc"] is not False]
            inv["skipped_rows"] = len(inv["blocks"]) - len(kept)
            # [start, end, n, regs]: n is the writer's block counter, which
            # counts sampled-out entries too, so n, n+1 means "ran back to back".
            inv["blocks"] = [[b["pc"], b["end"], b["n"], b["regs"]] for b in kept]
            inv["enter"] = kept[0]["n"] if kept else 0
            inv["exit"] = kept[-1]["n"] + 1 if kept else 0
            inv["insns"] = []
            inv["mapped"] = []
            inv["unique_pcs"] = len({b[0] for b in inv["blocks"]})
            # Memory accesses are attached to the instruction pc they name,
            # so the per-pc document can carry them without a row per block.
            mems = []
            for rec in inv["mempc"]:
                pc = map_offset(rec["pc"], meta.get("base", 0), meta.get("tramp", 0),
                                meta.get("patch", 0), meta.get("target_off", 0),
                                meta.get("module_end", 0))
                if pc is None:
                    continue
                mems.append({"pc": pc, "op": "w" if rec["write"] else "r",
                             "addr": rec["addr"], "size": rec["size"],
                             "value": rec["value"] if rec["has_value"] else None})
            inv["mempc"] = mems
            continue
        inv["blocks"] = None
        inv["mempc"] = []
        inv["enter"] = inv["insns"][0]["n"] if inv["insns"] else 0
        inv["exit"] = inv["insns"][-1]["n"] + 1 if inv["insns"] else 0
        kept = [ins for ins in inv["insns"] if ins["pc"] is not None]
        inv["skipped_rows"] = len(inv["insns"]) - len(kept)
        inv["insns"] = kept
        inv["mapped"] = kept
        inv["unique_pcs"] = len({ins["pc"] for ins in kept})
        for ins in inv["insns"]:
            del ins["raw_pc"]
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


def disassemble_range(disasm, image: Path | None, start: int, end: int):
    import capstone
    """{"pc", "asm"} of [start, end) from the image, the asm in QBDI's form
    (`mnemonic\toperands`, branch targets pc-relative and written `#0x..`)."""
    if image is None or end <= start:
        return None
    try:
        from vmp_handlers import Image  # same directory; capstone inside
        if disasm[0] is None:
            disasm[0] = Image(str(image))
        img = disasm[0]
        if not hasattr(img, "md"):
            img.md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_LITTLE_ENDIAN)
        code = img.read(start, end - start)
    except Exception:
        return None
    if not code:
        return None
    out = []
    for ins in img.md.disasm(code, start):
        ops = ins.op_str
        parts = ops.split(",")
        imm = parse_imm(parts[-1])
        if imm is not None and (ins.mnemonic == "b" or ins.mnemonic.startswith("b.") or
                                ins.mnemonic in ("cbz", "cbnz", "tbz", "tbnz")):
            parts[-1] = f"#{imm - ins.address:#x}"
            ops = ",".join(parts)
        out.append({"pc": ins.address, "asm": f"{ins.mnemonic}\t{ops}"})
        if ins.address + 4 >= end:
            break
    return out


def parse_imm(op):
    op = op.strip()
    if op.startswith("#"):
        op = op[1:]
    try:
        return int(op, 0)
    except ValueError:
        return None


def build_block_facts(meta, invocations, blocks, lifted_ops, ssa_ops, image, entry):
    """The document of a block-granularity trace.

    The trace names the blocks that ran; the instructions, their text and IL
    are static and stored once per pc under "pcs". Each invocation then is a
    list of [start, end, regs] triples, which keeps a run of hundreds of
    millions of instructions to the size of its basic blocks.
    """
    import capstone
    disasm = [None]
    try:
        from vmp_handlers import Image
        if image:
            disasm[0] = Image(str(image))
            disasm[0].md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_LITTLE_ENDIAN)
    except Exception:
        disasm = [None]

    block_by_pc = {}
    for b in blocks:
        for pc in range(b["start"], b["end"], 4):
            block_by_pc[pc] = b["name"]

    pcs = {}
    total_blocks = 0
    total_exec = 0
    executed = set()
    for inv in invocations:
        for item in inv["blocks"]:
            start, end = item[0], item[1]
            total_blocks += 1
            total_exec += (end - start) // 4
            if start in executed:
                continue
            executed.add(start)
            for x in disassemble_range(disasm, image, start, end) or []:
                pcs[str(x["pc"])] = x
    unique_pcs = set()
    for pc_s, x in pcs.items():
        pc = int(pc_s)
        unique_pcs.add(pc)
        entry_d = {"asm": x["asm"]}
        if lifted_ops.get(pc):
            entry_d["il"] = lifted_ops[pc]
        if ssa_ops.get(pc):
            entry_d["ssa"] = ssa_ops[pc]
        if pc in block_by_pc:
            entry_d["block"] = block_by_pc[pc]
        pcs[pc_s] = entry_d
    # trace.mem with block granularity: accesses carry the instruction pc, so
    # they are attached to the static instruction entries.
    mem_accesses = 0
    for inv in invocations:
        for mem in inv.get("mempc") or ():
            entry_d = pcs.get(str(mem["pc"]))
            if entry_d is None:
                continue
            entry_d.setdefault("mem", []).append({
                "op": mem["op"], "addr": mem["addr"], "size": mem["size"],
                "value": mem["value"],
            })
            mem_accesses += 1
    lifted = len(lifted_ops)
    inside = len(unique_pcs & set(lifted_ops))
    doc = {
        "tool": "qtrace_ir",
        "version": 2,
        "granularity": "block",
        "trace": {
            "module": meta.get("module", ""),
            "target": meta.get("target", ""),
            "signature": meta.get("signature", ""),
            "pid": meta.get("pid", 0),
            "tid": meta.get("tid", 0),
            "module_base": meta.get("base", 0),
            "target_off": meta.get("target_off", 0),
            "patch_insns": meta.get("patch", 0),
            "module_end": meta.get("module_end", 0),
        },
        "image": str(image) if image else None,
        "function": {"entry": entry, "lifted_instructions": lifted},
        "lifted_blocks": blocks,
        "pcs": pcs,
        "invocations": [{"id": inv["id"], "enter": inv["enter"], "exit": inv["exit"],
                         "returned": inv.get("returned", False), "reason": inv.get("reason"),
                         "ret": inv.get("ret", 0), "blocks": inv["blocks"]}
                        for inv in invocations],
        "stats": {
            "invocations": len(invocations),
            "blocks": total_blocks,
            "executed_instructions": total_exec,
            "unique_pcs": len(unique_pcs),
            "unique_blocks": len({b[0] for inv in invocations for b in inv["blocks"]}),
            "executed_inside_function": inside,
            "executed_outside_function": len(unique_pcs) - inside,
            "lifted_instructions": lifted,
            "coverage": (inside / lifted) if lifted else 0.0,
            "mem_accesses": mem_accesses,
        },
    }
    return doc


def default_xdec() -> str:
    return str(Path(__file__).resolve().parents[3] / "tools" / "xdec" / "build" / "bin" / "xdec")


def resolve_xdec(xdec: str | None) -> str:
    xdec = xdec or os.environ.get("XDEC_BIN") or default_xdec()
    if not Path(xdec).exists():
        raise SystemExit("xdec not found; pass --xdec")
    return xdec


def lift_il(xdec: str, image: Path, entries: list[int], tracedb: str | None = None,
            to: str = "ssa", il: str | None = None):
    """(blocks, lifted ops, ssa ops) of several functions, merged by pc.

    One `xdec observe` run per entry. Block names are prefixed with the
    function's offset when more than one is lifted, because handlers and the
    interpreter both start at `b0` and the analysis keys blocks by name. An
    entry xdec cannot lift is skipped: its instructions simply carry no IL.
    """
    blocks, lifted_ops, ssa_ops = [], {}, {}
    lifted_entries = []
    for entry in entries:
        if entry in lifted_ops:
            continue  # a block inside a function that is already lifted
        tmp = None
        dump = Path(il) if (il and len(entries) == 1) else None
        if dump is None:
            tmp = tempfile.TemporaryDirectory(prefix="qtrace-il-")
            dump = Path(tmp.name)
            if not run_xdec_observe(Path(xdec), image, entry, dump, to,
                                    Path(tracedb) if tracedb else None):
                sys.stderr.write(f"qtrace_ir: {entry:#x} carries no IL "
                                 f"(xdec observe failed)\n")
                tmp.cleanup()
                continue
        lifted_path, ssa_path = pick_stage(dump)
        entry_blocks, entry_lifted, _ = parse_il(lifted_path)
        _, entry_ssa, _ = parse_il(ssa_path)
        if tmp is not None:
            tmp.cleanup()
        lifted_entries.append(entry)
        for block in entry_blocks:
            if len(entries) > 1:
                block["name"] = f"{entry:#x}:{block['name']}"
            block["function"] = entry
        blocks.extend(entry_blocks)
        for pc, ops in entry_lifted.items():
            lifted_ops.setdefault(pc, ops)
        for pc, ops in entry_ssa.items():
            ssa_ops.setdefault(pc, ops)
    return blocks, lifted_ops, ssa_ops, lifted_entries


def load_trace(trace_path: Path, image: str | None = None,
               max_invocations: int | None = None):
    """(meta, invocations) of a trace. `max_invocations` keeps the first N
    complete calls; with an image, rows executed in other modules are dropped."""
    meta, events = parse_qtrb(Path(trace_path), max_invocations)
    if meta.get("version", 0) < 2:
        raise SystemExit("trace is QTRB v1; re-trace with the current libqtrace")
    if image:
        end = elf_image_end(Path(image))
        if end:
            meta["module_end"] = end
    invocations = split_invocations(events, meta)
    del events
    if max_invocations is not None:
        invocations = invocations[:max_invocations]
    return meta, invocations


def annotate(meta: dict, invocations: list, image: str | None, entries: list[int],
             xdec: str | None = None, tracedb: str | None = None, to: str = "ssa",
             il: str | None = None) -> dict:
    """The annotated IR document: executed instructions joined with the IL of
    `entries` (their first element is the reported function)."""
    blocks, lifted_ops, ssa_ops, lifted_entries = [], {}, {}, []
    if image:
        blocks, lifted_ops, ssa_ops, lifted_entries = lift_il(
            resolve_xdec(xdec), Path(image), entries, tracedb, to, il)
    elif il:
        blocks, lifted_ops, _ = parse_il(pick_stage(Path(il))[0])
        _, ssa_ops, _ = parse_il(pick_stage(Path(il))[1])
        lifted_entries = list(entries)
    build = build_block_facts if invocations and invocations[0].get("blocks") else build_facts
    doc = build(meta, invocations, blocks, lifted_ops, ssa_ops, image, entries[0])
    doc["trace"]["module_end"] = meta.get("module_end", 0)
    doc["function"] = {"entry": entries[0], "lifted_entries": lifted_entries,
                       "lifted_instructions": len(lifted_ops)}
    return doc


def build_document(trace_path: Path, image: str | None = None, entry: int | None = None,
                   xdec: str | None = None, il: str | None = None,
                   tracedb: str | None = None, to: str = "ssa",
                   max_invocations: int | None = None, entries: list[int] | None = None,
                   meta_in: dict | None = None, invocations_in: list | None = None) -> dict:
    """Everything `qtrace_ir.py` does, as a function (the pipeline driver calls it).

    `entry` defaults to the hooked function's offset recorded in the trace.
    `entries` lifts further functions (handlers) as well; `meta_in` and
    `invocations_in` reuse what `load_trace` returned.
    """
    meta, invocations = meta_in, invocations_in
    if meta is None or invocations is None:
        meta, invocations = load_trace(trace_path, image, max_invocations)
    if entry is None:
        entry = meta.get("target_off", 0)
    lifted = [entry] + [e for e in (entries or []) if e != entry]
    return annotate(meta, invocations, image, lifted, xdec, tracedb, to, il)


def summarize(doc: dict, out: str) -> str:
    s = doc["stats"]
    if doc.get("granularity") == "block":
        return (f"{out}: {s['invocations']} invocation(s), {s['blocks']:,} blocks "
                f"({s['executed_instructions']:,} insns), {s['unique_pcs']} unique pcs, "
                f"coverage {s['coverage']:.1%} of {s['lifted_instructions']} lifted")
    return (f"{out}: {s['invocations']} invocation(s), "
            f"{s['executed_instructions']} executed insns, {s['unique_pcs']} unique, "
            f"coverage {s['coverage']:.1%} of {s['lifted_instructions']} lifted, "
            f"{s['observed_transfers']} observed transfers")


def write_document(doc: dict, out: str) -> None:
    # Streamed: a large trace's document is hundreds of MB as text.
    if doc.get("granularity") == "block":
        # One invocation per line: millions of block triples would otherwise
        # take a line each.
        invocations = doc["invocations"]
        with open(out, "w", encoding="utf-8") as f:
            f.write("{")
            first = True
            for key, value in doc.items():
                if key == "invocations":
                    continue
                if not first:
                    f.write(",")
                first = False
                json.dump(key, f)
                f.write(": ")
                json.dump(value, f, indent=1)
            if invocations:
                if not first:
                    f.write(",")
                f.write('"invocations": [\n')
                for i, inv in enumerate(invocations):
                    if i:
                        f.write(",\n")
                    f.write(json.dumps(inv, separators=(",", ":")))
                f.write("\n]")
            f.write("\n}\n")
        return
    with open(out, "w", encoding="utf-8") as f:
        json.dump(doc, f, indent=1)
        f.write("\n")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("trace")
    ap.add_argument("--image", help="binary xdec lifts (needed for IL)")
    ap.add_argument("--entry", help="function VA, e.g. 0x780 (default: the hooked "
                                    "function's offset from the trace)")
    ap.add_argument("--xdec", default=os.environ.get("XDEC_BIN"),
                    help="xdec binary (default: $XDEC_BIN or "
                         "tools/xdec/build/bin/xdec)")
    ap.add_argument("--il", help="reuse an existing xdec observe dump")
    ap.add_argument("--tracedb", help="tracedb engine dir (pass --engine to xdec observe)")
    ap.add_argument("--to", default="ssa", help="observe maturity (default ssa)")
    ap.add_argument("--max-invocations", type=int,
                    help="annotate only the first N complete calls of the trace")
    ap.add_argument("--also", help="further functions to lift as well, comma separated "
                                   "offsets (e.g. VM handler bodies)")
    ap.add_argument("-o", "--out", required=True)
    args = ap.parse_args()

    entry = int(args.entry, 0) if args.entry else None
    entries = [int(e, 0) for e in args.also.split(",") if e.strip()] if args.also else None
    doc = build_document(args.trace, args.image, entry, args.xdec, args.il,
                         args.tracedb, args.to, args.max_invocations, entries)
    write_document(doc, args.out)
    print(summarize(doc, args.out))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
