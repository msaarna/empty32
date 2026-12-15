#!/bin/sh
# Build la32x FM-1 standalone firmware (Felucca BSP) -> firmware/fm1/build/{app.bin,flash.bin,app_full.bin}
# Usage: firmware/fm1/build.sh [extra CFLAGS, e.g. -DLA_FM1_BOOT_CHORD=1]
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BSP="${FELUCCA_BSP:-$ROOT/third_party/felucca-bsp}"
TC="${JIELI_TOOLCHAIN:-$HOME/.jieli/toolchain}"
OUT="$HERE/build"
mkdir -p "$OUT/obj"

CC="$TC/pi32v2/bin/clang -target pi32v2"
LD="$TC/pi32v2/bin/ld"
OBJCOPY="$TC/common/bin/objcopy"
OBJDUMP="$TC/common/bin/objdump"

CFLAGS="-std=c99 -O2 -ffunction-sections -fdata-sections -fno-builtin -Wall -Wextra -Wno-unused-function -isystem $TC/pi32v2/include -DLA_QX_PLAYBACK=1 -I$ROOT/src/engine -I$ROOT/src/mt32 -I$ROOT/src/gs -I$ROOT/tables -I$BSP/chip -I$BSP/boards/fm1 -I$HERE $*"
if [ -z "$NOPGO" ] && [ -f "$HERE/engine.profdata" ]; then
    CFLAGS="$CFLAGS -fprofile-instr-use=$HERE/engine.profdata -Wno-profile-instr-out-of-date -Wno-profile-instr-unprofiled"
fi

# 1. Felucca BSP assembly (startup, vectors, ISRs, Core 1 entry)
$CC -c "$BSP/chip/crt0.S"     -o "$OUT/obj/crt0.o"
$CC -c "$BSP/chip/fm1_vec.S"  -o "$OUT/obj/vec.o"
$CC -c "$BSP/chip/fm1_isr.S"  -o "$OUT/obj/isr.o"
$CC -c "$BSP/chip/fm1_cpu1.S" -o "$OUT/obj/cpu1.o"

# 2. Firmware glue (-Os: smaller XIP footprint for UI/USB/OTA/telemetry) + Engine (-O2 + PGO)
$CC $CFLAGS -Os -c "$HERE/main.c" -o "$OUT/obj/main.o"
for f in "$ROOT"/src/engine/*.c \
         "$ROOT"/src/mt32/mt32_midi.c "$ROOT"/src/mt32/mt32_sysex.c "$ROOT"/src/mt32/mt32_names.c \
         "$ROOT"/src/mt32/mt32_pcm_names.c "$ROOT"/src/mt32/presets_data.c "$ROOT"/src/mt32/gm_presets_data.c \
         "$ROOT"/src/gs/*.c; do
    $CC $CFLAGS -c "$f" -o "$OUT/obj/$(basename "$f" .c).o"
done

# 3. Link ELF (Felucca BSP app.ld)
$LD -T "$HERE/app.ld" -e _start --gc-sections -Map "$OUT/la32x.map" \
    "$OUT/obj/crt0.o" "$OUT/obj/vec.o" "$OUT/obj/isr.o" "$OUT/obj/cpu1.o" \
    $(ls "$OUT"/obj/*.o | grep -vE '/(crt0|vec|isr|cpu1)\.o$') \
    "$TC/pi32v2/lib/libc.a" "$TC/pi32v2/lib/libcompiler-rt.a" \
    -o "$OUT/la32x.elf"

# 4. Extract XIP binary (text + ram_text load + data load)
$OBJCOPY -O binary -j .text     "$OUT/la32x.elf" "$OUT/text.bin"
$OBJCOPY -O binary -j .ram_text "$OUT/la32x.elf" "$OUT/rt.bin"
$OBJCOPY -O binary -j .data     "$OUT/la32x.elf" "$OUT/data.bin"

python3 - "$OBJDUMP" "$OUT" "$OUT/app.bin" <<'PY'
import re, subprocess, sys
objdump, out, dest = sys.argv[1:]
syms = subprocess.run([objdump, "-t", f"{out}/la32x.elf"], capture_output=True, text=True, check=True).stdout
load    = int(re.search(r"^([0-9a-f]+) .*\s_data_load$", syms, re.M).group(1), 16)
rt_load = int(re.search(r"^([0-9a-f]+) .*\s_rt_load$",   syms, re.M).group(1), 16)
start   = int(re.search(r"^([0-9a-f]+) .*\s_start$",     syms, re.M).group(1), 16)
assert start == 0x02000120, hex(start)
img  = bytearray(open(f"{out}/text.bin", "rb").read())
rt   = open(f"{out}/rt.bin",   "rb").read()
data = open(f"{out}/data.bin", "rb").read()
for at, part in sorted([(rt_load, rt), (load, data)]):
    if part:
        assert at - 0x02000120 >= len(img), "sections overlap"
        img += b"\xff" * (at - 0x02000120 - len(img)) + part
img += b"\xff" * (-len(img) % 4)
open(dest, "wb").write(img)
print(f"app.bin: {len(img)} bytes ({len(img)/1024:.1f} KiB)")
PY

# 5. Static safety check (64-bit div & mul64-near-h[])
python3 "$ROOT/tools/mulscan.py" "$OUT/la32x.elf" --check

# 6. Pack 1 MiB flash.bin + app_full.bin (if bank_qx & gm_hybrid are present)
HYB="${GM_HYBRID:-$ROOT/assets/bank/gm_hybrid.bin}"
BANK="${BANK_QX:-$ROOT/assets/bank/bank_qx.bin}"
if [ -f "$HYB" ] && [ -f "$BANK" ]; then
    python3 "$HERE/pack_flash.py" "$OUT/app.bin" "$HYB" "$BANK" "$OUT/flash.bin" "$OUT/app_full.bin"
fi
