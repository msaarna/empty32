#!/usr/bin/env python3
"""Static FM-1 (pi32v2 / Felucca BSP) memory map & linker report for la32x.

Builds an engine-only pi32v2 ELF with the JieLi clang 4.0.1 toolchain (or
inspects an existing --elf / --map) with separate .text / .rodata / .data / .bss
sections, reports per-object and per-symbol flash & RAM footprints, combines
them with the fitted QOAX device bank (assets/bank/bank_qx.bin) and GM hybrid
table (gm_hybrid.bin), and checks total usage against the real FM-1 / Felucca
flash and SRAM layout:

  SRAM (512 KiB, 0x01C00000..0x01C80000):
    RAMTEXT      0x01C00000..0x01C06000   24.0 KiB  (.ram_text + .c1_text)
    (debug gap)  0x01C06000..0x01C08000    8.0 KiB
    RAM + POOL   0x01C08000..0x01C74000  432.0 KiB  (.data + .bss + .pool)
    STACKS       0x01C74000..0x01C7C000   32.0 KiB  (Core 0 user/sup + guards)
    NOINIT       0x01C7C000..0x01C7FD50   15.3 KiB  (crash/bar across reset)
    (boot/vec)   0x01C7FD50..0x01C80000    0.7 KiB  (boot_info, CPU1 entry, vec)

  Flash (1 MiB internal SPI NOR, XIP at 0x02000000):
    Head/SPL     0x000000..0x004000       16.0 KiB  (untouched)
    APP_SLOT     0x004120..0x0920DC      567.9 KiB  (OTA .fwsc XIP slot)
    XDATA0+DATA  0x093000..0x0E0000      308.0 KiB  (contiguous data store)
    OTA/AUTO     0x0E0000..0x0E7000       28.0 KiB  (OTA staging + autosave)
    XDATA1       0x0E7000..0x0FC000       84.0 KiB  (stock patch area)
    GLOB/tail    0x0FC000..0x100000       16.0 KiB  (settings + reserved)
    Usable flash (APP_SLOT + XDATA0/DATA + XDATA1): 959.9 KiB (982,972 B)

Usage:
  python3 tools/fm1_memmap.py [--check] [--nopgo] [--qx 1|0]
                              [--bank PATH] [--hybrid PATH] [--elf ELF --map MAP]
"""
import argparse
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Felucca BSP exact region limits (fm1_flash.h / app.ld)
SRAM_RAM_POOL = 432 * 1024           # 0x01C08000..0x01C74000 (72 KiB RAM + 360 KiB POOL)
SRAM_RAMTEXT  = 24 * 1024            # 0x01C00000..0x01C06000
FLASH_APP     = 0x8DFBC              # 581,564 B (567.9 KiB)
FLASH_DATA    = (0xE0000 - 0x93000)  # 315,392 B (308.0 KiB, XDATA0 + DATA contiguous)
FLASH_XDATA1  = (0xFC000 - 0xE7000)  #  86,016 B ( 84.0 KiB)
FLASH_USABLE  = FLASH_APP + FLASH_DATA + FLASH_XDATA1  # 982,972 B (959.9 KiB)

# Default CI gate ceilings (leave comfortable room for M9 firmware BSP + USB + TFT UI)
DEFAULT_MAX_ENGINE_RAM   = 384 * 1024   # >= 48 KiB free SRAM for M9 firmware
DEFAULT_MAX_TOTAL_FLASH  = 880 * 1024   # >= 80 KiB free flash for M9 firmware

FORBIDDEN_SYMS = (
    "malloc", "calloc", "realloc", "free",
    "__divdi3", "__udivdi3", "__moddi3", "__umoddi3", "__divmoddi4", "__udivmoddi4",
    "__addsf3", "__subsf3", "__mulsf3", "__divsf3",
    "__adddf3", "__subdf3", "__muldf3", "__divdf3",
    "__floatsisf", "__floatsidf", "__fixsfsi", "__fixdfsi",
)

ENGINE_STUB_C = r"""
#include <stdint.h>
#include "la.h"

static int16_t g_stub_pcm[2 * LA_BLOCK];
static int stub_dispatch(la_worker_fn fn, uint32_t arg, void *ctx) { (void)ctx; fn(arg); return 1; }
static int stub_wait(void *ctx) { (void)ctx; return 0; }

void _start(void)
{
    static const uint8_t msg[3] = { 0x90, 60, 100 };
    la_out_stats_t st;
    uint32_t shed = 0, stolen = 0;

    la_init();
    la_set_mode(LA_MODE_GM);
    la_set_bank((const la_bank_t *)0);
    la_set_gm_hybrid_n((const uint8_t *)0, (const uint8_t *)0, (const int16_t *)0, 0);
    la_set_worker(stub_dispatch, stub_wait, (void *)0);
    la_set_analog_output(1);
    la_midi_byte(0x90);
    la_midi_event(msg, 3);
    la_out_set_latency(LA_LATENCY_LOW);
    la_out_set_target_ms(32);
    la_out_prefill();
    if (la_out_need_block()) la_out_pump(1);
    la_out_read(g_stub_pcm, LA_BLOCK);
    (void)la_out_ui_throttle();
    la_out_stats(&st);
    la_out_stats_reset();
    (void)la_display_text();
    (void)la_active_partials();
    (void)la_active_voices();
    (void)la_qx_readers();
    la_gm_budget_stats(&shed, &stolen);
    la_render(g_stub_pcm, LA_BLOCK);
}
"""

MEMMAP_LD = """
MEMORY
{
    XIP (rx)  : ORIGIN = 0x02000120, LENGTH = 0x000FFEE0
    RAM (rwx) : ORIGIN = 0x01C08000, LENGTH = 0x0006C000
}
SECTIONS
{
    .text   : { *(.text.hot*) *(.text*) . = ALIGN(4); } > XIP
    .rodata : { *(.rodata*) . = ALIGN(4); } > XIP
    .data   : { . = ALIGN(4); _data_start = .; *(.data*) *(.sdata*) . = ALIGN(4); _data_end = .; } > RAM AT > XIP
    _data_load = LOADADDR(.data);
    .bss (NOLOAD) : { _bss_start = .; *(.bss*) *(.sbss*) *(COMMON) . = ALIGN(4); _bss_end = .; } > RAM
    /DISCARD/ : { *(.comment) *(.note*) }
}
"""


def build_engine_elf(tc, qx, nopgo, workdir):
    cc = os.path.join(tc, "pi32v2/bin/clang")
    ld = os.path.join(tc, "pi32v2/bin/ld")
    inc = os.path.join(tc, "pi32v2/include")
    cflags = [
        "-target", "pi32v2", "-std=c99", "-O2",
        "-ffunction-sections", "-fdata-sections", "-fno-builtin",
        "-Wall", "-Wextra",
        "-isystem", inc,
        f"-DLA_QX_PLAYBACK={qx}",
        "-I" + os.path.join(ROOT, "src/engine"),
        "-I" + os.path.join(ROOT, "src/mt32"),
        "-I" + os.path.join(ROOT, "src/gs"),
        "-I" + os.path.join(ROOT, "tables"),
    ]
    prof = os.path.join(ROOT, "firmware/fm1/engine.profdata")
    if not nopgo and os.path.isfile(prof):
        cflags += [f"-fprofile-instr-use={prof}", "-Wno-profile-instr-out-of-date", "-Wno-profile-instr-unprofiled"]

    stub_c = os.path.join(workdir, "engine_stub.c")
    ld_file = os.path.join(workdir, "memmap.ld")
    open(stub_c, "w").write(ENGINE_STUB_C)
    open(ld_file, "w").write(MEMMAP_LD)

    srcs = [stub_c]
    for pat in ("src/engine/*.c", "src/mt32/*.c", "src/gs/*.c"):
        srcs.extend(sorted(glob.glob(os.path.join(ROOT, pat))))

    objs = []
    for src in srcs:
        obj = os.path.join(workdir, os.path.basename(src)[:-2] + ".o")
        subprocess.run([cc] + cflags + ["-c", src, "-o", obj], check=True)
        objs.append(obj)

    elf = os.path.join(workdir, "engine.elf")
    mapfile = os.path.join(workdir, "engine.map")
    subprocess.run([
        ld, "-T", ld_file, "-e", "_start", "--gc-sections",
        "-Map", mapfile,
        *objs,
        os.path.join(tc, "pi32v2/lib/libc.a"),
        os.path.join(tc, "pi32v2/lib/libcompiler-rt.a"),
        "-o", elf,
    ], check=True)
    return elf, mapfile


def parse_map(mapfile):
    """Parse GNU ld map file into per-object section totals and output section sizes."""
    sec_totals = {}     # output_sec -> total bytes
    by_obj = {}         # obj basename -> {text, rodata, data, bss}
    cur_out = None
    cur_in = None
    # Match output section line: ".text 0x02000120 0xf123 [load address 0x...]"
    re_out = re.compile(r"^(\.\S+)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)(?:\s|$)")
    # Match input section line (single or wrapped):
    #   " .text.la_render" followed by "                0x... 0x... /path/foo.o"
    #   or " .bss.g_out     0x... 0x... /path/foo.o"
    re_in_full = re.compile(r"^\s+(\S+)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(\S.*)$")
    re_in_name = re.compile(r"^\s+(\.\S+|COMMON)\s*$")
    re_in_cont = re.compile(r"^\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(\S.*)$")

    def bucket(out_sec):
        if out_sec in (".text", ".ram_text", ".c1_text"):
            return "text"
        if out_sec == ".rodata":
            return "rodata"
        if out_sec == ".data":
            return "data"
        if out_sec in (".bss", ".pool"):
            return "bss"
        return None

    for line in open(mapfile):
        m = re_out.match(line)
        if m:
            cur_out = m.group(1)
            sec_totals[cur_out] = int(m.group(3), 16)
            cur_in = None
            continue
        if cur_out not in (".text", ".rodata", ".data", ".bss", ".pool", ".ram_text"):
            continue
        b = bucket(cur_out)
        if not b:
            continue
        m = re_in_full.match(line)
        if m:
            name, sz, src = m.group(1), int(m.group(3), 16), m.group(4).strip()
            if name != "*fill*" and sz > 0:
                obj = os.path.basename(src)
                by_obj.setdefault(obj, {"text": 0, "rodata": 0, "data": 0, "bss": 0})[b] += sz
            cur_in = None
            continue
        m = re_in_name.match(line)
        if m:
            cur_in = m.group(1)
            continue
        if cur_in:
            m = re_in_cont.match(line)
            if m:
                sz, src = int(m.group(2), 16), m.group(3).strip()
                if sz > 0:
                    obj = os.path.basename(src)
                    by_obj.setdefault(obj, {"text": 0, "rodata": 0, "data": 0, "bss": 0})[b] += sz
                cur_in = None
    return sec_totals, by_obj


def parse_nm(tc, elf):
    nm = os.path.join(tc, "pi32v2/bin/nm")
    out = subprocess.check_output([nm, "-S", "-n", elf]).decode()
    syms = []
    all_names = set()
    for line in out.splitlines():
        f = line.split()
        if len(f) == 4:
            syms.append((int(f[0], 16), int(f[1], 16), f[2], f[3]))
            all_names.add(f[3])
        elif len(f) == 3:
            all_names.add(f[2])
        elif len(f) == 2:
            all_names.add(f[1])
    return syms, all_names


def inspect_bank_qx(path):
    b = open(path, "rb").read()
    magic = b[:8]
    if magic != b"LA32BANK":
        raise ValueError(f"{path}: bad magic")
    ver, nw, po, npcm = struct.unpack_from("<IIII", b, 8)
    co, cn = struct.unpack_from("<II", b, 24) if ver == 2 else (0, 0)
    hlen = 32 if ver == 2 else 24
    loops = []
    non_empty = 0
    for i in range(nw):
        off, ln, ls, ll, rp, g, c = struct.unpack_from("<IIIIiiB", b, hlen + 32 * i)
        if ln > 0:
            non_empty += 1
            if ll > 0:
                loops.append((off, ln, ls, ll))
    uniq_loops = len(set(loops))
    return {
        "file_bytes": len(b),
        "n_waves": nw,
        "non_empty": non_empty,
        "loops": len(loops),
        "uniq_loops": uniq_loops,
        "wave_tbl_bytes": nw * 28,           # device la_wave_t = 28 B
        "code_bytes": cn,
        "dense_snap_bytes": uniq_loops * 116 + nw * 2,   # dense unique la_qx_state_t + u16 index
        "sparse_snap_bytes": nw * 116,
    }


def main():
    ap = argparse.ArgumentParser(description="FM-1 static memory map and linker budget report")
    ap.add_argument("--check", action="store_true", help="exit non-zero if budgets or forbidden-symbol checks fail")
    ap.add_argument("--nopgo", action="store_true", help="build without PGO profile")
    ap.add_argument("--qx", type=int, default=1, choices=(0, 1), help="LA_QX_PLAYBACK (default 1)")
    ap.add_argument("--bank", default=os.path.join(ROOT, "assets/bank/bank_qx.bin"))
    ap.add_argument("--hybrid", default=os.path.join(ROOT, "assets/bank/gm_hybrid.bin"))
    ap.add_argument("--elf", help="inspect existing ELF instead of building engine-only ELF")
    ap.add_argument("--map", help="linker map matching --elf")
    ap.add_argument("--max-ram-kib", type=float, default=DEFAULT_MAX_ENGINE_RAM / 1024)
    ap.add_argument("--max-flash-kib", type=float, default=DEFAULT_MAX_TOTAL_FLASH / 1024)
    args = ap.parse_args()

    tc = os.environ.get("JIELI_TOOLCHAIN", os.path.expanduser("~/.jieli/toolchain"))
    workdir = None
    try:
        if args.elf:
            elf, mapfile = args.elf, args.map
            if not mapfile:
                ap.error("--map is required with --elf")
        else:
            if not os.path.isfile(os.path.join(tc, "pi32v2/bin/clang")):
                print(f"SKIP: JieLi pi32v2 toolchain not found at {tc}", file=sys.stderr)
                return 77
            workdir = tempfile.mkdtemp(prefix="la32x_memmap_")
            elf, mapfile = build_engine_elf(tc, args.qx, args.nopgo, workdir)

        sec_totals, by_obj = parse_map(mapfile)
        syms, all_names = parse_nm(tc, elf)

        # Exclude our tiny engine_stub.o from engine totals when building standalone
        stub_row = by_obj.pop("engine_stub.o", {"text": 0, "rodata": 0, "data": 0, "bss": 0})
        text_b   = max(0, sec_totals.get(".text", 0) - stub_row["text"])
        rodata_b = max(0, sec_totals.get(".rodata", 0) - stub_row["rodata"])
        data_b   = max(0, sec_totals.get(".data", 0) - stub_row["data"])
        bss_b    = max(0, sec_totals.get(".bss", 0) + sec_totals.get(".pool", 0) - stub_row["bss"])
        eng_flash = text_b + rodata_b + data_b
        eng_ram   = data_b + bss_b

        hyb_b = os.path.getsize(args.hybrid) if os.path.isfile(args.hybrid) else 0
        bank = inspect_bank_qx(args.bank) if os.path.isfile(args.bank) else None
        bank_flash = (bank["wave_tbl_bytes"] + bank["code_bytes"] + bank["dense_snap_bytes"]) if bank else 0
        total_flash = eng_flash + hyb_b + bank_flash

        print("=== 1. Engine per-object breakdown (pi32v2, LA_QX_PLAYBACK=%d) ===" % args.qx)
        print(f"{'object':24s} {'text':>8s} {'rodata':>8s} {'data':>6s} {'bss':>8s} | {'flash':>8s} {'RAM':>8s}")
        print("-" * 78)
        for obj, s in sorted(by_obj.items(), key=lambda kv: -(kv[1]["text"] + kv[1]["rodata"] + kv[1]["bss"])):
            fl = s["text"] + s["rodata"] + s["data"]
            rm = s["data"] + s["bss"]
            print(f"{obj:24s} {s['text']:8d} {s['rodata']:8d} {s['data']:6d} {s['bss']:8d} | {fl:8d} {rm:8d}")
        print("-" * 78)
        print(f"{'ENGINE TOTAL':24s} {text_b:8d} {rodata_b:8d} {data_b:6d} {bss_b:8d} | {eng_flash:8d} {eng_ram:8d}")
        print(f"{'(KiB)':24s} {text_b/1024:8.1f} {rodata_b/1024:8.1f} {data_b/1024:6.1f} {bss_b/1024:8.1f} | {eng_flash/1024:8.1f} {eng_ram/1024:8.1f}")

        print("\n=== 2. Static RAM buffers (>= 1 KiB) ===")
        for addr, sz, ty, sym in sorted(syms, key=lambda x: -x[1]):
            if ty in ("b", "B", "d", "D") and sz >= 1024 and sym != "g_stub_pcm":
                print(f"  {sz:8d} B ({sz/1024:5.1f} KiB)  {sym}")

        print("\n=== 3. Largest Flash code/tables (>= 4 KiB) ===")
        for addr, sz, ty, sym in sorted(syms, key=lambda x: -x[1]):
            if ty in ("t", "T", "r", "R") and sz >= 4096:
                kind = "rodata" if ty in ("r", "R") else "text  "
                print(f"  {sz:8d} B ({sz/1024:5.1f} KiB)  [{kind}]  {sym}")

        print("\n=== 4. FM-1 / Felucca BSP Static Budget Summary ===")
        ram_free = SRAM_RAM_POOL - eng_ram
        print(f"  SRAM (RAM+POOL = {SRAM_RAM_POOL/1024:.1f} KiB; plus separate 24 KiB RAMTEXT, 32 KiB stacks, 15.3 KiB NOINIT):")
        print(f"    Engine (.data + .bss)        : {eng_ram:8d} B ({eng_ram/1024:6.1f} KiB, {100.0*eng_ram/SRAM_RAM_POOL:5.1f}%)")
        print(f"    Free SRAM for M9 firmware    : {ram_free:8d} B ({ram_free/1024:6.1f} KiB)")

        flash_free = FLASH_USABLE - total_flash
        app_headroom = FLASH_APP - (eng_flash + hyb_b)
        print(f"\n  Flash (usable = {FLASH_USABLE/1024:.1f} KiB: APP_SLOT {FLASH_APP/1024:.1f} + DATA {FLASH_DATA/1024:.1f} + XDATA1 {FLASH_XDATA1/1024:.1f} KiB):")
        print(f"    Engine (.text+.rodata+.data) : {eng_flash:8d} B ({eng_flash/1024:6.1f} KiB)")
        if hyb_b:
            print(f"    GM hybrid table              : {hyb_b:8d} B ({hyb_b/1024:6.1f} KiB)")
        if bank:
            print(f"    QOAX bank (streams+tbl+snap) : {bank_flash:8d} B ({bank_flash/1024:6.1f} KiB)"
                  f"  [{bank['code_bytes']/1024:.1f} code + {bank['wave_tbl_bytes']/1024:.1f} tbl + {bank['dense_snap_bytes']/1024:.1f} dense snap ({bank['uniq_loops']} uniq loops)]")
        print(f"    TOTAL engine + assets        : {total_flash:8d} B ({total_flash/1024:6.1f} KiB, {100.0*total_flash/FLASH_USABLE:5.1f}%)")
        print(f"    Free flash for M9 firmware   : {flash_free:8d} B ({flash_free/1024:6.1f} KiB)")
        print(f"    APP_SLOT remaining after eng+hyb: {app_headroom:8d} B ({app_headroom/1024:6.1f} KiB) -> split bank across APP_SLOT tail + DATA + XDATA1")

        # Optional future headroom callouts
        gm_t = next((sz for _, sz, _, s in syms if s == "la_gm_timbres"), 0)
        mant = next((sz for _, sz, _, s in syms if s == "g_mant"), 0)
        if gm_t or mant:
            print(f"\n  Optional reclamation if M9 needs extra room:")
            if gm_t:
                print(f"    Drop unused ADR-0005 la_gm_timbres : +{gm_t/1024:.1f} KiB flash")
            if mant:
                print(f"    Move g_mant table to const .rodata : +{mant/1024:.1f} KiB RAM (-{mant/1024:.1f} KiB flash)")

        bad_syms = [s for s in FORBIDDEN_SYMS if s in all_names]
        print(f"\n  Forbidden symbols (heap / float / 64-bit div): {len(bad_syms)}" +
              (f" ({', '.join(bad_syms)})" if bad_syms else " (clean)"))

        if args.check:
            errs = []
            if bad_syms:
                errs.append(f"forbidden symbols linked: {', '.join(bad_syms)}")
            if eng_ram > args.max_ram_kib * 1024:
                errs.append(f"engine RAM {eng_ram/1024:.1f} KiB > limit {args.max_ram_kib:.1f} KiB")
            if total_flash > args.max_flash_kib * 1024:
                errs.append(f"total flash {total_flash/1024:.1f} KiB > limit {args.max_flash_kib:.1f} KiB")
            if app_headroom < 64 * 1024:
                errs.append(f"APP_SLOT headroom {app_headroom/1024:.1f} KiB < 64 KiB")
            if errs:
                for e in errs:
                    print("FAIL:", e, file=sys.stderr)
                return 1
            print("PASS: all FM-1 static memory map checks passed")
        return 0
    finally:
        if workdir:
            shutil.rmtree(workdir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
