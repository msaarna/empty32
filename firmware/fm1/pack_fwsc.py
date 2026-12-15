#!/usr/bin/env python3
"""Build an installable EMPTY-32 M-UPGRADE .fwsc package for the M-VAVE FM-1.

Packs a 4-entry UFW container inside the standard FM-1 .fwsc framing:
  - type   0 (flash.bin)     : standard 0x93000-byte FM-1 flash image (SDK SPL head
                               + SFC-encrypted app.bin / APP_TAIL / cfg_tool / eq)
  - type 100 (ota.bin)       : EMPTY-32 RAM update loader (0x01C0A800, LZ4-wrapped)
  - type 200 (la32_data.bin) : plain DATA pool   [0x097000, 0x0E0000) (292 KiB)
  - type 201 (la32_xd1.bin)  : plain XDATA1 pool [0x0E7000, 0x0FC000) ( 84 KiB)

Requires AC79_SDK (or --sdk) pointing to JieLi AC79NN_SDK_V1.2.1_2023-12-13
(Apache-2.0) for uboot.boot, cfg_tool.bin, and cfg/eq_cfg_hw.bin.
"""
import argparse
import hashlib
import os
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BSP_TOOLS = ROOT / "third_party" / "felucca-bsp" / "tools"
sys.path.insert(0, str(BSP_TOOLS))
import fm1pkg  # noqa: E402

LOADER_LOAD = 0x01C0A800
LOADER_NAME = b"usb_hid_ota.bin"
LOADER_MARK = b"FELUCCA-LOADER-1"

DATA_LO, DATA_HI = 0x097000, 0x0E0000
XD1_LO,  XD1_HI  = 0x0E7000, 0x0FC000

SDK_SHA256 = {
    "uboot.boot":        "4e3b4c220dc96641cb5a723f41e68ce41d5261ae9434bb33fbd7f2c59976ded4",
    "cfg_tool.bin":      "276579954f076886a6a7694f65dc71c034a63a2c204b76749065c0ac7b010d1b",
    "cfg/eq_cfg_hw.bin": "41167491bffed4651750719c973d2758adeb9021a5670d02d6a53c85ed80ea7d",
}


def lz4_len(n: int) -> bytes:
    out = bytearray()
    while n >= 255:
        out.append(255)
        n -= 255
    out.append(n)
    return bytes(out)


def lz4_compress_block(src: bytes) -> bytes:
    """Standard LZ4 raw block compressor (spec: min match 4, last 5 bytes literal)."""
    n, out, ht = len(src), bytearray(), {}
    anchor, i = 0, 0
    limit = n - 12
    while i < limit:
        key = src[i:i + 4]
        cand = ht.get(key)
        ht[key] = i
        if cand is None or i - cand > 65535:
            i += 1
            continue
        mlen = 4
        while i + mlen < n - 5 and src[cand + mlen] == src[i + mlen]:
            mlen += 1
        lit = src[anchor:i]
        out.append((min(len(lit), 15) << 4) | min(mlen - 4, 15))
        if len(lit) >= 15:
            out += lz4_len(len(lit) - 15)
        out += lit
        off = i - cand
        out += bytes((off & 0xFF, off >> 8))
        if mlen - 4 >= 15:
            out += lz4_len(mlen - 4 - 15)
        i += mlen
        anchor = i
    lit = src[anchor:]
    out.append(min(len(lit), 15) << 4)
    if len(lit) >= 15:
        out += lz4_len(len(lit) - 15)
    out += lit
    return bytes(out)


def lz4_decompress_block(blk: bytes) -> bytes:
    out, i = bytearray(), 0
    while i < len(blk):
        tok = blk[i]
        i += 1
        ll = tok >> 4
        if ll == 15:
            while True:
                b = blk[i]; i += 1; ll += b
                if b != 255:
                    break
        out += blk[i:i + ll]
        i += ll
        if i >= len(blk):
            break
        off = blk[i] | (blk[i + 1] << 8)
        i += 2
        ml = (tok & 15) + 4
        if (tok & 15) == 15:
            while True:
                b = blk[i]; i += 1; ml += b
                if b != 255:
                    break
        for _ in range(ml):
            out.append(out[-off])
    return bytes(out)


def jlfs_head(dcrc: int, off: int, size: int, attr: int, name: bytes) -> bytes:
    body = struct.pack("<HIIBBH16s", dcrc, off, size, attr, 0, 0, name)
    return struct.pack("<H", fm1pkg.crc16(body)) + body


def wrap_ota_loader(loader_bin: bytes) -> bytes:
    """Wrap raw RAM loader binary into AC79 SPL JLFS + 4 KiB LZ4 block container."""
    blocks = bytearray()
    for i in range(0, len(loader_bin), 4096):
        raw = loader_bin[i:i + 4096]
        comp = lz4_compress_block(raw)
        if len(comp) > 4096 or lz4_decompress_block(comp) != raw:
            raise SystemExit(f"pack_fwsc: loader block {i // 4096} LZ4 self-check failed")
        blocks += struct.pack("<II", len(comp), len(raw)) + comp
    inner = jlfs_head(fm1pkg.crc16(loader_bin), len(loader_bin), LOADER_LOAD, 0, LOADER_NAME)
    body = inner + bytes(blocks)
    ota = jlfs_head(fm1pkg.crc16(body), 0x20, len(body), 0x41, LOADER_NAME) + body
    if len(ota) > 0x5000 - 0x200:
        raise SystemExit(f"pack_fwsc: ota.bin too large ({len(ota)} B > 19968 B)")
    if LOADER_MARK not in ota[0x48:0x48 + 80]:
        raise SystemExit("pack_fwsc: FELUCCA-LOADER-1 marker not found in first LZ4 literals")
    return ota


def verify_sdk(sdk_root: Path) -> None:
    for rel, want in SDK_SHA256.items():
        p = sdk_root / "cpu" / "wl82" / "tools" / rel
        if not p.exists():
            raise SystemExit(f"pack_fwsc: missing {p} (set AC79_SDK to AC79NN_SDK_V1.2.1_2023-12-13)")
        got = hashlib.sha256(p.read_bytes()).hexdigest()
        if got != want:
            raise SystemExit(f"pack_fwsc: SHA-256 mismatch for {p}: got {got}, want {want}")


def pack_ufw_fwsc(files, product: str) -> bytes:
    """Pack [(type, name, bytes), ...] into a UFW container with 20-block .fwsc identity."""
    off, ents = 0x400, []
    for i, (typ, name, d) in enumerate(files):
        off = (off + 0xFF) & ~0xFF
        e = bytearray(0x50)
        struct.pack_into("<HHHHIII", e, 0, typ, i, fm1pkg.crc16(d), 0, off, len(d), (len(d) + 31) & ~31)
        e[0x40:0x40 + len(name)] = name.encode()
        ents.append((e, off, d))
        off += len(d)
    total = off
    hdr = bytearray(0x40)
    struct.pack_into("<IH", hdr, 4, total, len(files))
    struct.pack_into("<HHH", hdr, 10, 0x0004, 0x0200, 0)
    hdr[16:16 + len(fm1pkg.UFW_CHIP)] = fm1pkg.UFW_CHIP
    lst = bytearray()
    for e, _, _ in ents:
        x = bytearray(e)
        fm1pkg.enc(x, 0, 0x50)
        lst += x
    struct.pack_into("<H", hdr, 2, fm1pkg.crc16(lst))
    struct.pack_into("<H", hdr, 0, fm1pkg.crc16(hdr[2:0x40]))
    fm1pkg.enc(hdr, 0, 0x40)
    logical = bytearray(b"\xFF" * total)
    logical[0:0x40] = hdr
    logical[0x40:0x40 + len(lst)] = lst
    for _, o, d in ents:
        logical[o:o + len(d)] = d

    if len(product) > 20 or any((ord(c) + i + 1) & 0xFF == 0x7D for i, c in enumerate(product)):
        raise SystemExit(f"pack_fwsc: invalid product identity {product!r}")
    raw = bytearray()
    for i in range(20):
        ch = product[i] if i < len(product) else None
        m = (ord(ch) + i + 1) & 0xFF if ch else 0x7D
        raw += logical[i * 0x2F:(i + 1) * 0x2F] + bytes([m])
    raw += logical[20 * 0x2F:]
    return bytes(raw)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--app-full", required=True, type=Path, help="app_full.bin (APP_SLOT contents)")
    ap.add_argument("--flash-img", required=True, type=Path, help="full 1 MiB flash.bin from pack_flash.py")
    ap.add_argument("--loader-bin", required=True, type=Path, help="raw RAM loader.bin")
    ap.add_argument("--ota-out", type=Path, help="optional path to save wrapped ota.bin")
    ap.add_argument("--out", required=True, type=Path, help="output .fwsc package path")
    ap.add_argument("--product", default="FM-1_320", help="package identity (default: FM-1_320)")
    ap.add_argument("--key", type=lambda s: int(s, 0), default=fm1pkg.KEY, help="FM-1 SFC chip key (default: 0x980F)")
    ap.add_argument("--sdk", type=Path, default=Path(os.environ.get("AC79_SDK", Path.home() / ".jieli/ac79-sdk")))
    a = ap.parse_args()

    verify_sdk(a.sdk)
    fm1pkg.SDK = a.sdk

    app_full = a.app_full.read_bytes()
    full_1m = a.flash_img.read_bytes()
    if len(full_1m) != 0x100000:
        raise SystemExit(f"pack_fwsc: expected 1 MiB flash.bin, got {len(full_1m)} B")
    if full_1m[DATA_LO:DATA_LO + 4] != b"L32F":
        raise SystemExit("pack_fwsc: missing L32F header at 0x097000 in flash.bin")

    data_pool = full_1m[DATA_LO:DATA_HI]
    xd1_pool  = full_1m[XD1_LO:XD1_HI]
    for sec in range(0, len(xd1_pool), 0x1000):
        if xd1_pool[sec + 0xF06:sec + 0xF08] == b"AT":
            raise SystemExit(f"pack_fwsc: forbidden 'AT' marker at XDATA1+{sec + 0xF06:#x}")

    flash_bin = fm1pkg.flash_image(app_full, a.key)
    assert len(flash_bin) == 0x93000

    ota_bin = wrap_ota_loader(a.loader_bin.read_bytes())
    if a.ota_out:
        a.ota_out.write_bytes(ota_bin)

    fwsc = pack_ufw_fwsc([
        (0,   "flash.bin",     flash_bin),
        (100, "ota.bin",       ota_bin),
        (200, "la32_data.bin", data_pool),
        (201, "la32_xd1.bin",  xd1_pool),
    ], a.product)
    a.out.parent.mkdir(parents=True, exist_ok=True)
    a.out.write_bytes(fwsc)

    sha = hashlib.sha256(fwsc).hexdigest()
    print(f"pack_fwsc: {a.out} ({len(fwsc)} B / {len(fwsc)/1024:.1f} KiB)")
    print(f"  product  : {a.product} | chip key {a.key:#06x}")
    print(f"  entries  : flash.bin {len(flash_bin)} B | ota.bin {len(ota_bin)} B | "
          f"la32_data.bin {len(data_pool)} B | la32_xd1.bin {len(xd1_pool)} B")
    print(f"  sha256   : {sha}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
