#!/usr/bin/env python3
"""qtrace -> xdec in one command.

Runs the stages that otherwise take four commands with flags that must agree:

    export        QTRB -> xdec tracedb engine (+ a nested-callgraph engine)
    decompile     the hooked function, and the in-module functions it calls
    IR            executed instructions joined with xdec's IL and the observed
                  registers / memory / call arguments
    handlers      VM dispatchers, handlers, bytecode, execution sequences

    pipeline.py trace.bin... --image libfoo.so -o out/

One trace of an exported wrapper is enough: the nested engine lets xdec
decompile each callee by offset, so a VM interpreter behind the wrapper is
found and decompiled without a second device pass.

Output (in -o):
    engine/            tracedb v6, one invocation per call of the hooked function
    engine.calls/      same rows, callgraph nested per in-module call + callees.json
    fn-<entry>.c       the hooked function
    fn-<offset>.c      the callees that carry most of the execution
    trace.ir.json      annotated IR (first --max-invocations calls)
    handlers.json      dispatcher / handler recovery over the whole trace
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import qtrace_ir  # noqa: E402
import vmp_handlers  # noqa: E402


def default_qtrace() -> str:
    return str(Path(__file__).resolve().parents[1] / ".build-host" / "qtrace")


def run(cmd: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, text=True)


def decompile(xdec: str, image: Path, offset: int, engine: Path, out: Path) -> bool:
    proc = run([xdec, "decompile", str(image), hex(offset), "--engine", str(engine),
                "-o", str(out)])
    if proc.returncode != 0:
        print(f"  xdec decompile {offset:#x} failed: {(proc.stderr or proc.stdout).strip()[-300:]}")
        return False
    return True


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("trace", nargs="+", help="QTRB trace file(s) of one run")
    ap.add_argument("--image", required=True, help="the traced module (.so), for xdec")
    ap.add_argument("-o", "--out", help="output directory (default <trace>-xdec/)")
    ap.add_argument("--entry", help="hooked function's offset (default: from the trace)")
    ap.add_argument("--qtrace", default=default_qtrace(), help="host qtrace binary")
    ap.add_argument("--xdec", default=os.environ.get("XDEC_BIN") or qtrace_ir.default_xdec(),
                    help="xdec binary (default: $XDEC_BIN or tools/xdec/build/bin/xdec)")
    ap.add_argument("--max-callees", type=int, default=6,
                    help="decompile at most this many in-module callees (default 6)")
    ap.add_argument("--no-ir", action="store_true", help="skip the annotated IR and handlers")
    ap.add_argument("--max-invocations", type=int, default=4,
                    help="annotate the first N calls of the first trace (default 4)")
    ap.add_argument("--max-handler-il", type=int, default=32,
                    help="lift the IL of at most this many handler bodies")
    ap.add_argument("--max-ir-insns", type=int, default=2_000_000,
                    help="refuse an IR over this many executed instructions")
    ap.add_argument("--sample-blocks", type=int, default=64,
                    help="block-granularity traces: expand each block in full this many "
                         "times, keep its first and last row afterwards (default 64)")
    args = ap.parse_args()

    traces = [Path(t) for t in args.trace]
    for t in traces:
        if not t.is_file():
            raise SystemExit(f"{t}: no such trace")
    image = Path(args.image)
    if not image.is_file():
        raise SystemExit(f"{image}: no such image")
    for tool in (args.qtrace, args.xdec):
        if not Path(tool).exists():
            raise SystemExit(f"{tool} not found (build tools/qtrace and tools/xdec)")
    meta = qtrace_ir.read_meta(traces[0])
    entry = int(args.entry, 0) if args.entry else meta.get("target_off", 0)
    out = Path(args.out) if args.out else traces[0].with_name(traces[0].stem + "-xdec")
    out.mkdir(parents=True, exist_ok=True)
    engine = out / "engine"
    calls_engine = out / "engine.calls"

    print(f"== {meta.get('module')}  entry {entry:#x} ({meta.get('target') or 'no symbol'})"
          f"  pid {meta.get('pid')}")

    # 1. engines. --image lets the exporter drop rows executed in other modules.
    proc = run([args.qtrace, "export", *[str(t) for t in traces], "-o", str(engine),
                "--image", str(image), "--calls", "--sample-blocks", str(args.sample_blocks)])
    sys.stderr.write(proc.stderr)
    if proc.returncode != 0:
        return proc.returncode
    callees = []
    if (calls_engine / "callees.json").is_file():
        callees = json.loads((calls_engine / "callees.json").read_text())["callees"]
    match = re.search(r"export: wrote .*?\(threads=\d+, insns=(\d+)", proc.stderr)
    total = int(match.group(1)) if match else 0

    # 2. the hooked function, then the callees that carry the execution.
    print(f"== decompile ({image.name})")
    decompile(args.xdec, image, entry, engine, out / f"fn-{entry:#x}.c")
    # Depth-1 frames are disjoint and lie inside the hooked function's frame,
    # so what is left is what that function executed itself.
    direct = [c for c in callees if c.get("depth", 1) == 1]
    own = max(total - sum(c["insns"] for c in direct), 0)
    if total:
        print(f"  {entry:#x} itself: {own:,} rows of {total:,} ({own / total:.1%})")
    for c in [c for c in callees if c["insns"] >= 16][: args.max_callees]:
        if decompile(args.xdec, image, c["offset"], calls_engine, out / f"fn-{c['offset']:#x}.c"):
            callers = ", ".join(f"{x:#x}" for x in c["callers"])
            print(f"  callee {c['offset']:#x} (depth {c.get('depth', 1)}): {c['calls']} call(s), "
                  f"{c['insns']:,} rows ({c['insns'] / max(total, 1):.1%}), from {callers}"
                  f"  -> fn-{c['offset']:#x}.c")
    if direct and total:
        top = max(direct, key=lambda c: c["insns"])
        if top["insns"] / total > 0.5:
            print(f"  -> {entry:#x} is a wrapper: {top['insns'] / total:.1%} of the trace runs in "
                  f"{top['offset']:#x}. Any deeper callee: xdec decompile {image.name} "
                  f"<offset> --engine {calls_engine}")

    if args.no_ir:
        print(f"== done: {out}")
        return 0

    # 3. annotated IR + 4. handler recovery, on the first trace only.
    meta_t, invocations = qtrace_ir.load_trace(traces[0], str(image), args.max_invocations)
    # A block-granularity trace names blocks; its size is the block count.
    block_trace = bool(invocations) and invocations[0].get("blocks") is not None
    rows = (sum(len(inv["blocks"]) for inv in invocations) if block_trace
            else sum(len(inv["insns"]) for inv in invocations))
    if not block_trace and rows > args.max_ir_insns:
        print(f"== IR skipped: the first {len(invocations)} call(s) hold {rows:,} instructions "
              f"(--max-ir-insns {args.max_ir_insns:,}); trace fewer calls or raise it")
        print(f"== done: {out}")
        return 0
    # Lift where the handlers are: a wrapper's own body is a handful of
    # instructions, the interpreter behind it is the function worth annotating.
    ir_entry = entry
    if direct and total and max(direct, key=lambda c: c["insns"])["insns"] / total >= 0.5:
        ir_entry = max(direct, key=lambda c: c["insns"])["offset"]
    print(f"== trace IR ({traces[0].name}, first {len(invocations)} call(s); "
          f"lifting {ir_entry:#x})")
    doc = qtrace_ir.annotate(meta_t, invocations, str(image), [ir_entry], args.xdec,
                             str(calls_engine))
    result = vmp_handlers.analyze(doc)
    # Handler bodies and significant callees are separate functions; lift
    # them so their IL is in the document next to their observed effects.
    handlers = sorted({h["entry_pc"] for h in result["handlers"] if h.get("entry_pc")})
    extra = handlers + [c["offset"] for c in callees if c["insns"] >= 16]
    entries = [ir_entry] + [e for e in dict.fromkeys(extra) if e != ir_entry]
    entries = entries[: 1 + args.max_handler_il]
    if len(entries) > 1:
        doc = qtrace_ir.annotate(meta_t, invocations, str(image), entries, args.xdec,
                                 str(calls_engine))
        result = vmp_handlers.analyze(doc)
    qtrace_ir.write_document(doc, str(out / "trace.ir.json"))
    s = doc["stats"]
    fn = doc["function"]
    with_il = (sum(1 for v in doc["pcs"].values() if v.get("il")) if block_trace
               else sum(1 for inv in invocations for i in inv["insns"] if i.get("il")))
    print(f"  trace.ir.json: {s['invocations']} invocation(s), "
          f"{s['executed_instructions']:,} executed insns, {s['unique_pcs']} unique; "
          f"{with_il:,} carry IL ({len(fn['lifted_entries'])} function(s), "
          f"{fn['lifted_instructions']} instructions lifted)")
    with open(out / "handlers.json", "w", encoding="utf-8") as f:
        json.dump(result, f, indent=1)
    code = result.get("observed_code")
    if code:
        print(f"  bytecode observed: {code['length']} bytes at {code['base']:#x}")
    print("  " + vmp_handlers.report(result).replace("\n", "\n  "))
    print(f"== done: {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
