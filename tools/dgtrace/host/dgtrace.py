#!/usr/bin/env python3
"""dgtrace host CLI (v0.1).

Commands:
  doctor   device/root/GMS/module state
  capture  inject libdgtrace.so, trigger a PI request, pull events/blobs
  pull     pull the device session directory

Device layout: /data/data/com.google.android.gms/files/dgtrace/
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
PAYLOAD = os.path.join(HERE, "..", ".build-device", "libdgtrace.so")
INJECTOR = os.path.join(HERE, "..", "..", "..", "app", "src", "main", "cpp",
                        "injector", ".build", "hook-inject")
CHECKER = "gr.nikolasspyr.integritycheck/.MainActivity"
PROC = "com.google.android.gms.unstable"
DEV_DIR = "/data/data/com.google.android.gms/files/dgtrace"
CHECK_TAP = ("540", "1564")  # fallback only
TRACE_CFG_DEFAULT = """target.module = the.apk
target.symbol = ssNative
trace.granularity = insn
trace.regs = changes
trace.mem = none
trace.strings = on
trace.symbols = on
trace.max_insns = 20000000
"""



def adb(serial, *args, timeout=120):
    cmd = ["adb"]
    if serial:
        cmd += ["-s", serial]
    cmd += list(args)
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)


def su(serial, cmd, timeout=120):
    return adb(serial, "shell", f"su -c {shquote(cmd)}", timeout=timeout)


def shquote(s):
    return "'" + s.replace("'", "'\\''") + "'"


def pick_serial(arg):
    if arg:
        return arg
    out = adb(None, "devices").stdout.splitlines()
    for line in out[1:]:
        if "\tdevice" in line:
            return line.split("\t")[0]
    raise SystemExit("no adb device")


def dg_pid(serial):
    v = su(serial, f"pidof {PROC}").stdout.strip()
    return v.split()[-1] if v else ""


def find_base(serial, pid, timeout=30):
    for _ in range(timeout):
        out = su(serial, f"grep -E 'r-xp.*the.apk' /proc/{pid}/maps").stdout.splitlines()
        if out:
            return out[0].split("-")[0]
        time.sleep(1)
    return ""


def ui_tap(serial):
    xml = su(serial, "uiautomator dump /sdcard/dgtrace_ui.xml >/dev/null 2>&1; "
                     "cat /sdcard/dgtrace_ui.xml 2>/dev/null; "
                     "rm -f /sdcard/dgtrace_ui.xml").stdout
    best = None
    for tag in re.findall(r"<node\b[^>]*>", xml):
        if 'clickable="true"' not in tag:
            continue
        tm = re.search(r'text="([^"]*)"', tag)
        dm = re.search(r'content-desc="([^"]*)"', tag)
        bm = re.search(r'bounds="\[(\d+),(\d+)\]\[(\d+),(\d+)\]"', tag)
        label = " ".join(x.group(1) for x in (tm, dm) if x)
        if not bm or not re.search(r"check|integrity|检查|完整性", label, re.I):
            continue
        x = (int(bm.group(1)) + int(bm.group(3))) // 2
        y = (int(bm.group(2)) + int(bm.group(4))) // 2
        score = 2 if label.strip().lower() in ("check", "check integrity", "检查", "检查完整性") else 1
        if best is None or score > best[0]:
            best = (score, x, y, label.strip())
    if best:
        return best[1], best[2], best[3]
    return int(CHECK_TAP[0]), int(CHECK_TAP[1]), "(coordinate fallback)"


def trigger(serial):
    adb(serial, "shell", "input keyevent KEYCODE_WAKEUP")
    adb(serial, "shell", "wm dismiss-keyguard")
    adb(serial, "shell", f"am start -n {CHECKER}")
    time.sleep(2)
    # Wait for the CHECK button to be enabled (a stale request leaves it
    # disabled and the tap goes nowhere).
    for _ in range(10):
        xml = su(serial, "uiautomator dump /sdcard/dg_ui.xml >/dev/null 2>&1; "
                         "cat /sdcard/dg_ui.xml; rm -f /sdcard/dg_ui.xml").stdout
        m = re.search(r'text="CHECK"[^>]*enabled="(true|false)"', xml)
        if m is None:
            m2 = re.search(r'enabled="(true|false)"[^>]*text="CHECK"', xml)
            if m2:
                m = m2
        if m and m.group(1) == "true":
            break
        time.sleep(1)
    x, y, label = ui_tap(serial)
    adb(serial, "shell", "input", "tap", str(x), str(y))
    return label


def push(serial, local, remote):
    adb(serial, "push", local, remote, timeout=300)
    su(serial, f"chmod 644 {remote}")


def pull_dir(serial, dev_dir, out):
    import base64
    names = su(serial, f"ls -1 {dev_dir} 2>/dev/null").stdout.split()
    for name in names:
        dst = os.path.join(out, name)
        cmd = ["adb"] + (["-s", serial] if serial else []) + \
              ["exec-out", f"su -c 'base64 {dev_dir}/{name}'"]
        written = 0
        carry = b""
        with open(dst, "wb") as f, subprocess.Popen(cmd, stdout=subprocess.PIPE,
                                                    stderr=subprocess.DEVNULL) as p:
            while True:
                chunk = p.stdout.read(1 << 20)
                if not chunk:
                    break
                chunk = carry + b"".join(chunk.split())
                cut = len(chunk) - (len(chunk) % 4)
                if cut:
                    f.write(base64.b64decode(chunk[:cut]))
                    written += cut // 4 * 3
                carry = chunk[cut:]
            if carry:
                f.write(base64.b64decode(carry + b"=" * (-len(carry) % 4)))
            p.wait()
        print("   ", name, os.path.getsize(dst))


def cmd_doctor(args):
    s = pick_serial(args.serial)
    print("serial:", s)
    print("root:", su(s, "id").stdout.strip())
    print("gms:", adb(s, "shell", "dumpsys package com.google.android.gms | grep versionName | head -1").stdout.strip())
    pid = dg_pid(s)
    print("unstable pid:", pid or "(not running)")
    if pid:
        print("state:", su(s, f"grep -m1 '^State:' /proc/{pid}/status").stdout.strip())
        print("base:", find_base(s, pid, 5) or "(no the.apk mapping)")
        print("uid:", su(s, f"stat -c %u /proc/{pid}").stdout.strip())
    print("payload:", PAYLOAD, os.path.exists(PAYLOAD))
    print("injector:", INJECTOR, os.path.exists(INJECTOR))


def cmd_capture(args):
    s = pick_serial(args.serial)
    out = os.path.abspath(args.out or f"out/capture-{time.strftime('%Y%m%d-%H%M%S')}")
    os.makedirs(out, exist_ok=True)
    if not os.path.exists(PAYLOAD):
        raise SystemExit(f"missing payload: {PAYLOAD} (run build.sh)")
    if not os.path.exists(INJECTOR):
        raise SystemExit(f"missing injector: {INJECTOR}")

    print("[*] prep")
    su(s, "settings put global cached_apps_freezer disabled")
    pid = dg_pid(s)
    if pid:
        print("[*] kill stale", pid)
        su(s, f"kill -9 {pid}")
        time.sleep(1)

    push(s, INJECTOR, "/data/local/tmp/hook-inject")
    push(s, PAYLOAD, "/data/local/tmp/libdgtrace.so")
    su(s, "chmod 755 /data/local/tmp/hook-inject")
    su(s, f"rm -rf {DEV_DIR}")

    # Spawn the unstable process WITHOUT a request: startService on the
    # exported DroidGuard service creates the process, but the VM package is
    # loaded lazily on the first request. This is the window we need to hook
    # RegisterNatives before DroidGuard's class is defined.
    print("[*] spawn unstable via startService")
    adb(s, "shell", "am startservice -n com.google.android.gms/"
                    "com.google.android.gms.droidguard.DroidGuardService "
                    "-a com.google.android.gms.droidguard.service.INIT")
    pid = ""
    for _ in range(args.spawn_timeout):
        pid = dg_pid(s)
        if pid:
            break
        time.sleep(0.05)
    if not pid:
        raise SystemExit("unstable process did not appear")
    uid = su(s, f"stat -c %u /proc/{pid}").stdout.strip() or "10162"
    print("[*] unstable pid", pid, "uid", uid)
    if args.delay:
        print("[*] settle", args.delay, "s")
        time.sleep(args.delay)

    if args.mode == "trace":
        cfg = TRACE_CFG_DEFAULT
        if args.trace_cfg_file:
            cfg = open(args.trace_cfg_file).read()
        elif args.trace_cfg:
            cfg = args.trace_cfg
        su(s, f"mkdir -p {DEV_DIR}")
        su(s, f"chown {uid}:{uid} {DEV_DIR}")
        # write the config through a here-doc to keep quoting simple
        import base64 as _b64
        b = _b64.b64encode(cfg.encode()).decode()
        su(s, f"echo {b} | base64 -d > {DEV_DIR}/qtrace.cfg")
        su(s, f"chown {uid}:{uid} {DEV_DIR}/qtrace.cfg; chmod 600 {DEV_DIR}/qtrace.cfg")

    arg = f"mode={args.mode} dir={DEV_DIR} only={args.only}"
    if args.no_swap:
        arg += " swap=0"
    print("[*] inject:", arg)
    r = su(s, f"/data/local/tmp/hook-inject -p {pid} -l /data/local/tmp/libdgtrace.so "
              f"-e dgtrace_agent_main -A {shquote(arg)}")
    print(r.stdout.strip() or r.stderr.strip())
    (open(os.path.join(out, "inject.txt"), "w").write(r.stdout + r.stderr))

    # Now trigger the actual PI request; DroidGuard's class is defined here,
    # after our RegisterNatives hook is in place.
    print("[*] trigger request")
    trigger(s)

    print("[*] wait for events")
    deadline = time.time() + args.wait
    last = ""
    next_tap = time.time() + 1
    while time.time() < deadline:
        time.sleep(1)
        if not args.single and time.time() >= next_tap:
            trigger(s)
            next_tap = time.time() + 3
        got = su(s, f"cat {DEV_DIR}/dgtrace.log 2>/dev/null; "
                    f"wc -l < {DEV_DIR}/events.jsonl 2>/dev/null").stdout
        if got != last:
            last = got
            print(got[-500:].rstrip())
        if args.mode == "trace" and args.only in ("init", "both"):
            # The replay-completion marker lives in dgtrace.log ("init replay
            # done"); events.jsonl is not part of `got`.
            done = "init replay done" in got and "ss exit" in got
        else:
            done = "init exit" in got and "ss exit" in got
        if done:
            time.sleep(2)  # let the trace writer flush its tail
            break

    print("[*] pull")
    pull_dir(s, DEV_DIR, out)
    print("[*] done:", out)


def cmd_pull(args):
    s = pick_serial(args.serial)
    out = os.path.abspath(args.out or ".")
    os.makedirs(out, exist_ok=True)
    su(s, f"chmod -R 755 {DEV_DIR} 2>/dev/null")
    adb(s, "pull", DEV_DIR, out, timeout=600)
    print("pulled to", out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--serial", default="")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("doctor")
    c = sub.add_parser("capture")
    c.add_argument("--out", default="")
    c.add_argument("--mode", default="capture")
    c.add_argument("--only", default="both")
    c.add_argument("--wait", type=int, default=60)
    c.add_argument("--spawn-timeout", type=int, default=60)
    c.add_argument("--delay", type=float, default=0)
    c.add_argument("--trace-cfg", default="")
    c.add_argument("--trace-cfg-file", default="")
    c.add_argument("--no-swap", action="store_true")
    c.add_argument("--single", action="store_true",
                   help="trigger once, never retap (for long init replays)")
    p = sub.add_parser("pull")
    p.add_argument("--out", default="")
    args = ap.parse_args()
    {"doctor": cmd_doctor, "capture": cmd_capture, "pull": cmd_pull}[args.cmd](args)


if __name__ == "__main__":
    main()
