#!/bin/sh
# Build a complete, installable EMPTY-32 M-UPGRADE .fwsc package for the M-VAVE FM-1.
#
# Steps:
#   1. Build EMPTY-32 app.bin + 1 MiB flash.bin + app_full.bin (via build.sh)
#   2. Build EMPTY-32 RAM update loader (firmware/fm1/loader -> ota.bin)
#   3. Pack 4-entry UFW .fwsc (flash.bin + ota.bin + la32_data.bin + la32_xd1.bin)
#      with pinned Apache-2.0 AC79 SDK files and release bundle (Apache-2.0 LICENSE + SHA256SUMS).
#
# Usage: [AC79_SDK=~/.jieli/ac79-sdk] firmware/fm1/package_fwsc.sh
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
TC="${JIELI_TOOLCHAIN:-$HOME/.jieli/toolchain}"
BSP="${FELUCCA_BSP:-$ROOT/third_party/felucca-bsp}"
SDK="${AC79_SDK:-$HOME/.jieli/ac79-sdk}"
BUILD="$HERE/build"
LDR="$BUILD/loader"
REL="$BUILD/release"
PRODUCT="${EMPTY32_PRODUCT:-FM-1_320}"

CLANG="$TC/pi32v2/bin/clang"
LD="$TC/pi32v2/bin/ld"
OBJCOPY="$TC/common/bin/objcopy"
OBJDUMP="$TC/common/bin/objdump"

# 1. Build EMPTY-32 app & 1 MiB flash image
"$HERE/build.sh"

# 2. Build RAM update loader (all code/data strictly in SRAM 0x01C0A800)
mkdir -p "$LDR" "$REL"
CFLAGS="-target pi32v2 -Os -ffunction-sections -fno-builtin -Wall -Wno-unused-function"
"$CLANG" -target pi32v2 -c "$HERE/loader/crt0_ldr.S" -o "$LDR/crt0_ldr.o"
"$CLANG" $CFLAGS \
    -I"$BSP/chip" -I"$BSP/boards/fm1" -I"$HERE/loader" \
    -c "$HERE/loader/loader.c" -o "$LDR/loader.o"
"$LD" --gc-sections -e _start -T "$HERE/loader/loader.ld" \
    "$LDR/crt0_ldr.o" "$LDR/loader.o" -o "$LDR/loader.elf"
"$OBJCOPY" -O binary -j .text "$LDR/loader.elf" "$LDR/loader.bin"
"$OBJDUMP" -h "$LDR/loader.elf" > "$LDR/loader.sec"

# Verify zero sections live in XIP (>= 0x02000000)
python3 - "$LDR/loader.sec" <<'PY'
import sys
for ln in open(sys.argv[1]):
    p = ln.split()
    if len(p) > 4 and p[1].startswith(".") and int(p[3], 16) >= 0x02000000 and int(p[2], 16):
        raise SystemExit(f"loader error: section {p[1]} at {p[3]} is in XIP!")
PY

echo "loader.bin: $(wc -c < "$LDR/loader.bin") bytes (all RAM @ 0x01C0A800)"

# 3. Package empty32.fwsc
OUT="$BUILD/empty32.fwsc"
python3 "$HERE/pack_fwsc.py" \
    --app-full "$BUILD/app_full.bin" \
    --flash-img "$BUILD/flash.bin" \
    --loader-bin "$LDR/loader.bin" \
    --ota-out "$LDR/ota.bin" \
    --sdk "$SDK" \
    --product "$PRODUCT" \
    --out "$OUT"

# 4. Assemble release bundle with Apache-2.0 notice (required for SDK uboot.boot/cfg_tool/eq)
cp "$OUT" "$REL/empty32.fwsc"
cp "$BUILD/app_full.bin" "$REL/empty32-app.bin"
cp "$SDK/LICENSE" "$REL/LICENSE-Apache-2.0.txt"
(cd "$REL" && sha256sum empty32.fwsc empty32-app.bin LICENSE-Apache-2.0.txt > SHA256SUMS)
ls -lh "$REL"
