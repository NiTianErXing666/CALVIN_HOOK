#!/usr/bin/env python3
"""Recover VM handler structure from a qtrace-annotated IR document.

Input is the JSON produced by qtrace_ir.py for a traced *interpreter* (a
function that runs a custom bytecode: `switch (op) { ... }`, a jump table, or a
direct-threaded dispatcher). The tool:

  * rebuilds the executed block graph and its observed successors;
  * finds dispatcher blocks (indirect branch with varying targets);
  * segments every invocation into handler executions;
  * summarizes each handler's effects (registers written, memory reads/writes,
    calls) so the next stage can map handler -> virtual opcode.

Output: handlers.json, the input of the devirtualization stage (xdec
FunctionBuilder + decompile_from_il).

    vmp_handlers.py trace.ir.json -o handlers.json
"""

from __future__ import annotations

import argparse
import json
from collections import Counter, defaultdict


def mnemonic(asm: str) -> str:
    return asm.strip().split()[0] if asm.strip() else "?"


def block_key(insn) -> str:
    return insn.get("block") or f"ext@{insn['pc']:#x}"


def is_indirect_terminator(asm: str) -> bool:
    mn = mnemonic(asm)
    return mn in ("br", "braa", "brab", "brx")


def build_graph(doc):
    invs = doc["invocations"]
    block_succ = defaultdict(Counter)   # block -> successor block counts
    block_insns = {}                    # block -> ordered unique pcs
    block_asm = {}                      # block -> last asm
    block_start = {}
    exec_order = []                     # per invocation: [block keys]

    for inv in invs:
        seq = inv["insns"]
        order = []
        for ins in seq:
            b = block_key(ins)
            if not order or order[-1] != b:
                order.append(b)
            block_insns.setdefault(b, [])
            if ins["pc"] not in block_insns[b]:
                block_insns[b].append(ins["pc"])
            block_asm[b] = ins["asm"]
            block_start.setdefault(b, ins["pc"])
        exec_order.append(order)
        for a, b in zip(order, order[1:]):
            block_succ[a][b] += 1
    return invs, exec_order, block_succ, block_insns, block_asm, block_start


def find_dispatchers(block_succ, block_asm):
    """Blocks whose terminator is an indirect branch (the VM's dispatch).

    A dispatcher may have shown only one target in a short trace; it is still
    the dispatch point, so target multiplicity is not required.
    """
    out = {}
    for block, succ in block_succ.items():
        if is_indirect_terminator(block_asm.get(block, "")):
            out[block] = succ
    return out


def segment_handlers(invs, exec_order, dispatchers, block_asm, block_start):
    """Walks each invocation: dispatcher -> next block is a handler entry."""
    handlers = {}  # entry_block -> handler dict
    dispatches = Counter()
    sequences = []  # per invocation: handler entry blocks in execution order
    for inv, order in zip(invs, exec_order):
        sequence = []
        i = 0
        while i < len(order):
            block = order[i]
            if block not in dispatchers:
                i += 1
                continue
            # The block after the dispatcher is the selected handler.
            if i + 1 >= len(order):
                break
            entry_block = order[i + 1]
            dispatches[entry_block] += 1
            sequence.append(entry_block)
            # Handler body: blocks until the next dispatcher block.
            j = i + 1
            body = []
            while j < len(order) and order[j] not in dispatchers:
                body.append(order[j])
                j += 1
            h = handlers.setdefault(entry_block, {
                "entry_block": entry_block,
                "entry_pc": block_start.get(entry_block),
                "executions": 0,
                "blocks": [],
                "pcs": set(),
                "regs_written": set(),
                "mem_reads": Counter(),
                "mem_writes": Counter(),
                "calls": Counter(),
                "examples": [],
            })
            h["executions"] += 1
            for b in [entry_block] + body:
                if b not in h["blocks"]:
                    h["blocks"].append(b)
            # Pull instruction facts for the blocks in order.
            pc_index = {}
            for ins in inv["insns"]:
                pc_index.setdefault(ins["pc"], ins)
            example = []
            for b in [entry_block] + body:
                for ins in inv["insns"]:
                    if block_key(ins) != b:
                        continue
                    h["pcs"].add(ins["pc"])
                    for reg in ins.get("regs", {}):
                        h["regs_written"].add(reg)
                    for m in ins.get("mem", []):
                        key = (m["addr"], m["size"])
                        if m["op"] == "w":
                            h["mem_writes"][(m["size"], m.get("value"))] += 1
                        else:
                            h["mem_reads"][(m["size"], m.get("value"))] += 1
                    if ins.get("call"):
                        h["calls"][ins["call"].get("sym", "?")] += 1
                    if len(example) < 24:
                        example.append({"pc": ins["pc"], "asm": ins["asm"],
                                        "il": ins.get("il", [])})
            if len(h["examples"]) < 2:
                h["examples"].append(example)
            i = j
        sequences.append(sequence)
    for h in handlers.values():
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
        h["regs_written"] = sorted(h["regs_written"])
    return handlers, dispatches, sequences


def observed_code(doc):
    """The bytecode stream, recovered from 1-byte reads with consecutive
    addresses (the interpreter fetches opcode and operand from it)."""
    reads = set()
    for inv in doc["invocations"]:
        for ins in inv["insns"]:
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
    """Second dispatcher shape: an indirect call whose target varies.

    Function-pointer VMs (VMPacker uses a table of handler functions called
    with `blr`) look like this. The handler body is the trace slice between
    the `blr` and the `ret` that returns to callsite+4.
    """
    sites = defaultdict(Counter)
    occurrences = []
    for inv_index, inv in enumerate(invs):
        for index, ins in enumerate(inv["insns"]):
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
        h = handlers.setdefault(entry, {
            "kind": "call",
            "entry_block": f"call@{entry:#x}",
            "entry_pc": entry,
            "executions": 0,
            "blocks": [],
            "pcs": set(),
            "regs_written": set(),
            "mem_reads": Counter(),
            "mem_writes": Counter(),
            "calls": Counter(),
            "examples": [],
        })
        h["executions"] += 1
        example = []
        for ins in body:
            h["pcs"].add(ins["pc"])
            for reg in ins.get("regs", {}):
                h["regs_written"].add(reg)
            for m in ins.get("mem", []):
                if m["op"] == "w":
                    h["mem_writes"][(m["size"], m.get("value"))] += 1
                else:
                    h["mem_reads"][(m["size"], m.get("value"))] += 1
            if ins.get("call"):
                h["calls"][ins["call"].get("sym", "?")] += 1
            if len(example) < 24:
                example.append({"pc": ins["pc"], "asm": ins["asm"],
                                "il": ins.get("il", [])})
        if len(h["examples"]) < 2:
            h["examples"].append(example)

    for h in handlers.values():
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
        h["regs_written"] = sorted(h["regs_written"])
    return handlers, dispatch_sites

def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ir")
    ap.add_argument("-o", "--out", required=True)
    args = ap.parse_args()

    doc = json.load(open(args.ir, encoding="utf-8"))
    invs, exec_order, block_succ, block_insns, block_asm, block_start = build_graph(doc)
    dispatchers = find_dispatchers(block_succ, block_asm)
    handlers, dispatches, sequences = segment_handlers(
        invs, exec_order, dispatchers, block_asm, block_start)
    call_handlers, call_sites = find_call_handlers(invs)
    all_handlers = list(handlers.values()) + list(call_handlers.values())

    result = {
        "tool": "vmp_handlers",
        "version": 1,
        "trace": doc.get("trace", {}),
        "function": doc.get("function", {}),
        "observed_code": observed_code(doc),
        "execution_sequences": [
            [{"handler_block": b, "start_pc": block_start.get(b)} for b in seq]
            for seq in sequences
        ],
        "dispatchers": [
            {
                "block": block,
                "start_pc": block_start.get(block),
                "terminator": block_asm.get(block, ""),
                "targets": [
                    {"block": target, "start_pc": block_start.get(target),
                     "count": count}
                    for target, count in succ.most_common()
                ],
            }
            for block, succ in dispatchers.items()
        ],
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
            {"handler_block": block, "start_pc": block_start.get(block),
             "count": count}
            for block, count in dispatches.most_common()
        ],
        "handlers": sorted(all_handlers,
                           key=lambda h: h["entry_pc"] or 0),
        "stats": {
            "dispatchers": len(dispatchers),
            "handlers": len(all_handlers),
            "call_dispatchers": len(call_sites),
            "invocations": len(invs),
        },
    }
    json.dump(result, open(args.out, "w", encoding="utf-8"), indent=1)
    print(f"{args.out}: {len(dispatchers)} branch dispatcher(s), "
          f"{len(call_sites)} call dispatcher(s), "
          f"{len(all_handlers)} handler(s), {len(invs)} invocation(s)")
    for h in result["handlers"]:
        print(f"  handler @{h['entry_pc']:#x}  executed {h['executions']}x  "
              f"{len(h['pcs'])} insns  regs={','.join(h['regs_written']) or '-'}  "
              f"writes={len(h['mem_writes'])} reads={len(h['mem_reads'])}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
