#!/usr/bin/env python3
"""The FM-1's 64-bit multiply hazard: inline 32x32->64
multiplies among 16-bit loads now and then leave a register one bit off on the device (the emulator
does not model it). Lists the functions of an ELF with a 64-bit multiply (rH_rL = / += / -= rA * rB)
within WINDOW instructions of a 16-bit load (rN = h[...]), with their share of a profile's cycles
(the runner's --pcs output) when given, and the 64-bit library calls (__muldi3, __divdi3, ...).

Usage: mulscan.py ELF [--pcs PCS] [--window 4] [--all]
"""
import argparse
import bisect
import collections
import os
import re
import subprocess
import sys

TC = os.environ.get("JIELI_TOOLCHAIN", os.path.expanduser("~/.jieli/toolchain"))
OBJDUMP = os.path.join(TC, "common/bin/objdump")
MUL64 = re.compile(r"\br\d+_r\d+ [-+]?= r\d+ \* r\d+")
LOADH = re.compile(r"\br\d+ = h\[")
CALL = re.compile(r"call .*<(__\w+di3)")
DIV64 = re.compile(r"^__u?(div|mod)di3$")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("elf")
    ap.add_argument("--pcs")
    ap.add_argument("--window", type=int, default=4)
    ap.add_argument("--all", action="store_true", help="also functions with 64-bit multiplies but no nearby load")
    ap.add_argument("--check", action="store_true", help="exit non-zero on any mul64-near-h[] hazard or 64-bit div/mod libcall")
    a = ap.parse_args()
    fns = collections.OrderedDict()                     # name -> [(addr, text)]
    fn = None
    for l in subprocess.run([OBJDUMP, "-d", a.elf], capture_output=True, text=True).stdout.splitlines():
        m = re.match(r"^([A-Za-z_.$][\w.$]*):$", l)
        if m:
            fn = m.group(1)
            fns.setdefault(fn, [])
            continue
        m = re.match(r"^\s+([0-9a-f]+):\s+(?:[0-9a-f]{2} )+\s*\t+\s*(.*)$", l)
        if m and fn:
            fns[fn].append((int(m.group(1), 16), m.group(2)))
    share = collections.Counter()
    tot = 0
    if a.pcs:
        starts = sorted((ins[0][0], name) for name, ins in fns.items() if ins)
        keys = [s[0] for s in starts]
        for l in open(a.pcs):
            pc, c = l.split()
            pc, c = int(pc, 16), int(c)
            i = bisect.bisect_right(keys, pc) - 1
            if i >= 0:
                share[starts[i][1]] += c
            tot += c
    rows = []
    div64_calls = collections.Counter()
    for name, ins in fns.items():
        mul = [i for i, (_, t) in enumerate(ins) if MUL64.search(t)]
        calls = collections.Counter(m.group(1) for _, t in ins for m in [CALL.search(t)] if m)
        for c, n in calls.items():
            if DIV64.match(c):
                div64_calls[c] += n
        if not mul:
            if calls and (a.all or a.check):
                rows.append((name, 0, 0, None, calls))
            continue
        ld = [i for i, (_, t) in enumerate(ins) if LOADH.search(t)]
        near, best = 0, None
        for i in mul:
            d = min((abs(j - i) for j in ld), default=None)
            if d is not None and d <= a.window:
                near += 1
            if d is not None and (best is None or d < best):
                best = d
        if near or a.all or (a.check and any(DIV64.match(c) for c in calls)):
            rows.append((name, len(mul), near, best, calls))
    rows.sort(key=lambda r: (-share[r[0]], -r[2], r[0]))
    print("%-34s %6s %6s %5s %7s  %s" % ("function", "mul64", "near", "dist", "cycles%", "64-bit calls"))
    for name, n, near, best, calls in rows:
        sh = "%6.2f" % (100.0 * share[name] / tot) if tot else "     -"
        print("%-34s %6d %6d %5s %7s  %s" % (name, n, near, "-" if best is None else best, sh,
                                             " ".join("%s x%d" % kv for kv in sorted(calls.items()))))
    exposed = sum(share[r[0]] for r in rows if r[2])
    n_near = sum(1 for r in rows if r[2])
    print("%d functions with a 64-bit multiply within %d instructions of a 16-bit load%s"
          % (n_near, a.window,
             "; %.1f %% of the profile's cycles in them" % (100.0 * exposed / tot) if tot else ""))
    if div64_calls:
        print("64-bit divide/mod libcalls: %s" % " ".join("%s x%d" % kv for kv in sorted(div64_calls.items())))
    else:
        print("0 64-bit divide/mod libcalls")
    if a.check and (n_near or div64_calls):
        sys.exit(1)


if __name__ == "__main__":
    main()
