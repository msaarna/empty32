# EMPTY-32 FM-1 Firmware Build
# SPDX-License-Identifier: GPL-2.0-only

.PHONY: all fwsc app check test-ota memmap toolchain sdk clean

all: fwsc

fwsc:
	./firmware/fm1/package_fwsc.sh

app:
	./firmware/fm1/build.sh

firmware/fm1/build/la32x.elf:
	./firmware/fm1/build.sh

firmware/fm1/build/empty32.fwsc:
	./firmware/fm1/package_fwsc.sh

memmap: firmware/fm1/build/la32x.elf
	python3 tools/fm1_memmap.py \
		--elf firmware/fm1/build/la32x.elf \
		--map firmware/fm1/build/la32x.map \
		--max-ram-kib 432 --max-flash-kib 959 \
		--check

test-ota: firmware/fm1/build/empty32.fwsc
	gcc -O2 -Ithird_party/felucca-bsp/chip -Ifirmware/fm1/loader \
		firmware/fm1/test_fwsc_ota.c -o firmware/fm1/build/test_fwsc_ota
	./firmware/fm1/build/test_fwsc_ota firmware/fm1/build/empty32.fwsc

check: memmap test-ota

toolchain:
	./tools/get_toolchain.sh

sdk:
	./third_party/felucca-bsp/tools/get_sdk.sh

clean:
	rm -rf firmware/fm1/build
