<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/img/empty32-wordmark-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="docs/img/empty32-wordmark.svg">
    <img src="docs/img/empty32-wordmark.svg" alt="EMPTY 32" width="420">
  </picture>
</p>

<p align="center">
  <strong>Standalone clean-room Roland MT-32 &amp; GM/GS (SC-55-style) synthesizer firmware for the M-VAVE FM-1.</strong>
</p>

<p align="center">
  <a href="https://stuff.8bitdev.org/empty32"><strong>Project Page, Audio Demos &amp; Web Flasher</strong></a>
  &nbsp;&middot;&nbsp;
  <a href="#installing">Installing</a>
  &nbsp;&middot;&nbsp;
  <a href="#panel-controls">Panel Controls</a>
  &nbsp;&middot;&nbsp;
  <a href="#building-from-source">Building from Source</a>
  &nbsp;&middot;&nbsp;
  <a href="LICENSE">GPL-2.0 License</a>
</p>

<p align="center">
  <img src="docs/img/fm1-empty32-hero.webp" alt="M-VAVE FM-1 running EMPTY-32 firmware" width="640">
</p>

---

**EMPTY-32** turns the M-VAVE FM-1 (JieLi AC7911B dual-core pi32v2 @ 240 MHz, 512 KiB SRAM, 1 MiB SPI NOR flash) into a standalone **MT-32** and **GM / GS** sound module. It runs a fixed-point C99 Linear Arithmetic (LA) synthesis engine with zero Roland ROM data — built from scratch on top of [felucca-bsp](https://github.com/hugelton/felucca-bsp).

Listen to unedited engine renders or flash directly from a Chromium browser at **[stuff.8bitdev.org/empty32](https://stuff.8bitdev.org/empty32)**.

## Highlights

- **Two engines in one unit:** Authentic MT-32 mode (LA synthesis, SysEx timbre dumps, 20-char LCD text, 4-mode reverb, toggleable 1st-gen analogue output FIR) and GM/GS mode (enhanced LA + struck-string physical modeling + vocal formant/phoneme synthesis + compact QOAX sampled voices, SC-55 32-char LCD text, stereo reverb &amp; chorus).
- **Dual-core audio with automatic fallback:** Splits voice rendering ~50/50 across both pi32v2 cores at 32 kHz and upsamples to 44.1 kHz via the hardware `JL_SRC` engine. Units with an unstable second core gracefully retire Core 1 without crashing.
- **Full FM-1 I/O:** USB-MIDI device (including full MT-32 SysEx bursts), 3.5 mm TRS MIDI IN (31,250 baud DMA), USB Audio output, and switchable audio routing (`ALL` / `DIRECT` / `USB`).
- **Compatible with all 1 MiB FM-1 flash chips:** Supports both stock Puya `P25Q80H` (`0x856014`) and newer `UC25HQ80` (`0xB36014`) units.

## LCD Modes

| EMPTY-32 MT | EMPTY-32 GM/GS | EMPTY-32 AUTO | Boot Screen |
| :---: | :---: | :---: | :---: |
| <img src="docs/img/lcd-mt32.png" alt="EMPTY-32 MT-32 green LCD" width="180"> | <img src="docs/img/lcd-gmgs.png" alt="EMPTY-32 GM/GS orange LCD" width="180"> | <img src="docs/img/lcd-auto.png" alt="EMPTY-32 AUTO blue LCD" width="180"> | <img src="docs/img/lcd-boot.png" alt="EMPTY-32 boot screen" width="180"> |
| Classic green LCD, 9 parts, 32 partials | Sound Canvas orange LCD, 16 channels, up to 56 partials | Blue LCD; starts in GM/GS and auto-switches on SysEx | Version splash &amp; scrolling wordmark |

## Mode Specifications

| Feature | MT-32 Mode | GM / GS Mode |
| --- | --- | --- |
| **Synthesis Engine** | Clean-room LA synthesis (synth oscillators + attack/loop PCM partials, TVF, TVA, ring modulation) | Enhanced LA synthesis (filtered PCM, overdrive/cabinet) + physical struck-string + vocal formant/phoneme + compact QOAX voices |
| **Channels / Parts** | 9 parts (8 melodic + 1 rhythm) | All 16 MIDI channels (ch. 10 percussion, GS multi-drum support) |
| **Partial Polyphony** | 32 partials (matching original hardware) | Up to 56 partials in Playback (64 ms) / 48 in Low-Latency (12 ms), with adaptive load guard |
| **Sound Bank** | 128 factory presets, 64 RAM SysEx timbres, 30 rhythm timbres (zero Roland ROMs) | 189 GM + GS variation programs, GS Bank 127 MT-32 map, 10 drum kits |
| **Effects &amp; Output** | 4-mode MT-32 reverb (Room, Hall, Plate, Tap Delay) + toggleable 1st-gen analogue DAC FIR | Stereo reverb + chorus + soft-clipped output stage |
| **SysEx &amp; LCD** | MT-32 DT1 timbre/patch dumps &amp; 20-character LCD text | GM On, GS Reset, SC-55 32-character LCD text &amp; GS controllers |
| **Audio &amp; I/O** | 32 kHz dual-core fixed-point DSP &rarr; hardware `JL_SRC` to 44.1 kHz; USB-MIDI, USB Audio, TRS MIDI IN; 12 ms live / 64 ms playback buffer | *(shared)* |

## Panel Controls

<p align="center">
  <img src="docs/img/panel-guide.svg" alt="EMPTY-32 front panel control map on the M-VAVE FM-1" width="760">
</p>

Unmapped buttons remain completely dark on the hardware so only active controls are lit.

| Control | Function |
| --- | --- |
| **`GLO`** / **`SELECT`** | Cycle **AUTO** (switches automatically on MT-32 / GM / GS SysEx) &rarr; **MT** (locked) &rarr; **GM/GS** (locked) |
| **`FX`** | Toggle buffer latency: **Playback (64 ms)** for dense MIDI files vs. **Low-Latency (12 ms, LED on)** for live play |
| **`EDIT`** | Toggle 1st-gen MT-32 analogue output FIR filter (LED on = enabled) |
| **`LFO`** | Cycle idle backlight on active buttons: `DIM` / `BREATHE` (~3.4 s) / `OFF` |
| **`PLAY`** | Cycle audio routing: **`ALL`** (unit + USB, idle LED) / **`DIRECT`** (unit only, solid red) / **`USB`** (USB only, solid green) |
| **`HOME`** | Full MIDI panic &amp; reset (flushes USB/TRS MIDI &amp; SysEx parsers, silences all notes/sustains/FX tails, resets all 16 channels) |
| **`SAVE`** | Tap to save settings to flash (`GLOB`); **hold 5 seconds** to factory-reset active and saved settings to defaults |
| **`OCT-`** / **`OCT+`** | Shift the 27-key keyboard (`-2` to `+2` octaves) |
| **`PRESET`** | Program change on the active keyboard channel (`1–128` MT-32 / `1–189` GM+GS) |
| **`K1` / `K2` / `K3`** | MT-32 Reverb Mode (`0–3`), Reverb Time (`0–7`), Reverb Level (`0–7`) |
| **`K4`** | Active keyboard MIDI channel (`1–16`) |
| **`MASTER`** | Hardware master volume (`0–100%`, affects both direct and USB audio) |
| **27 Note Keys** | Playable keyboard (`F3–G5` + octave shift) |

## Installing

> **Back up first &amp; install `m-bootloader`:** Before flashing custom firmware on an FM-1, take a full-flash backup and install the protective `m-bootloader` using **[M-Flasher](https://github.com/charlesvestal/m-flasher)**.
>
> **Do not use M-Flasher to write raw EMPTY-32 firmware images.** M-Flasher preserves the stock upper flash user area (`0x097000–0x0FC000`), which leaves EMPTY-32's sound bank and hybrid tables missing. Always install `empty32.fwsc` through the Web Flasher or an M-UPGRADE `.fwsc` installer (`fm1_install.py`).

### Option 1 — Browser Web Flasher (recommended)

Open **[stuff.8bitdev.org/empty32](https://stuff.8bitdev.org/empty32)** in Chrome, Edge, or Brave over USB-C and click **Flash EMPTY-32**.

> **Note during flashing:** The progress bar may briefly pause at **100%** while the device finishes its second write and verification pass. Do not unplug the FM-1 — wait for it to reboot automatically into EMPTY-32.

### Option 2 — Command Line (install your own build)

Requires Python 3 with `mido` and `python-rtmidi` (`pip3 install mido python-rtmidi`):

```sh
python3 third_party/felucca-bsp/tools/fm1_install.py firmware/fm1/build/release/empty32.fwsc
```

## Building from Source

### Prerequisites (Linux x86-64)

- Standard build tools: `gcc`, `make`, `python3`, `curl`, `git`, `xz-utils`
- **JieLi pi32v2 toolchain** (`clang 4.0.1` for `pi32v2`, installed to `~/.jieli/toolchain` by default)
- **JieLi AC79 SDK** (`AC79NN_SDK_V1.2.1_2023-12-13`, Apache-2.0, installed to `~/.jieli/ac79-sdk` by default) — required only for the three pinned boot/config blobs (`uboot.boot`, `cfg_tool.bin`, `cfg/eq_cfg_hw.bin`) packed into `.fwsc`; never copied into this repository

Fetch both once:

```sh
make toolchain      # downloads JieLi pi32v2 toolchain -> ~/.jieli/toolchain
make sdk            # sparse-clones pinned AC79 SDK   -> ~/.jieli/ac79-sdk
```

Override either location at build time with `JIELI_TOOLCHAIN=/path/to/toolchain` or `AC79_SDK=/path/to/ac79-sdk`.

### Build the Firmware Package

```sh
make
```

This runs `./firmware/fm1/package_fwsc.sh`, which:

1. Compiles the fixed-point engine (`src/engine`, `src/mt32`, `src/gs`) with PGO (`firmware/fm1/engine.profdata`) and the FM-1 firmware glue (`firmware/fm1/main.c`) against `third_party/felucca-bsp`.
2. Runs `tools/mulscan.py --check` to verify zero 64-bit divide libcalls and zero pi32v2 `mul64`-near-`h[]` hardware hazards.
3. Packs `app.bin` together with the compiled sound bank (`assets/bank/bank_qx.bin`) and GM hybrid tables (`assets/bank/gm_hybrid.bin`) into a 1 MiB `flash.bin` and `app_full.bin`.
4. Builds the SRAM-only M-UPGRADE Step 2 update loader (`firmware/fm1/loader/` &rarr; `ota.bin`).
5. Assembles the signed-CRC 4-entry UFW package and release bundle in `firmware/fm1/build/release/`:
   - `empty32.fwsc` — installable FM-1 firmware package (`FM-1_320`, chip key `0x980F`)
   - `empty32-app.bin` — raw `APP_SLOT` payload
   - `LICENSE-Apache-2.0.txt` — required notice for the bundled AC79 SDK blobs
   - `SHA256SUMS`

Pass `NOPGO=1` (e.g. `NOPGO=1 make`) if you modify engine C files and want to build without the bundled PGO profile.

### Verify the Build

```sh
make check
```

Runs:
- **Static memory map &amp; linker audit** (`tools/fm1_memmap.py --check`): checks SRAM/flash budgets and verifies zero heap, float, or 64-bit divide symbols are linked.
- **End-to-end OTA simulation** (`firmware/fm1/test_fwsc_ota.c`): compiles and runs the real Step 1 (`ota.c`) and Step 2 (`ldr_core.h`) updaters against a simulated 1 MiB flash chip, verifying wrong-key rejection (0 erases), 1-bit corruption rejection across all payloads (0 erases), intact bootloader (`[0, 0x4000)`) and `GLOB`/`key_mac` (`[0xFC000, 0x100000)`), and a valid `L32F` flash header at `0x097000`.

## FM-1 Flash &amp; Memory Layout

| Region | Address Range | Contents |
| --- | --- | --- |
| **Bootloader / SPL** | `0x000000–0x004000` | Untouched (`m-bootloader` / stock SPL) |
| **`APP_SLOT`** | `0x004120–0x0920DC` | `app.bin` (~279 KiB) + `APP_TAIL` QOAX overflow (~61.5 KiB free) |
| **`DATA` pool** | `0x097000–0x0E0000` | `L32F` header, `gm_hybrid.bin`, wave table, QOAX streams &amp; loop snapshots |
| **OTA / Autosave** | `0x0E0000–0x0E7000` | M-UPGRADE staging area |
| **`XDATA1` pool** | `0x0E7000–0x0FC000` | Additional QOAX streams (avoids sector `+0xF06` `"AT"` guard) |
| **`GLOB` / `key_mac`** | `0x0FC000–0x100000` | Ping-pong CRC-32 EMPTY-32 settings &amp; factory calibration (never erased by OTA) |

## Repository Layout

```text
assets/bank/                Pre-built QOAX sound bank and GM hybrid tables
docs/img/                   Documentation images
firmware/fm1/               FM-1 firmware glue, TFT UI, USB/TRS MIDI, settings, pack scripts, RAM loader
src/engine/                 Fixed-point LA / GM-GS synthesis engine, QOAX decoder, reverb, chorus, ring buffer
src/mt32/                   MT-32 MIDI/SysEx parser, memory map, factory presets
src/gs/                     GM/GS instrument, drum, and tuning tables
src/platform/common/        Host bank reader (used by qxsnap during firmware packing)
tables/                     Fixed-point DSP lookup tables
third_party/felucca-bsp/    Vendored FM-1 BSP (MPL-2.0)
tools/                      mulscan hazard checker, qxsnap loop-snapshot tool, memmap audit, toolchain helper
```

## License &amp; Credits

- **EMPTY-32** firmware, synthesis engine, and compiled sound banks are licensed under the **GNU General Public License, Version 2 (`GPL-2.0-only`)** — see [LICENSE](LICENSE) and [LICENSING.md](LICENSING.md).
- Created by **Mike Saarna**, author of several retro things (*RevEng* at AtariAge).
- Built on **[felucca-bsp](https://github.com/hugelton/felucca-bsp)** (MPL-2.0, combined under MPL-2.0 &sect;3.3) by Leo Kuroshita (@kurogedelic, H&uuml;gelton Instruments), Charles Vestal, Kerem Kilic (Ellic Studio), and Adrien Tibi (Recursive Field Instruments).
- `.fwsc` packages bundle three boot/config files from the **JieLi AC79 AIoT SDK** (Apache-2.0).
- Select sampled waves in the sound bank are derived from **GeneralUser GS** by S. Christian Collins, alongside original synthesized waveforms.
- *Roland, MT-32, Sound Canvas, SC-55, and GS are trademarks of Roland Corporation. M-VAVE and FM-1 are trademarks of their respective owners. EMPTY-32 is an independent clean-room project and is not affiliated with or endorsed by Roland, M-VAVE, or JieLi.*
