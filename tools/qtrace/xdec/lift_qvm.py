#!/usr/bin/env python3
"""Lift a traced direct-threaded VM into xdec IL, decompile it, verify it.

This is the last mile of the qtrace -> xdec devirtualization pipeline:

  qtrace (device)      executed interpreter instructions + values
      -> qtrace_ir.py   annotated IL (pc -> lifted/SSA + dataflow)
      -> vmp_handlers.py  dispatcher, handler entries, bytecode bytes,
                          and the handler execution sequence
      -> lift_qvm.py    handler map -> virtual il::Function -> C + bit-exact
                          execution against the value observed in the trace

The handler semantics are classified from the handler's observed 1-byte
memory accesses and arithmetic (and can be overridden with --map). The
opcode -> handler association is *derived from the trace itself*: the i-th
bytecode step executed handler `execution_sequences[0][i]`.

    lift_qvm.py --handlers handlers.json --ir trace.ir.json -o vm.c

Requires pyxdec (build xdec with -DXDEC_BUILD_PYTHON=ON and point
--xdec at build/bin/xdec).
"""

from __future__ import annotations

import argparse
import json
import os
import sys
from pathlib import Path

K = 0x9E3779B97F4A7C15
MASK64 = (1 << 64) - 1


def import_xdec(xdec_bin: str):
    sys.path.insert(0, str(Path(xdec_bin).resolve().parent))
    import xdec  # noqa: E402
    return xdec


def class_text(handler: dict) -> str:
    text = " ".join(ins["asm"] for ins in handler["examples"][0])
    return " ".join(text.split())


def classify(handler: dict):
    """Best-effort handler -> virtual op classification.

    Returns (op, operand_kind) or None. Override with --map for anything the
    heuristics miss; real VMPs routinely need a few manual entries.
    """
    text = class_text(handler)
    if "ret" in text.split():
        return ("halt", "none")
    if "str x0, [x2" in text or "str\tx0, [x2" in text:
        return ("st", "reg")
    if "ldr x0, [x2" in text or "ldr\tx0, [x2" in text:
        return ("ld", "reg")
    if "add x0, x12, x0" in text:
        return ("add", "reg")
    if "mul x12" in text or "eor" in text:
        return ("xor", "imm")
    if "ldrb w0" in text:
        return ("mov", "imm")
    return None


def decode(code: bytes, sequence: list[int], classes: dict[int, tuple]):
    """Walks the bytecode using the observed handler sequence as the opcode
    decoder. Returns (instructions, consumed)."""
    pc = 0
    insns = []
    for handler_pc in sequence:
        if pc >= len(code):
            raise SystemExit(f"bytecode overrun at pc={pc:#x}")
        opcode = code[pc]
        pc += 1
        cls = classes.get(handler_pc)
        if cls is None:
            raise SystemExit(f"no semantics for handler {handler_pc:#x}")
        op, operand_kind = cls
        operand = None
        if operand_kind == "imm":
            if pc >= len(code):
                raise SystemExit("bytecode overrun reading an immediate")
            operand = code[pc]
            pc += 1
        elif operand_kind == "reg":
            if pc >= len(code):
                raise SystemExit("bytecode overrun reading a register index")
            operand = code[pc] & 7
            pc += 1
        insns.append({"pc": len(insns), "opcode": opcode, "op": op,
                      "operand": operand, "handler": handler_pc})
    return insns, pc


def lift(insns: list[dict], xdec):
    rf = xdec.il.RegisterFile()
    acc = rf.add("acc", 64, xdec.il.RegClass.General)
    regs = [rf.add(f"r{i}", 64, xdec.il.RegClass.General) for i in range(8)]

    builder = xdec.il.FunctionBuilder(xdec.Arch.Custom64, rf, 0, "vm_program")
    blocks = [builder.create_block(i) for i in range(len(insns) + 1)]
    exit_block = blocks[len(insns)]

    for i, ins in enumerate(insns):
        builder.set_insert_point(blocks[i])
        builder.set_current_va(ins["pc"])
        op, operand = ins["op"], ins["operand"]
        if op == "mov":
            builder.write_reg(acc, builder.i64(operand))
        elif op == "add":
            builder.write_reg(acc, builder.add(builder.read_reg(acc),
                                               builder.read_reg(regs[operand])))
        elif op == "xor":
            builder.write_reg(acc, builder.xor_(
                builder.read_reg(acc), builder.i64((operand * K) & MASK64)))
        elif op == "st":
            builder.write_reg(regs[operand], builder.read_reg(acc))
        elif op == "ld":
            builder.write_reg(acc, builder.read_reg(regs[operand]))
        elif op == "halt":
            # xdec's Return takes no operands: the value is already in the
            # ABI return register (acc).
            builder.ret()
            continue
        else:
            raise SystemExit(f"unknown op {op}")
        builder.branch(blocks[i + 1])

    builder.set_insert_point(exit_block)
    builder.ret()

    abi = xdec.AbiSpec(
        name="qvm",
        int_ret_regs=[acc],
        callee_saved_regs=regs + [acc],
        caller_saved_regs=[],
    )
    return builder.finalize(xdec.il.Maturity.Cfg), abi


def run_il(xdec, fn, abi, max_steps=100000) -> int:
    interp = xdec.il.Interpreter(fn)
    return interp.call(args=[], stack_top=0x100000, abi=abi,
                       max_steps=max_steps)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--handlers", required=True)
    ap.add_argument("--ir", required=True, help="trace.ir.json (observed return)")
    ap.add_argument("--map", help='handler overrides: {"0x4df0": ["mov","imm"]}')
    ap.add_argument("--xdec", default=None,
                    help="xdec binary (default: $XDEC_BIN or tools/xdec/build/bin/xdec)")
    ap.add_argument("-o", "--out", required=True, help="output C file")
    args = ap.parse_args()

    xdec_bin = args.xdec or os.environ.get("XDEC_BIN")
    if xdec_bin is None:
        xdec_bin = str(Path(__file__).resolve().parents[3] / "tools" / "xdec" / "build" / "bin" / "xdec")
    xdec = import_xdec(xdec_bin)

    handlers_doc = json.load(open(args.handlers, encoding="utf-8"))
    ir = json.load(open(args.ir, encoding="utf-8"))
    code_doc = handlers_doc.get("observed_code")
    if not code_doc:
        raise SystemExit("handlers.json has no observed_code (no 1-byte fetches?)")
    code = bytes.fromhex(code_doc["bytes"])
    sequences = handlers_doc.get("execution_sequences") or []
    if not sequences or not sequences[0]:
        raise SystemExit("no execution sequence; the trace has no dispatcher")
    sequence = [entry["start_pc"] for entry in sequences[0]]

    overrides = {}
    if args.map:
        # Either inline JSON (as shown in the help text) or a file holding it.
        raw = json.loads(args.map if args.map.lstrip().startswith("{")
                         else Path(args.map).read_text(encoding="utf-8"))
        overrides = {int(k, 0): tuple(v) for k, v in raw.items()}

    classes = {}
    for h in handlers_doc["handlers"]:
        pc = h["entry_pc"]
        cls = overrides.get(pc) or classify(h)
        if cls is None:
            print(f"warning: handler {pc:#x} has no classification; "
                  f"add it to --map", file=sys.stderr)
        else:
            classes[pc] = cls

    insns, consumed = decode(code, sequence, classes)
    for i, ins in enumerate(insns):
        if ins["op"] == "halt":
            insns = insns[: i + 1]
            break
    else:
        raise SystemExit("the traced program never halted")
    print(f"bytecode: {len(code)} bytes, {consumed} consumed, "
          f"{len(insns)} virtual instructions")
    for ins in insns:
        print(f"  [{ins['pc']:02d}] op={ins['op']:<5} operand={ins['operand']} "
              f"(opcode byte {ins['opcode']:#04x}, handler {ins['handler']:#x})")

    fn, abi = lift(insns, xdec)
    res = xdec.decompile_from_il(fn, abi=abi, structured_exprs=True,
                                 capture_ast=False)
    Path(args.out).write_text(res.c_text, encoding="utf-8")

    expected = ir["invocations"][0].get("ret")
    # decompile_from_il consumes the function; lift again for the interpreter.
    check_fn, _ = lift(insns, xdec)
    got = run_il(xdec, check_fn, abi)
    print(f"wrote {args.out}")
    print(f"IL interpreter: {got:#x}  native trace: {expected:#x}  "
          f"{'MATCH' if got == expected else 'MISMATCH'}")
    return 0 if got == expected else 1


if __name__ == "__main__":
    raise SystemExit(main())
