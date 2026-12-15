#!/usr/bin/env python3
"""Pack a complete 1 MiB FM-1 flash image (flash.bin) and OTA app image (app_full.bin)
for la32x on Felucca BSP.

Places:
  - app.bin at flash 0x004120 (XIP 0x02000120)
  - la32_flash_hdr_t (64 bytes, magic "L32F") at flash 0x00097000 (XIP 0x02093000)
  - gm_hybrid.bin (timbres, on, level_att), la_wave_t[n_waves], dense unique
    la_qx_state_t loop snapshots + uint16_t index, and all unique QOAX streams
    across three XIP-mapped flash pools (preserving bootloader 0..0x4000,
    cfg/descriptors 0x920DC..0x93000, XDATA0/OTA/AUTO 0xE0000..0xE7000, and
    GLOB/tail 0xFC000..0x100000):
      Pool 0: DATA     0x097040..0x0E0000 (291.9 KiB)
      Pool 1: XDATA1   0x0E7000..0x0FC000 ( 84.0 KiB, avoiding sector 0xF00..0xF07)
      Pool 2: APP tail align4(0x004120 + len(app))..0x0920DC

Usage:
  pack_flash.py APP.bin GM_HYBRID.bin BANK_QX.bin OUT_FLASH.bin [OUT_APP_FULL.bin]
"""
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

FLASH_SIZE = 0x100000          # 1 MiB internal SPI NOR
XIP_BASE   = 0x02000000
XIP_FLASH0 = 0x00004000        # flash offset 0x4000 -> XIP 0x02000000
APP_OFF    = 0x00004120        # XIP 0x02000120
APP_END    = 0x000920DC        # APP_SLOT end (0x4120 + 0x8DFBC)
HDR_OFF    = 0x00097000        # start of Felucca DATA store (XIP 0x02093000)
DATA_END   = 0x000E0000        # end of DATA (OTA staging begins here)
XDATA1_OFF = 0x000E7000        # start of XDATA1 (after AUTO)
XDATA1_END = 0x000FC000        # end of XDATA1 (GLOB begins here)

HDR_MAGIC = 0x4632334C         # "L32F"
HDR_VER   = 1


def flash_to_xip(off):
    assert off >= XIP_FLASH0
    return XIP_BASE + (off - XIP_FLASH0)


def build_qxsnap():
    exe = os.path.join(ROOT, "firmware/fm1/build/qxsnap")
    os.makedirs(os.path.dirname(exe), exist_ok=True)
    src = [
        os.path.join(ROOT, "tools/qxsnap.c"),
        os.path.join(ROOT, "src/platform/common/bankfile.c"),
        os.path.join(ROOT, "src/engine/la_qoax.c"),
        os.path.join(ROOT, "src/engine/la_fixed.c"),
    ]
    if not os.path.exists(exe) or any(os.path.getmtime(s) > os.path.getmtime(exe) for s in src):
        subprocess.check_call([
            "gcc", "-O2",
            "-I" + os.path.join(ROOT, "src/engine"),
            "-I" + os.path.join(ROOT, "src/platform/common"),
            "-I" + os.path.join(ROOT, "tables"),
            *src, "-o", exe, "-lm",
        ])
    return exe


def load_bank_qx(path):
    b = open(path, "rb").read()
    magic, ver, nw, po, npcm, co, cn = struct.unpack_from("<8sIIIIII", b)
    assert magic == b"LA32BANK" and ver == 2, f"expected v2 QOAX bank: {path}"
    waves = []
    for i in range(nw):
        waves.append(struct.unpack_from("<IIIIiiB7x", b, 32 + 32 * i))
    code = b[co:co + cn]
    return nw, waves, code


def load_hybrid(path):
    b = open(path, "rb").read()
    rec = 3 + 246
    assert len(b) % rec == 0
    k = len(b) // rec
    on  = bytes(b[rec * i] for i in range(k))
    att = b"".join(b[rec * i + 1:rec * i + 3] for i in range(k))
    t   = b"".join(b[rec * i + 3:rec * (i + 1)] for i in range(k))
    return k, t, on, att


class Pool:
    def __init__(self, name, lo, hi, avoid_at=False):
        self.name = name
        self.lo = lo
        self.cur = lo
        self.hi = hi
        self.avoid_at = avoid_at

    def alloc(self, data, align=4, slack=0):
        """Allocate len(data) (+ slack trailing zeros, e.g. QOAX reader lookahead)."""
        need = len(data) + slack
        p = (self.cur + align - 1) & ~(align - 1)
        if p + need > self.hi:
            return None
        # For XDATA1, ensure bytes 0xF06..0xF07 of each 4 KiB sector never hold "AT"
        if self.avoid_at:
            end = p + need
            sec = p & ~0xFFF
            while sec < end:
                at_pos = sec + 0xF06
                if p <= at_pos and at_pos + 2 <= p + len(data):
                    rel = at_pos - p
                    if data[rel:rel + 2] == b"AT":
                        # Bump past this sector's 0xF08 guard window
                        p = (sec + 0xF08 + align - 1) & ~(align - 1)
                        if p + need > self.hi:
                            return None
                        end = p + need
                sec += 0x1000
        self.cur = p + need
        return p

    @property
    def used(self):
        return self.cur - self.lo

    @property
    def free(self):
        return self.hi - self.cur


def alloc_any(pools, data, align=4, slack=0):
    for pool in pools:
        off = pool.alloc(data, align=align, slack=slack)
        if off is not None:
            return off, pool
    raise RuntimeError(f"out of FM-1 flash space placing {len(data)} bytes")


def main():
    if len(sys.argv) < 5:
        print(__doc__, file=sys.stderr)
        return 2
    app_path, hyb_path, bank_path, out_flash = sys.argv[1:5]
    out_app_full = sys.argv[5] if len(sys.argv) > 5 else None

    app = open(app_path, "rb").read()
    assert APP_OFF + len(app) <= APP_END, f"app.bin ({len(app)} B) exceeds APP_SLOT ({APP_END - APP_OFF} B)"

    hyb_n, hyb_t, hyb_on, hyb_att = load_hybrid(hyb_path)
    nw, waves, code = load_bank_qx(bank_path)

    # Compute exact pi32v2 116-byte loop snapshots via qxsnap (code base 0; patched per stream below)
    qxsnap = build_qxsnap()
    tmp_snap = out_flash + ".snaps.tmp"
    subprocess.check_call([qxsnap, bank_path, "0", tmp_snap])
    raw_snaps = open(tmp_snap, "rb").read()
    os.remove(tmp_snap)
    assert len(raw_snaps) == nw * 116

    # Compute exact byte length of each unique QOAX stream in bank_qx.bin
    uniq_offs = sorted({w[0] for w in waves if w[1] > 0 and w[6] == 4})
    stream_len = {}
    for idx, off in enumerate(uniq_offs):
        nxt = uniq_offs[idx + 1] if idx + 1 < len(uniq_offs) else len(code)
        stream_len[off] = nxt - off

    flash = bytearray(b"\xFF" * FLASH_SIZE)
    flash[APP_OFF:APP_OFF + len(app)] = app

    app_tail_lo = (APP_OFF + len(app) + 15) & ~15
    pools = [
        Pool("DATA",     HDR_OFF + 64, DATA_END,   avoid_at=False),
        Pool("XDATA1",   XDATA1_OFF,   XDATA1_END, avoid_at=True),
        Pool("APP_TAIL", app_tail_lo,  APP_END,    avoid_at=False),
    ]

    # 1. Place gm_hybrid arrays
    hyb_t_off, _   = alloc_any(pools, hyb_t,   align=4)
    hyb_on_off, _  = alloc_any(pools, hyb_on,  align=4)
    hyb_att_off, _ = alloc_any(pools, hyb_att, align=4)
    flash[hyb_t_off:hyb_t_off + len(hyb_t)]       = hyb_t
    flash[hyb_on_off:hyb_on_off + len(hyb_on)]    = hyb_on
    flash[hyb_att_off:hyb_att_off + len(hyb_att)] = hyb_att

    # 2. Place all unique QOAX streams (largest first for tight bin-packing; +8B slack for bit reader lookahead)
    stream_new_xip = {}
    for off in sorted(uniq_offs, key=lambda o: -stream_len[o]):
        chunk = code[off:off + stream_len[off]]
        dst, _ = alloc_any(pools, chunk, align=4, slack=8)
        flash[dst:dst + len(chunk)] = chunk
        flash[dst + len(chunk):dst + len(chunk) + 8] = b"\x00" * 8
        stream_new_xip[off] = flash_to_xip(dst)

    # 3. Build relocated la_wave_t[nw] (28 B each) and dense unique la_qx_state_t[] + uint16_t idx[nw]
    wave_tbl = bytearray()
    snap_map = {}      # (orig_off, ln, ls, ll) -> dense snap idx
    snap_tbl = bytearray()
    snap_idx = []
    for i, (off, ln, ls, ll, root, gain, codec) in enumerate(waves):
        if ln > 0 and codec == 4:
            new_off = stream_new_xip[off] - XIP_BASE
        else:
            new_off = 0
        wave_tbl += struct.pack("<IIIIiiB3x", new_off, ln, ls, ll, root, gain, codec)
        if ln > 0 and codec == 4 and ll > 0:
            key = (off, ln, ls, ll)
            if key not in snap_map:
                snap_map[key] = len(snap_map)
                s = bytearray(raw_snaps[i * 116:(i + 1) * 116])
                # Patch s.code pointer (first 4 bytes) to exact relocated stream XIP address
                struct.pack_into("<I", s, 0, stream_new_xip[off])
                snap_tbl += s
            snap_idx.append(snap_map[key])
        else:
            snap_idx.append(0xFFFF)

    snap_idx_bytes = struct.pack(f"<{nw}H", *snap_idx)
    waves_off, _    = alloc_any(pools, wave_tbl,       align=4)
    snap_off, _     = alloc_any(pools, snap_tbl,       align=4)
    snap_idx_off, _ = alloc_any(pools, snap_idx_bytes, align=4)
    flash[waves_off:waves_off + len(wave_tbl)]          = wave_tbl
    flash[snap_off:snap_off + len(snap_tbl)]            = snap_tbl
    flash[snap_idx_off:snap_idx_off + len(snap_idx_bytes)] = snap_idx_bytes

    # 4. Write la32_flash_hdr_t at HDR_OFF (0x097000 -> XIP 0x02093000)
    hdr = struct.pack(
        "<12I16x",
        HDR_MAGIC, HDR_VER,
        hyb_n, flash_to_xip(hyb_t_off), flash_to_xip(hyb_on_off), flash_to_xip(hyb_att_off),
        nw, flash_to_xip(waves_off), XIP_BASE,
        flash_to_xip(snap_off), flash_to_xip(snap_idx_off), len(snap_map),
    )
    assert len(hdr) == 64
    flash[HDR_OFF:HDR_OFF + 64] = hdr

    open(out_flash, "wb").write(flash)
    if out_app_full:
        app_tail_end = pools[2].cur
        open(out_app_full, "wb").write(flash[APP_OFF:app_tail_end])

    print(f"pack_flash: {out_flash} (1024 KiB) | app.bin {len(app)/1024:.1f} KiB | "
          f"{len(uniq_offs)} streams, {len(snap_map)} unique loop snaps")
    for p in pools:
        print(f"  {p.name:8s} [0x{p.lo:06X}..0x{p.hi:06X}]: used {p.used/1024:6.1f} KiB, free {p.free/1024:6.1f} KiB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
