#!/usr/bin/env python3
"""Recover VM handler structure from a qtrace-annotated IR document.

Input is the JSON produced by qtrace_ir.py for a traced *interpreter* (a
function that runs a custom bytecode: `switch (op) { ... }`, a jump table, or
a direct-threaded dispatcher). The tool:

  * rebuilds the executed block graph and its observed successors (blocks are
    rebuilt from the PC stream, so callees without lifted IL count too);
  * finds the dispatchers, in three shapes:
      branch  a block ending in an indirect branch (`br xN`);
      tree    a comparison tree on a state token (state-machine VM): a few
              join blocks re-entered by direct branches from every handler
              tail, `cmp key, #imm; b.cond` nodes, leaves whose branch target
              or fall-through is the handler entry. No indirect branch at all.
              The tree is completed statically from the image, so leaves and
              handler entries that this trace did not execute are listed too;
      call    an indirect call whose target varies (function-pointer table);
  * segments every invocation into handler executions and attributes each
    executed instruction to exactly one of them;
  * summarizes each handler's effects (registers written, memory reads/writes,
    calls) and, for a tree, the state tokens that dispatched to it, so the
    next stage can map token -> virtual opcode.

Output: handlers.json, the input of the devirtualization stage (xdec
FunctionBuilder + decompile_from_il).

    vmp_handlers.py trace.ir.json -o handlers.json
"""

from __future__ import annotations

import argparse
import json
import re
import struct
from collections import Counter, defaultdict

CALL_MNEMONICS = {"bl", "blr", "blraa", "blrab", "blraaz", "blrabz"}
RETURN_MNEMONICS = {"ret", "retaa", "retab", "retaaz", "retabz"}
INDIRECT_MNEMONICS = ("br", "braa", "brab", "brx")
TEST_BRANCHES = {"cbz", "cbnz", "tbz", "tbnz"}
FLAGS_SETTERS = {"cmp", "cmn", "tst", "subs", "adds", "ands", "bics"}
# Instructions a comparison node may hold besides its branches: they only move
# values around in registers. No memory, no stack, no calls.
NODE_OPS = {"mov", "movk", "movz", "movn", "nop", "csel", "csinc", "csinv", "csneg",
            "cset", "csetm", "cinc", "cinv", "cneg", "neg", "add", "sub", "and", "orr",
            "eor", "bic", "lsl", "lsr", "asr", "ror", "ubfx", "sbfx", "ubfiz", "sbfiz",
            "sxtb", "sxth", "sxtw", "uxtb", "uxth"}
PLT_SECTIONS = (".plt", ".plt.sec", ".plt.got", ".iplt")
MAX_NODE_INSNS = 16
JOIN_MIN_IN_DEGREE = 3

_IMM = re.compile(r"^#?(-?(?:0x[0-9a-f]+|\d+))$", re.I)
_SP = re.compile(r"(?<![A-Za-z0-9_])w?sp(?![A-Za-z0-9_])")


def mnemonic(asm: str) -> str:
    return asm.strip().split()[0] if asm.strip() else "?"


def operands(asm: str):
    s = asm.strip()
    parts = s.split(None, 1)
    return [o.strip() for o in parts[1].split(",")] if len(parts) > 1 else []


def is_transfer(asm: str) -> bool:
    """Instructions that end a basic block."""
    m = mnemonic(asm)
    return (m == "b" or m.startswith("b.") or m in CALL_MNEMONICS or
            m in RETURN_MNEMONICS or m in INDIRECT_MNEMONICS or m in TEST_BRANCHES or
            m in ("svc", "hvc", "smc"))


def is_indirect_terminator(asm: str) -> bool:
    return mnemonic(asm) in INDIRECT_MNEMONICS


def edge_kind(asm: str) -> str:
    m = mnemonic(asm)
    if m in CALL_MNEMONICS:
        return "call"
    if m in RETURN_MNEMONICS:
        return "return"
    return "branch"


def reg_id(name: str):
    """x21/w21 -> 21 (one register, either width); wzr/xzr -> 'zr'."""
    n = name.strip().lower()
    if len(n) > 1 and n[0] in "xw" and n[1:].isdigit():
        return int(n[1:])
    if n in ("wzr", "xzr"):
        return "zr"
    return n


def parse_imm(op):
    m = _IMM.match(op.strip()) if op else None
    return int(m.group(1), 0) if m else None


def branch_target(pc: int, ops):
    """Absolute target of a pc-relative branch written `#0x140`."""
    imm = parse_imm(ops[-1]) if ops else None
    return (pc + imm) & 0xFFFFFFFFFFFFFFFF if imm is not None else None


def block_shape(insns):
    """One block run: whether it only moves register values around, what it
    compares (operand resolved to an immediate when the run shows it), and
    how it leaves."""
    shape = {"n": len(insns), "pure": True, "cmps": [], "branches": []}
    vals = {}
    for ins in insns:
        asm = ins["asm"]
        m = mnemonic(asm)
        ops = operands(asm)
        imm = None
        if m in FLAGS_SETTERS:
            second = ops[1] if len(ops) > 1 else None
            imm = parse_imm(second) if second is not None else None
            if imm is None and second is not None:
                imm = vals.get(reg_id(second))
            shape["cmps"].append({"reg": reg_id(ops[0]) if ops else None, "imm": imm,
                                  "name": ops[0] if ops else ""})
        elif m == "b" or m.startswith("b.") or m in TEST_BRANCHES:
            cond = m[2:] if m.startswith("b.") else ("always" if m == "b" else m)
            shape["branches"].append(
                {"pc": ins["pc"], "cond": cond, "target": branch_target(ins["pc"], ops),
                 "fallthrough": ins["pc"] + 4 if cond != "always" else None})
        elif m not in NODE_OPS:
            shape["pure"] = False
        if _SP.search(" ".join(ops)):
            shape["pure"] = False
        # Values known after this instruction: read from the trace, else from
        # the immediate it materialises (mov/movk build 32-bit thresholds).
        for r, change in (ins.get("regs") or {}).items():
            vals[int(r)] = change[1]
        dst = reg_id(ops[0]) if ops else None
        src = parse_imm(ops[1]) if len(ops) > 1 else None
        if m == "mov" and src is not None and dst is not None:
            vals[dst] = src & (0xFFFFFFFF if ops[0].startswith("w") else 0xFFFFFFFFFFFFFFFF)
        elif m == "movk" and len(ops) >= 3 and src is not None and dst is not None:
            # The shift operand reads `lsl #16`, not a bare immediate.
            shift = parse_imm(ops[2])
            if shift is None:
                m2 = re.search(r"#\s*(0x[0-9a-fA-F]+|\d+)", ops[2])
                shift = int(m2.group(1), 0) if m2 else 0
            vals[dst] = (vals.get(dst, 0) & ~(0xFFFF << shift)) | ((src & 0xFFFF) << shift)
        elif m == "mov" and len(ops) == 2 and reg_id(ops[1]) in vals:
            vals[dst] = vals[reg_id(ops[1])]
    return shape


def new_handler(entry_block, entry_pc, kind: str = "branch") -> dict:
    return {
        "kind": kind,
        "entry_block": entry_block,
        "entry_pc": entry_pc,
        "executions": 0,
        "blocks": [],
        "pcs": set(),
        "regs_written": set(),
        "mem_reads": Counter(),
        "mem_writes": Counter(),
        "calls": Counter(),
        "tokens": Counter(),
        "examples": [],
    }


def accumulate(h: dict, insns) -> None:
    """Counts every executed instruction once: the numbers are how often a
    read/write/call was observed inside this handler, not weights."""
    for ins in insns:
        h["pcs"].add(ins["pc"])
        for reg in ins.get("regs", {}):
            h["regs_written"].add(reg)
        for m in ins.get("mem", []):
            key = (m["size"], m.get("value"))
            if m["op"] == "w":
                h["mem_writes"][key] += 1
            else:
                h["mem_reads"][key] += 1
        if ins.get("call"):
            h["calls"][ins["call"].get("sym", "?")] += 1


def reg_order(reg) -> tuple:
    """Register ids numerically (they come back from JSON as strings)."""
    return (0, int(reg)) if str(reg).isdigit() else (1, str(reg))


def finish_handler(h: dict) -> dict:
    h["pcs"] = sorted(h["pcs"])
    h["mem_reads"] = [
        {"size": size, "value": value, "count": count}
        for (size, value), count in h["mem_reads"].most_common(8)
    ]
    h["mem_writes"] = [
        {"size": size, "value": value, "count": count}
        for (size, value), count in h["mem_writes"].most_common(8)
    ]
    h["calls"] = dict(h["calls"].most_common(8))
    h["regs_written"] = sorted(h["regs_written"], key=reg_order)
    h["token_count"] = len(h["tokens"])
    h["tokens"] = [
        {"token": token, "token_hex": f"{token:#x}", "count": count}
        for token, count in h["tokens"].most_common(16)
    ]
    return h


class Blocks:
    """Executed basic blocks, keyed by start pc.

    A block is a run of consecutive instructions (pc + 4 each) that ends at a
    control transfer or where the recorded pc jumps: after a call into code
    that is not recorded, after a `ret`, or at an invocation boundary. Block
    identity is the start pc, so callees without lifted IL are covered too.
    """

    mode = "insn"

    def __init__(self):
        self.end = {}          # start pc -> pc after the last instruction
        self.term = {}         # start pc -> last asm seen
        self.first = {}        # start pc -> instructions of the first run
        self.runs = Counter()  # start pc -> executions
        self.succ = defaultdict(Counter)
        self.pred_branch = defaultdict(set)   # entered without a call
        self.pred_call = defaultdict(set)     # entered through bl/blr
        self.shape = {}

    def note_run(self, insns):
        start = insns[0]["pc"]
        if start not in self.end:
            self.end[start] = insns[-1]["pc"] + 4
            self.first[start] = insns
        self.term[start] = insns[-1]["asm"]
        self.runs[start] += 1

    def note_block(self, start, end, insns):
        """A block the trace named ([start, end)); `insns` is its static
        instruction list, needed for the first sighting only."""
        if start not in self.end:
            self.end[start] = end
            self.first[start] = insns
            self.term[start] = insns[-1]["asm"] if insns else ""
        self.runs[start] += 1

    def note_edge(self, src, dst):
        kind = edge_kind(self.term[src])
        self.succ[src][dst] += 1
        (self.pred_call if kind == "call" else self.pred_branch)[dst].add(src)

    def shape_of(self, start):
        if start not in self.shape:
            self.shape[start] = block_shape(self.first[start])
        return self.shape[start]


def runs_of(seq):
    """Yields [i0, i1) index ranges of the basic blocks in one invocation."""
    n = len(seq)
    i = 0
    while i < n:
        j = i + 1
        while (j < n and not is_transfer(seq[j - 1]["asm"]) and
               seq[j]["pc"] == seq[j - 1]["pc"] + 4):
            j += 1
        yield i, j
        i = j


def build_graph(doc):
    """(invocations, exec_order, blocks).

    exec_order holds one entry per block execution: (start, i0, i1) with the
    instruction indexes of an instruction-granularity trace, or (start, end,
    regs) for a block-granularity trace (qtrace --set
    trace.granularity=block), where the instructions themselves come from the
    image through doc["pcs"].
    """
    invs = doc["invocations"]
    blocks = Blocks()
    exec_order = []
    if invs and invs[0].get("blocks") is not None:
        blocks.mode = "block"
        pcs = doc.get("pcs", {})
        for inv in invs:
            order = []
            prev_n = None
            for item in inv["blocks"]:
                start, end, seq = item[0], item[1], item[2]
                regs = {}
                if len(item) > 3 and isinstance(item[3], dict):
                    regs = {str(k): v for k, v in item[3].items()}
                if start not in blocks.first:
                    blocks.note_block(start, end, block_instructions(pcs, start, end))
                else:
                    blocks.runs[start] += 1
                # `seq` counts every block entry, sampled-out ones included:
                # only seq, seq+1 ran back to back and make an edge.
                if order and seq is not None and seq == prev_n + 1:
                    blocks.note_edge(order[-1][0], start)
                prev_n = seq
                order.append((start, end, regs))
            exec_order.append(order)
        return invs, exec_order, blocks
    blocks.mode = "insn"
    for inv in invs:
        seq = inv["insns"]
        order = []
        for i0, i1 in runs_of(seq):
            run = seq[i0:i1]
            blocks.note_run(run)
            if order:
                blocks.note_edge(order[-1][0], run[0]["pc"])
            order.append((run[0]["pc"], i0, i1))
        exec_order.append(order)
    return invs, exec_order, blocks


def block_instructions(pcs, start, end):
    """Static instructions of a block of a block-granularity document."""
    out = []
    for pc in range(start, end, 4):
        info = pcs.get(str(pc))
        out.append({"pc": pc, "asm": info["asm"] if info else "?", "regs": {}, "mem": []})
    return out


# ---------------------------------------------------------------------------
# ELF image: PLT ranges for the trampoline filter and bytes for completing a
# comparison tree statically. Plain struct parsing, so the tool has no
# hard dependency on pyelftools; capstone is used when present.

class Image:
    def __init__(self, path: str):
        self.data = open(path, "rb").read()
        if self.data[:4] != b"\x7fELF" or self.data[4] != 2:
            raise ValueError(f"{path}: not an ELF64 image")
        (_, _, _, _, self.e_phoff, self.e_shoff, _, _, self.e_phentsize,
         self.e_phnum, self.e_shentsize, self.e_shnum, self.e_shstrndx) = \
            struct.unpack_from("<HHIQQQIHHHHHH", self.data, 16)
        self.loads = []
        for i in range(self.e_phnum):
            p_type, _, p_offset, p_vaddr, _, p_filesz, _, _ = struct.unpack_from(
                "<IIQQQQQQ", self.data, self.e_phoff + i * self.e_phentsize)
            if p_type == 1:
                self.loads.append((p_vaddr, p_filesz, p_offset))
        self.sections = {}
        if self.e_shoff and self.e_shnum:
            names_at, _ = self.section(self.e_shstrndx)
            for i in range(self.e_shnum):
                name, _, _, addr, _, size = struct.unpack_from(
                    "<IIQQQQ", self.data, self.e_shoff + i * self.e_shentsize)
                end = self.data.index(b"\0", names_at + name)
                nm = self.data[names_at + name:end].decode("latin1")
                self.sections[nm] = (addr, addr + size)
        self._text = {}

    def section(self, index):
        if not self.e_shoff or index >= self.e_shnum:
            return (0, 0)
        _, _, _, _, off, size = struct.unpack_from(
            "<IIQQQQ", self.data, self.e_shoff + index * self.e_shentsize)
        return (off, size)

    def read(self, addr: int, n: int):
        for vaddr, filesz, offset in self.loads:
            if vaddr <= addr and addr + n <= vaddr + filesz:
                at = offset + addr - vaddr
                return self.data[at:at + n]
        return None

    def plt(self):
        return [self.sections[name] for name in PLT_SECTIONS if name in self.sections]

    def block(self, addr: int, limit: int = 64):
        """(pc, asm) list of the block at `addr`, up to and including its first
        control transfer. asm is `mnemonic\\toperands` with pc-relative branch
        targets: the form QBDI's text has, so one parser serves both."""
        if addr in self._text:
            return self._text[addr]
        import capstone
        md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_LITTLE_ENDIAN)
        code = self.read(addr, limit * 4)
        out = []
        if code:
            for ins in md.disasm(code, addr):
                ops = ins.op_str
                m = ins.mnemonic
                if m in TEST_BRANCHES or m == "b" or m.startswith("b."):
                    # capstone prints the absolute target; make it pc-relative
                    parts = ops.split(",")
                    imm = parse_imm(parts[-1])
                    if imm is not None:
                        parts[-1] = f"#{imm - ins.address:#x}"
                        ops = ",".join(parts)
                out.append({"pc": ins.address, "asm": f"{m}\t{ops}"})
                if is_transfer(out[-1]["asm"]):
                    break
        self._text[addr] = out
        return out


def successors_of(shape):
    """(taken, fall-through) start pcs of a block, from its resolved text."""
    last = shape["branches"][-1] if shape["branches"] else None
    if last is None:
        return (None, None)
    return (last["target"], last["fallthrough"])


# ---------------------------------------------------------------------------
# Dispatchers

def find_dispatchers(blocks: Blocks, plt_ranges):
    """Blocks whose last instruction is an indirect branch (the VM's dispatch).

    A dispatcher may have shown only one target in a short trace; it is still
    the dispatch point, so target multiplicity is not required. Two kinds of
    block are left out: they are trampolines rather than dispatchers. A stub
    inside a PLT section, and a stub that was only ever entered through a call
    (`bl`/`blr`), which is how PLT and ICF `br xN` thunks are reached.
    """
    dispatchers, trampolines = {}, {}
    for start in sorted(blocks.runs):
        asm = blocks.term.get(start, "")
        if not is_indirect_terminator(asm):
            continue
        in_plt = any(lo <= start < hi for lo, hi in plt_ranges)
        if in_plt or not blocks.pred_branch.get(start):
            trampolines[start] = {
                "block": start,
                "start_pc": start,
                "terminator": asm.strip(),
                "reason": "in .plt" if in_plt else "only reached by call",
            }
        else:
            dispatchers[start] = blocks.succ[start]
    return dispatchers, trampolines


def is_compare_node(shape, key=None) -> bool:
    if shape is None or not shape["pure"] or shape["n"] > MAX_NODE_INSNS:
        return False
    if not shape["cmps"] or not shape["branches"]:
        return False
    if key is not None:
        return any(cmp["reg"] == key for cmp in shape["cmps"])
    return True


def writes_register(blocks: Blocks, start, reg) -> bool:
    """Whether the block's run assigns `reg` (not a compare against it)."""
    for ins in blocks.first[start]:
        m = mnemonic(ins["asm"])
        if m in FLAGS_SETTERS or m == "b" or m.startswith("b.") or m in TEST_BRANCHES:
            continue
        ops = operands(ins["asm"])
        if ops and reg_id(ops[0]) == reg:
            return True
    return False


def find_trees(blocks: Blocks, min_nodes: int):
    """Comparison-tree dispatchers.

    The join blocks are thin, side-effect free blocks that at least
    JOIN_MIN_IN_DEGREE different blocks enter by a branch. The tree is the
    closure over successors that are comparison nodes (only register moves, a
    flags-setting compare, conditional branches). The register the nodes
    compare is the state token; a node that compares anything else is not
    part of the tree, which keeps a handler that starts with a compare out.

    Not every join belongs to the dispatcher: a shared handler tail (many
    handlers branch to one block that picks the next token and jumps back)
    is a join too. The dispatcher's own entries are the joins that assign the
    token register (`mov w21, w9`), so only those are kept as roots. A
    handler then runs from the first block after the tree until the tree, or
    one of its entry blocks, is entered again. Leaves are the nodes with a
    successor outside the tree: that successor is a handler entry.
    """
    joins = [s for s in sorted(blocks.runs)
             if len(blocks.pred_branch.get(s, ())) >= JOIN_MIN_IN_DEGREE]
    join_set = set(joins)
    forest = []            # list of block sets, each one tree
    for join in joins:
        shape = blocks.shape_of(join)
        if not shape["pure"] or shape["n"] > MAX_NODE_INSNS:
            continue
        nodes = {join}
        work = [join]
        while work:
            for s in blocks.succ.get(work.pop(), {}):
                if s not in nodes and (s in join_set or is_compare_node(blocks.shape_of(s))):
                    nodes.add(s)
                    work.append(s)
        merged = [t for t in forest if t & nodes]
        forest = [t for t in forest if not (t & nodes)]
        for t in merged:
            nodes |= t
        forest.append(nodes)

    trees = []
    for nodes in forest:
        cmp_regs = Counter(cmp["reg"] for s in nodes - join_set
                           for cmp in blocks.shape_of(s)["cmps"])
        if not cmp_regs:
            continue
        key = cmp_regs.most_common(1)[0][0]
        head = {s for s in nodes & join_set if writes_register(blocks, s, key)}
        if not head:
            head = set(nodes & join_set)
        compare = {s for s in nodes - head
                   if is_compare_node(blocks.shape_of(s), key)}
        roots = sorted(head)
        reach = set(roots)
        work = list(roots)
        while work:
            for s in blocks.succ.get(work.pop(), {}):
                if s in (head | compare) and s not in reach:
                    reach.add(s)
                    work.append(s)
        nodes = reach
        entries = {s for t in nodes for s in blocks.succ.get(t, {}) if s not in nodes}
        if len(nodes) < min_nodes or len(entries) < 2:
            continue
        trees.append({
            "kind": "comparison-tree",
            "key": key,
            "nodes": nodes,
            "roots": roots,
            "entries": entries,
            "observed_nodes": set(nodes),
            "observed_entries": set(entries),
        })
    return trees


def complete_tree(tree, blocks: Blocks, image):
    """Adds the nodes, leaves and handler entries the trace did not execute,
    by following each node's static successors in the image."""
    if image is None:
        return
    static = {}

    def shape_of(start):
        if start in blocks.runs:
            return blocks.shape_of(start)
        if start not in static:
            try:
                static[start] = block_shape(image.block(start)) if image.read(start, 4) else None
            except Exception:
                static[start] = None
        return static[start]

    work = list(tree["nodes"])
    while work:
        shape = shape_of(work.pop())
        if shape is None:
            continue
        for s in successors_of(shape):
            if s is None or s in tree["nodes"]:
                continue
            other = shape_of(s)
            if is_compare_node(other, tree["key"]):
                tree["nodes"].add(s)
                work.append(s)
            else:
                tree["entries"].add(s)


def build_tree(tree, blocks: Blocks, image, dispatch_count: int) -> dict:
    """One comparison tree as it goes into handlers.json (JSON types only)."""
    static = {}

    def shape_of(start):
        if start in blocks.runs:
            return blocks.shape_of(start)
        if start not in static:
            static[start] = block_shape(image.block(start))
        return static[start]

    width = 32
    for s in tree["observed_nodes"]:
        for cmp in blocks.shape_of(s)["cmps"]:
            if not cmp["name"].startswith("w"):
                width = 64
    mask = (1 << width) - 1
    nodes = tree["nodes"]
    entries = tree["entries"]

    node_list = []
    for s in sorted(nodes):
        shape = shape_of(s)
        handlers = []
        for br in shape["branches"]:
            if br["target"] in entries:
                handlers.append({"via": "taken", "entry_pc": br["target"], "when": br["cond"]})
            if br["fallthrough"] in entries:
                handlers.append({"via": "fallthrough", "entry_pc": br["fallthrough"],
                                 "when": "not " + br["cond"]})
        node_list.append({
            "block": s,
            "start_pc": s,
            "observed": s in tree["observed_nodes"],
            "runs": blocks.runs.get(s, 0),
            "compares": [{"reg": cmp["reg"], "name": cmp["name"], "imm": cmp["imm"],
                          "imm_hex": f"{cmp['imm']:#x}" if cmp["imm"] is not None else None}
                         for cmp in shape["cmps"]],
            "branches": shape["branches"],
            "leaf": bool(handlers),
            "handlers": handlers,
        })
    leaves = [n for n in node_list if n["leaf"]]

    # token -> handler from the leaves' equality tests: `b.eq #H` sends the
    # token equal to the immediate to H, `b.ne #H` sends every other token.
    table = {}
    for n in leaves:
        imm = n["compares"][-1]["imm"] if n["compares"] else None
        if imm is None:
            continue
        for h in n["handlers"]:
            if h["when"] in ("eq", "not ne"):
                table[imm & mask] = h["entry_pc"]

    return {
        "kind": "comparison-tree",
        "key_register": f"{'w' if width == 32 else 'x'}{tree['key']}",
        "roots": [{"block": r, "start_pc": r,
                   "branch_in_degree": len(blocks.pred_branch.get(r, ()))}
                  for r in tree["roots"]],
        "node_count": len(node_list),
        "observed_node_count": len(tree["observed_nodes"]),
        "leaf_count": len(leaves),
        "handler_entry_count": len(entries),
        "observed_handler_entry_count": len(tree["observed_entries"]),
        "dispatch_count": dispatch_count,
        "token_table": [{"token": t, "token_hex": f"{t:#x}", "handler_entry_pc": h}
                        for t, h in sorted(table.items())],
        "nodes": node_list,
        "handler_entries": sorted(entries),
        # Every handler entry with its first instructions from the image, so
        # the ones this trace never executed can still be read.
        "handler_code": [
            {"entry_pc": e, "observed": e in tree["observed_entries"],
             "insns": [{"pc": x["pc"], "asm": x["asm"]}
                       for x in (blocks.first[e] if e in blocks.first else
                                 (image.block(e) if image else []))][:24]}
            for e in sorted(entries)
        ],
    }


# ---------------------------------------------------------------------------
# Handler segmentation

def segment_handlers(invs, exec_order, blocks: Blocks, dispatchers, trees, pcs=None,
                     sample: int = 64):
    """Walks each invocation: dispatch -> next block is a handler entry.

    Every executed block is attributed to the handler execution that was
    running: run k of an invocation belongs to the owner of position k. A
    handler runs from the first block after a dispatcher until the next
    dispatcher block (for a tree: any node of the tree, whichever way it was
    entered). Before the first dispatch nothing is owned.

    With a block-granularity trace the instruction effects are read from the
    image for the first `sample` executions of every handler only; the rest
    are counted, so a run of millions of dispatches stays bounded.
    """
    dispatch_set = set(dispatchers)
    for tree in trees:
        dispatch_set.update(tree["nodes"])
    tree_entries = set()
    for tree in trees:
        tree_entries.update(tree["entries"])
    keys = [tree["key"] for tree in trees]
    # A leaf's equality test names the token exactly: `b.eq #H` taken (or
    # `b.ne #H` fallen through) means token == the immediate just compared.
    leaf_info = {}
    for tree in trees:
        for n in tree["nodes"]:
            if n not in blocks.runs:
                continue
            shape = blocks.shape_of(n)
            if not shape["branches"]:
                continue
            last = shape["branches"][-1]
            if last["target"] in tree["entries"] or last["fallthrough"] in tree["entries"]:
                leaf_info[n] = (last["cond"], shape["cmps"][-1]["imm"] if shape["cmps"] else None,
                                last["target"], last["fallthrough"])
    block_mode = blocks.mode == "block"
    materialized = Counter()   # handler entry -> executions whose effects were read

    def run_of(seq, start, a, b):
        """The instructions of one block execution, or None when a
        block-granularity trace has passed its sample for this handler."""
        if not block_mode:
            return seq[a:b]
        return block_instructions(pcs, start, a)

    handlers = {}
    dispatches = Counter()
    sequences = []
    for inv, order in zip(invs, exec_order):
        seq = inv.get("insns") or []
        execs = []            # (entry, [(start, a, b), ...], token, leaf)
        owners = []
        cur = None
        started = False
        leaf = None
        token = None
        for start, a, b in order:
            if start in dispatch_set:
                # Token as the dispatcher leaves it: whatever was last written
                # into the key register (`mov w21, w9` at DroidGuard's root).
                if not block_mode:
                    for ins in seq[a:b]:
                        for key in keys:
                            change = (ins.get("regs") or {}).get(str(key))
                            if change is not None:
                                token = change[1]
                if cur is None:
                    leaf = start
                cur = None
                started = True
            elif cur is None and started:
                info = leaf_info.get(leaf)
                if (info and info[1] is not None and
                        ((info[0] == "eq" and start == info[2]) or
                         (info[0] == "ne" and start == info[3]))):
                    token = info[1]
                execs.append((start, [], token, leaf))
                cur = len(execs) - 1
                owners.append(cur)
                token = None
                continue
            owners.append(cur)
        for (start, a, b), owner in zip(order, owners):
            if owner is not None:
                execs[owner][1].append((start, a, b))
        sequence = []
        for entry, runlist, token, leaf in execs:
            sequence.append({"handler_block": entry, "start_pc": entry,
                             "leaf_block": leaf, "leaf_pc": leaf,
                             "token": token, "token_hex": f"{token:#x}" if token is not None else None})
            h = handlers.get(entry)
            if h is None:
                h = handlers[entry] = new_handler(entry, entry, "tree" if entry in tree_entries
                                                  else "branch")
            h["executions"] += 1
            if token is not None:
                h["tokens"][token & 0xFFFFFFFFFFFFFFFF] += 1
            if block_mode and materialized[entry] >= sample:
                continue
            materialized[entry] += 1
            for start, a, b in runlist:
                run = run_of(seq, start, a, b)
                if block_mode and b:
                    run[-1]["regs"] = b   # the block's net register effect
                accumulate(h, run)
                if len(h["examples"]) < 2 and run[0]["pc"] == entry:
                    h["examples"].append([{"pc": ins["pc"], "asm": ins["asm"],
                                           "il": ins.get("il", [])} for ins in run[:24]])
                if start not in h["blocks"]:
                    h["blocks"].append(start)
        sequences.append(sequence)
        dispatches.update(e["handler_block"] for e in sequence)
    return handlers, dispatches, sequences


def observed_code(doc):
    """The bytecode stream, recovered from 1-byte reads with consecutive
    addresses (the interpreter fetches opcode and operand from it)."""
    reads = set()
    for inv in doc["invocations"]:
        for ins in inv.get("insns") or []:
            for m in ins.get("mem", []):
                if m["op"] == "r" and m["size"] == 1 and m.get("value") is not None:
                    reads.add((m["addr"], m["value"] & 0xFF))
    ordered = sorted(reads)
    best = []
    run = []
    prev = None
    for addr, value in ordered:
        if prev is not None and addr == prev + 1:
            run.append((addr, value))
        else:
            run = [(addr, value)]
        prev = addr
        if len(run) > len(best):
            best = list(run)
    if not best:
        return None
    base = best[0][0]
    return {"base": base, "length": len(best),
            "bytes": bytes(v for _, v in best).hex()}


def find_call_handlers(invs):
    """Third dispatcher shape: an indirect call whose target varies.

    Function-pointer VMs (VMPacker uses a table of handler functions called
    with `blr`) look like this. The handler body is the trace slice between
    the `blr` and the `ret` that returns to callsite+4.
    """
    sites = defaultdict(Counter)
    occurrences = []
    for inv_index, inv in enumerate(invs):
        for index, ins in enumerate(inv.get("insns") or []):
            call = ins.get("call")
            if not call or call.get("target_off") is None:
                continue
            if mnemonic(ins["asm"]) not in ("blr", "blraa", "blrab"):
                continue
            sites[ins["pc"]][call["target_off"]] += 1
            occurrences.append((inv_index, index, ins["pc"], call["target_off"]))

    dispatch_sites = {pc: cnt for pc, cnt in sites.items() if len(cnt) > 1}
    handlers = {}
    for inv_index, index, callsite, target in occurrences:
        if callsite not in dispatch_sites:
            continue
        seq = invs[inv_index]["insns"]
        body = []
        j = index + 1
        while j < len(seq):
            body.append(seq[j])
            if ((seq[j]["flags"] & 2) and j + 1 < len(seq) and
                    seq[j + 1]["pc"] == callsite + 4):
                break
            j += 1
        if not body:
            continue
        entry = body[0]["pc"]
        h = handlers.setdefault(entry, new_handler(f"call@{entry:#x}", entry, "call"))
        h["executions"] += 1
        accumulate(h, body)
        if len(h["examples"]) < 2:
            h["examples"].append([{"pc": ins["pc"], "asm": ins["asm"],
                                   "il": ins.get("il", [])} for ins in body[:24]])

    for h in handlers.values():
        finish_handler(h)
    return handlers, dispatch_sites


def analyze(doc, image_path=None, static=True, min_tree_nodes=4):
    """Everything `vmp_handlers.py` does, as a function (the pipeline driver
    calls it)."""
    invs, exec_order, blocks = build_graph(doc)
    image = None
    if static:
        for candidate in (image_path, doc.get("image")):
            if not candidate:
                continue
            try:
                image = Image(candidate)
                break
            except (OSError, ValueError, struct.error, IndexError):
                image = None
    plt_ranges = image.plt() if image else []
    dispatchers, trampolines = find_dispatchers(blocks, plt_ranges)
    trees = find_trees(blocks, min_tree_nodes)
    for tree in trees:
        complete_tree(tree, blocks, image)
    handlers, dispatches, sequences = segment_handlers(
        invs, exec_order, blocks, dispatchers, trees, doc.get("pcs"))
    built = []
    for tree in trees:
        dispatch_count = sum(1 for seq in sequences for e in seq if e["leaf_pc"] in tree["nodes"])
        built.append(build_tree(tree, blocks, image, dispatch_count))
    trees = built
    for h in handlers.values():
        finish_handler(h)
    call_handlers, call_sites = find_call_handlers(invs)
    all_handlers = sorted(list(handlers.values()) + list(call_handlers.values()),
                          key=lambda h: h["entry_pc"] or 0)
    return {
        "tool": "vmp_handlers",
        "version": 2,
        "trace": doc.get("trace", {}),
        "function": doc.get("function", {}),
        "observed_code": observed_code(doc),
        "execution_sequences": sequences,
        "dispatchers": [
            {
                "block": block,
                "start_pc": block,
                "terminator": blocks.term.get(block, ""),
                "targets": [
                    {"block": target, "start_pc": target, "count": count}
                    for target, count in succ.most_common()
                ],
            }
            for block, succ in dispatchers.items()
        ],
        "trampolines": sorted(trampolines.values(), key=lambda t: t["start_pc"]),
        "tree_dispatchers": trees,
        "call_dispatchers": [
            {
                "callsite_pc": pc,
                "targets": [
                    {"entry_pc": target, "count": count}
                    for target, count in cnt.most_common()
                ],
            }
            for pc, cnt in call_sites.items()
        ],
        "dispatches": [
            {"handler_block": block, "start_pc": block, "count": count}
            for block, count in dispatches.most_common()
        ],
        "handlers": all_handlers,
        "stats": {
            "dispatchers": len(dispatchers),
            "trampolines": len(trampolines),
            "tree_dispatchers": len(trees),
            "tree_nodes": sum(t["node_count"] for t in trees),
            "tree_leaves": sum(t["leaf_count"] for t in trees),
            "handlers": len(all_handlers),
            "call_dispatchers": len(call_sites),
            "invocations": len(invs),
        },
    }


def report(result: dict) -> str:
    s = result["stats"]
    lines = [f"{s['dispatchers']} branch dispatcher(s), "
             f"{s['tree_dispatchers']} comparison tree(s), "
             f"{s['call_dispatchers']} call dispatcher(s), "
             f"{s['handlers']} handler(s), {s['invocations']} invocation(s)"]
    if result.get("trampolines"):
        lines.append("  indirect-branch trampolines left out: " +
                     ", ".join(f"{t['start_pc']:#x} ({t['reason']})" for t in result["trampolines"]))
    for tree in result.get("tree_dispatchers", []):
        roots = ", ".join(f"{r['start_pc']:#x} (in {r['branch_in_degree']})" for r in tree["roots"])
        lines.append(f"  comparison tree: key {tree['key_register']}, roots {roots}; "
                     f"{tree['node_count']} nodes ({tree['observed_node_count']} executed), "
                     f"{tree['leaf_count']} leaves, {tree['handler_entry_count']} handler entries "
                     f"({tree['observed_handler_entry_count']} executed), "
                     f"{tree['dispatch_count']} dispatches, "
                     f"{len(tree['token_table'])} token(s) resolved")
    for h in result["handlers"]:
        regs = ",".join(str(r) for r in h["regs_written"]) or "-"
        lines.append(f"  handler @{h['entry_pc']:#x}  executed {h['executions']}x  "
                     f"{len(h['pcs'])} insns  regs={regs}  "
                     f"writes={len(h['mem_writes'])} reads={len(h['mem_reads'])}"
                     + (f"  tokens={h['token_count']}" if h.get("token_count") else ""))
    return "\n".join(lines)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ir")
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--image", help="ELF of the traced module (default: the IR's image)")
    ap.add_argument("--no-static", action="store_true",
                    help="do not complete comparison trees from the image")
    ap.add_argument("--min-tree-nodes", type=int, default=4,
                    help="smallest block count reported as a tree (default 4)")
    args = ap.parse_args()

    with open(args.ir, encoding="utf-8") as f:
        doc = json.load(f)
    result = analyze(doc, args.image, not args.no_static, args.min_tree_nodes)
    with open(args.out, "w", encoding="utf-8") as f:
        json.dump(result, f, indent=1)
    print(f"{args.out}: {report(result)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
