# Coding Agent Handoff — Game & Watch Zelda (`zelda-fc-cps1`)

> **Branch**: `zelda-fc-cps1` (base commit: `50c6334`, custom firmware commit: `a74c7d4`)  
> **Target Device**: Nintendo Game & Watch: The Legend of Zelda (`STM32H7B0VBT6`, ARM Cortex-M7, stock 280 MHz)  
> **Scope**: Dual-emulator custom firmware retaining **only FC (`fceumm-go`) + custom zero-wait CPS1**, preserving Stock Zelda dual-boot in Bank 1 + external Flash `0x00000000..0x003FFFFF` (4.00 MB).  
> **Current Status**: **Verified running on real hardware** (16 MB Flash build: `dino` + `wof` + 16 FC games, QSound audio, Save/Load, Live Cheats, NJEMU-style Turbo Fire). Ready for further optimization and feature work.

---

## 1. Hardware & Dual-Boot Invariants (READ FIRST!)

| Parameter | Verified Real Hardware Value | Critical Rules / Notes |
| :--- | :--- | :--- |
| **MCU** | `STM32H7B0VBT6` (Cortex-M7, Thumb-2 only) | Strict stock **280 MHz** CPU (`oc_level = 0`, VOS0). Do NOT rely on CPU overclocking. |
| **Internal Flash** | Dual 256 KB banks (`BIG_BANK=1`) | **Bank 1 (`0x08000000..0x0803FFFF`) = Stock Zelda dual-boot patch — NEVER ERASE OR OVERWRITE!** Retro-Go lives exclusively in **Bank 2 (`0x08100000..0x0813FFFF`)**. |
| **External OSPI Flash** | **16.0 MB** Macronix `MX25U12832F/MX25U12835F` (`JEDEC 0x3825C2`, rated 104–133 MHz) | **Offset `0x00000000..0x003FFFFF` (4.00 MB) = Stock Zelda — NEVER TOUCH!** Retro-Go starts at `EXTFLASH_OFFSET=4194304` (`0x90400000`). Usable space = **12.00 MB** (`16 MB` chip) or **60.00 MB** (future `64 MB` chip upgrade). |
| **OSPI Bus Clock** | **93.33 MHz** (PLL1Q = 560 MHz / 6) | +45.8% XIP throughput vs stock 64 MHz with 0% CPU OC. Compile-time fallback `EXTFLASH_SAFE_64MHZ=1` exists in `Core/Src/main.c`. |
| **Display** | 320×240 RGB565 LTDC (double buffered in 300 KB uncached AXI `RAM_UC`) | Single mono speaker driven via SAI1 DMA (`AHBRAM` uncached). |
| **Debug Probe** | ST-Link V2 (`0483:3748`), SWD 3-wire (`SWCLK`, `SWDIO`, `GND`) | Host udev rule `/etc/udev/rules.d/49-stlinkv2.rules` allows non-root `gnwmanager` / `openocd`. |
| **Dual-Boot Hotkey** | Hold `LEFT` + press `POWER` | Switches between Stock Zelda (Bank 1) and Retro-Go (Bank 2). |

---

## 2. Repository Architecture & File Map

All non-FC/CPS1 emulators and 9 unused submodules (`LCD-Game-Emulator`, `blueMSX-go`, `caprice32-go`, `gwenesis`, `potator`, `prosystem-go`, `retro-go-stm32`, `smw`, `tamalib`, `zelda3`) were pruned. Only `fceumm-go` remains as a git submodule.

| Path | Responsibility |
| :--- | :--- |
| `STM32H7B0VBTx_FLASH.ld` | Custom linker script: 64 KB ITCM, 128 KB DTCM, 300 KB `RAM_UC`, 724 KB mutually exclusive `RAM_EMU`, 128 KB `AHBRAM`, 32 KB `SRAM4`, Bank 2 `FLASH` (including `.overlay_cps1_itcm` after `.data`), `EXTFLASH` with `EXTFLASH_OFFSET` subtracted accurately. |
| `Makefile` & `Makefile.common` | Build rules (`OPT ?= -Os` globally; CPS1 core compiled with `-O3 -fomit-frame-pointer -DTARGET_GNW`). `objcopy` extracts `.overlay_cps1_itcm` into `gw_retro_go_intflash.bin` (NOT `extflash.bin`). |
| `parse_roms.py` | Packs `roms/nes/` (128 KB-dict extreme LZMA) and `roms/cps1/` (`.cps1x` raw XIP, 32 KB save slots), parses `.cht` cheats and `roms/roms.json` display names, emits `Core/Src/retro-go/{nes,cps1}_roms.c` & `build/saveflash.ld`. |
| `Core/Src/main.c` | Stock 280 MHz + 93.33 MHz OSPI PLL config, USB CRS removal, `power_enter_emu_mode()` (gates `JPEG` & `DMA2D`), `power_set_fc_lowpower(bool)` (dynamic VOS1 224 MHz undervolt for FC). |
| `Core/Src/gw_audio.c`, `Core/Src/porting/odroid_audio.c` | Added exact 0.00%-error `24,000 Hz` SAI/PLL2 clock preset (`PLL2M=25, PLL2N=192, PLL2P=10`) for zero-resampling CPS1 QSound playback. |
| `Core/Src/retro-go/rg_main.c` | Main menu `__WFI()` VBlank pacing; automatic `DBGMCU->CR` management (`DBG_SLEEPCD` while awake, `0` in `sleep_hook_callback()`). |
| `Core/Src/retro-go/rg_emulators.c` | Loads `.overlay_cps1_itcm` from Bank 2 -> ITCM (`0x00000000`) and `.overlay_cps1` / `.overlay_nes_fceu` from ExtFlash -> `RAM_EMU` (`0x2404B000`) with D-cache clean + I-cache invalidate + `DSB`/`ISB`. |
| `Core/Src/porting/common.c`, `Core/Inc/porting/common.h` | NJEMU-style phase-safe Turbo Fire generator (`common_emu_input_loop_handle_turbo()`, `common_turbo_is_active()`). |
| `Core/Src/porting/odroid_overlay.c` | Top-level Pause menu `Turbo Fire` dialog (live badge, Turbo A/B, 5 speeds, context-aware `GAME / TIME`, `Disable All`) + unified live `Cheat Codes` dialog (active `x/y` badge, `Disable All`, instant apply for FC & CPS1). |
| `Core/Src/porting/odroid_settings.c`, `Core/Inc/retro-go/rg_i18n.h` | Persistent Flash config v9 adding `turbo_interval`, `fc_gametime_mode`, `cps1_gametime_mode`. |
| `Core/Src/porting/lib/lzma/lzma.c` | Updated `lzma_prop_data` to `{0x5d, 0x00, 0x00, 0x02, 0x00}` (128 KB dictionary; `LzmaDecode` decodes directly into destination buffer with 0 extra heap). |
| `Core/Src/porting/nes_fceu/main_nes_fceu.c` | FC frontend: 128 KB LZMA unpack, `update_cheats_nes_fceu()` live reload, `GAME`/`TIME` hold-turbo A/B mapping, `Power Mode` (224 MHz VOS1), `Perf HUD`. |
| `Core/Src/porting/cps1/main_cps1.c` | CPS1 frontend: XIP `.cps1x` launch, display mode cycling (`Fit 6:5`, `Crop 1:1`, `Tate 90`, `Yoko`), live `update_cheats_cps1()`, mute-skip audio synthesis, `Perf HUD`, 32 KB streaming Flash SaveState. |
| `cps1_core/cps1_xip_format.h` | 256-byte `.cps1x` header + inline decoders: Nibble-RLE, **DP-LZ128 v2 + 1/2/3bpp tile decoder**, and **LZSS4K** (`cps1_lzss4k_decode()`). |
| `cps1_core/cpu/m68k_tcm/` | Custom EA-folded `C68K-TCM` (384 computed-goto handlers in `.itcm_emu`). Note: Cyclone (ARMv4/ARM-mode ASM) is incompatible with Cortex-M7 Thumb-2. |
| `cps1_core/cpu/cz80_lean/` | Lean Z80 core supporting Kabuki split opcode/data ROMs. |
| `cps1_core/machine/cps1_video.c` | 16-scanline DTCM RGB565 strip renderer + incremental palette update (`cps1_pal_dirty_all`) + 2-way set-associative AXI SRAM tile cache (~98.7%–99.7% hit rate). |
| `cps1_core/machine/cps1_machine.c` | CPS1/QSound bus, CPS-B hardware multiplier/registers, boot-time LZSS4K Z80 unpack, live 68K WRAM cheat engine (`ADDR:VAL` + `+` multi-write), **SaveState v3 (LZSS4K + RLE, ~8–16 KB)**. |
| `cps1_core/machine/cps1_eeprom.c` | 93C46 128-byte serial EEPROM emulation (QSound boards / `pang3`). |
| `cps1_core/sound/` | Native mono `ym2151_mono.c` (with compacted 6.5 KB `ym2151_luts.h`, saved 42.5 KB), `okim6295_mono.c`, and `qsound_mono.c` (24 kHz mono + **O(1) 4-bit block-float 33 B / 64 samples**). |
| `tools/cps1_packer/` | Offline packer (`cps1_pack.c`, `Makefile`, `rominfo.cps1`, `test_packer.c`). `--hd` mode produces high-density `.cps1x` with mandatory bit-exact round-trip verification. |
| `tools/import_fbneo_cheats.py` | Converts FBNeo/MAME CPS1 `.ini`/`.cht` cheats into Retro-Go `.cht` (`ADDR:VAL,Desc`). |
| `linux/Makefile.cps1`, `linux/cps1/main.c` | Fast Linux host test harness exercising exact `cps1_core/` code (synthetic ROM, Tier-1 vs Tier-2 pixel equivalence, SaveState round-trip, live cheats, QSound/EEPROM, ~8,500 FPS benchmark). |

---

## 3. Verified Memory & Flash Budgets (16 MB Active Build)

Measured via `./scripts/size.sh build/gw_retro_go.elf` on commit `a74c7d4` (`dino` + `wof` + 16 FC games):

| Region | Used | Capacity | Free | Notes |
| :--- | ---: | ---: | ---: | :--- |
| **`itcm_cps1`** (0-wait ITCM) | `63,280 B` | `65,536 B` | `2,256 B` | Entire M68K + Z80 + DP-LZ128 Blitter fits in ITCM! Watch this 2.2 KB headroom when adding `.itcm_emu` code. |
| **`dtcram`** (0-wait DTCM) | `127,328 B` | `131,072 B` | `3,744 B` | Core BSS/data + stack + heap + CPS1 palette & 16-line strip. |
| **`ram_uc`** (AXI Uncached) | `307,200 B` | `307,200 B` | `0 B` | LTDC double 320×240 RGB565 framebuffers. |
| **`ram_emu_cps1`** (AXI Cached) | `359,328 B` | `741,376 B` | `382,048 B` | Free 373 KB dynamically hosts Z80 unpacked ROM + 2-way Tile Cache. |
| **`ram_emu_nes_fceu`** (AXI Cached) | `174,208 B` | `741,376 B` | `567,168 B` | Hosts unpacked NES ROM (max 512 KB e.g. TMNT III fits cleanly). |
| **`ahbram`** / **`sram4`** | `3,840 B` / `0 B` | `131,072 B` / `32,768 B` | `127 KB` / `32 KB` | Unclaimed D2/D3 SRAM available for future audio/scratch buffers! |
| **`flash`** (Internal Bank 2) | `254,484 B` | `262,144 B` | `7,660 B` | `.isr_vector` @ `0x08100000`, `.text`, `.rodata`, `.data`, `.overlay_cps1_itcm`. |
| **`extflash`** (OSPI @ +4 MB) | `12,186,172 B` | `12,189,696 B` | `3,524 B` | `0x90400000..0x90F9F23C`. Extremely tight on 16 MB; ~814 KB free on 64 MB build with 16 CPS1 + 69 FC games. |
| **`saveflash`** (OSPI Saves) | `389,120 B` | `389,120 B` | `0 B` | `0x90FA0000..0x90FFEFFF`: 18 independent save slots (`2 × 32 KB` CPS1 + 16 FC). |

### Local ROM Directories (Ignored by Git — Never Commit!)
- `roms/cps1/` & `roms/nes/`: Active 16 MB set (`dino`, `wof` + 16 user-selected FC ROMs + `.cht` + `roms/roms.json`).
- `roms_64mb_stash/`: Safely stashed remainder (14 other CPS1 games + 53 other FC games + `.cht`) for future 64 MB chip upgrade.

---

## 4. Key Engineering Details & Design Decisions

### A. CPS1 High-Density Codecs (`cps1_pack --hd`)
To fit 16 CPS1 + 69 FC games into 64 MB (and `dino` + `wof` + 16 FC into 16 MB) with zero visual loss:
1. **DP-LZ128 v2 + 1/2/3bpp Tile Codec** (`CPS1X_FLAG_TIER2_LZ`): Shortest-path DP LZSS per deduplicated 128-byte 4bpp tile with 1-byte short matches (`dist = 1, 2, 4, 8, 16`) plus automatic 1/2/3bpp local-palette packing when smaller. Packer enforces a 100% bit-exact decode round-trip check on every tile.
2. **O(1) 4-bit Block-Float QSound** (`CPS1X_FLAG_QSOUND_4BIT`): Encodes every 64 signed 8-bit PCM samples as `33 bytes` (`1B scale + 32B packed signed nibbles`) using offline MSE-optimal scale search (`2048 KB -> 1056 KB` per game). Decodes any random sample in O(1) with 0 extra RAM and halves OSPI audio fetch bandwidth.
3. **LZSS4K Z80 Boot Compression** (`CPS1X_FLAG_CPU2_LZSS`): Compresses `cpu2` and Kabuki `cpu2_op`, unpacked once into AXI SRAM at game init (<1 ms, 0 runtime cost).
4. **No Flash `pen_mask`** (`CPS1X_FLAG_NO_PENMASK`) + 4 KB CPU1 trailing trim.
5. **SaveState v3 (LZSS4K + RLE)**: Streaming 256-byte chunked writer compressing 256 KB of RAM/GFXRAM + state into `8.2–16.3 KB` (`dino = 16.0 KB`, `wof = 14.0 KB`), cutting CPS1 save slots from `288 KB` to `32 KB`.

### B. Unified NJEMU-Style Turbo Fire & Live Cheats
- **Turbo Speeds** (`Core/Src/porting/common.c` & `odroid_overlay.c`):
  - `0`: `24Hz (Fast)` — 5-frame bitmask `1,1,0,1,0` (`0x0B`, period 5) -> 24 Hz on 60 FPS games, 12 Hz on 30 FPS games (NEVER phase-locks!).
  - `1`: `20Hz` — `1,1,0` (period 3, coprime to 2).
  - `2`: `15Hz (2f)` (default) — `1,1,0,0` (period 4 -> 15 Hz on BOTH 60 FPS and 30 FPS games).
  - `3`: `10Hz (3f)` — `1,1,1,0,0,0` (period 6).
  - `4`: `6Hz (5f)` — 5f on / 5f off (period 10).
  - **Rising-edge phase reset**: Freshly pressing a turbo button resets `common_turbo_frame = 0`, guaranteeing `>= 2` consecutive ON frames on every speed so short taps and simultaneous `A+B` jumps never get swallowed.
- **Zelda `GAME / TIME` Physical Buttons**:
  - **FC** (`fc_gametime_mode`): `1` (default) = `GAME` hold Turbo-A, `TIME` hold Turbo-B (`START`/`SELECT` stay on bottom keys); `0` = `Start/Sel` mirror.
  - **CPS1** (`cps1_gametime_mode`): `0` (`Auto+T-A`, default: `GAME` = Btn3 on 3-btn games else 1-button `A+B` Mega Crash; `TIME` = hold Turbo-A), `1` (`AB+T-A`), `2` (`B3+T-A`), `3` (`Turbo A/B`).

---

## 5. Hardware-Verified Bugs Fixed & Critical Gotchas (DO NOT REGRESS!)

1. **CRITICAL — Linker & `objcopy` `.overlay_cps1_itcm` Placement**
   - In `STM32H7B0VBTx_FLASH.ld`, `.overlay_cps1_itcm` MUST be placed **AFTER `.data`** (never before `.isr_vector`!) so `.isr_vector` stays at `0x08100000`.
   - In `Makefile`, `-j .overlay_cps1_itcm` MUST be in `gw_retro_go_intflash.bin` and **NOT** in `gw_retro_go_extflash.bin` (otherwise `objcopy` creates a 2.2 GB sparse gap between `0x0812xxxx` and `0x90400000`!).
   - **Rule**: ALWAYS inspect `ls -l build/gw_retro_go*.bin`, `arm-none-eabi-objdump -h build/gw_retro_go.elf`, and `hexdump -C -n 16 build/gw_retro_go_intflash.bin` (first 8 bytes = `0x20020000` SP + `0x081xxxxx` Reset_Handler) before flashing!
2. **CRITICAL — `c68k.c` `#include "c68k_op.c"` Make Dependency Trap**
   - Currently, modifying `c68k_op.c` / `c68kmacro.h` / `c68k_optbl.h` does NOT always trigger recompilation of `build/cps1/c68k.o` under the existing `Makefile.common` rules.
   - **Workaround today**: Always run `rm -f build/cps1/c68k.o` before `make` after editing any file in `cps1_core/cpu/m68k_tcm/` (and see Section 7 #1 to fix permanently in `Makefile.common`).
3. **Fixed — `wof` Hardware Crash `ILLEGAL INST. 00011154`**
   - Root cause: All 8 16-bit memory shift/rotate handlers in `cps1_core/cpu/m68k_tcm/c68k_op.c` (`asl/asr/lsl/lsr/rol/ror/roxl/roxr_16_m`) had hardcoded `adr = AY; ... RET(12)` instead of `EA_M(16, Y) ... RET(8)`, skipping displacement extension words (e.g. `ASR.W $0040(A0)` at `0x01114c` in `wof`). All 8 are fixed and verified; audited all 384 handlers for similar single-mode EA folding bugs (0 remaining).
4. **Fixed — 30 FPS NES Games (`Double Dragon II` & `III`) Dead A/B Under 30 Hz Turbo**
   - Root cause: Technos's NES engine polls `$4016` only on every 2nd frame (30 Hz). Pure `1f ON / 1f OFF` (`period = 2`) phase-locks and makes A/B 100% unresponsive when aligned with the OFF parity. Keep ALL turbo modes free of period-2 lockstep (`>=2` consecutive ON frames + rising-edge reset).
5. **Fixed — Pure-White `0xFFFF` Palette Bug & M68K/Z80 SaveState Parity**
   - `cps1_video.c`: Use explicit `cps1_pal_dirty_all` flag instead of `memset(cps1_old_pal, 0xff, ...)`.
   - `cps1_machine.c`: Restore M68K `SR` BEFORE `A[7]`/`USP` and include `CZ80.ExtraCycles` in SaveState v3.
6. **Hardware SWD Quirk — Do NOT Manually Call `gnwmanager disable-debug` After Boot**
   - `rg_main.c` already enables `DBGMCU_CR_DBG_SLEEPCD` while Retro-Go is awake (so SWD connects during `__WFI()`) and automatically clears `DBGMCU->CR = 0` inside `sleep_hook_callback()` on sleep. Calling `gnwmanager disable-debug` while Retro-Go is running breaks subsequent SWD connections until the device sleeps/wakes back into Retro-Go! (If SWD ever refuses to attach while voltage reads `~3.14V`, wake the console into Retro-Go via `LEFT+POWER` or press POWER off then POWER on once.)

---

## 6. Build, Test & Flash Playbook

### Toolchain & Host Environment (Current Dev Machine)
- ARM GCC 14.3: `export GCC_PATH=/home/star/.local/toolchains/arm-gnu-toolchain-14.3.rel1-x86_64-arm-none-eabi/bin`
- Flasher: `/home/star/.local/bin/gnwmanager` (`0.25.3`, uses system `/usr/bin/openocd` `0.12.0+dev`)

### A. Host Unit & Regression Tests (Run Before Every Firmware Build!)
```bash
# 1. Build CPS1 packer & run synthetic + Tier-2 + SaveState + Cheat + QSound + EEPROM suite (~8,500 FPS)
make -C linux -f Makefile.cps1 clean test

# 2. Pack a CPS1 ROM (.zip -> .cps1x) in high-density mode (verifies bit-exact round-trip automatically)
make -C tools/cps1_packer
./tools/cps1_packer/cps1_pack --hd roms/cps1/dino.zip roms/cps1/dino.cps1x
```

### B. Build Firmware (16 MB Active Dual-Boot vs 64 MB Future Upgrade)
```bash
# Active 16 MB dual-boot build (Bank 2 + 4 MB Zelda offset):
make -j$(nproc) \
  GCC_PATH="$GCC_PATH" \
  GNW_TARGET=zelda EXTFLASH_SIZE_MB=16 INTFLASH_BANK=2 \
  EXTFLASH_OFFSET=4194304 CHEAT_CODES=1 CHECK_DIRTY_SUBMODULE=0 \
  build/gw_retro_go_intflash.bin build/gw_retro_go_extflash.bin

# Mandatory pre-flash sanity checks:
ls -l build/gw_retro_go*.bin
"$GCC_PATH/arm-none-eabi-objdump" -h build/gw_retro_go.elf | grep -E "isr_vector|\.text|\.data|overlay|extflash|saveflash"
hexdump -C -n 16 build/gw_retro_go_intflash.bin   # MUST start with 00 00 02 20 xx xx 11 08
GCC_PATH="$GCC_PATH" ./scripts/size.sh build/gw_retro_go.elf
GCC_PATH="$GCC_PATH" ./scripts/extflash_size.sh build/gw_retro_go.elf
```
*(For a future **64 MB** Flash chip upgrade: move stashed ROMs back from `roms_64mb_stash/` into `roms/cps1/` & `roms/nes/`, optionally raise `SAVE_SIZES["cps1"]` back to `64 * 1024` in `parse_roms.py`, and build with `EXTFLASH_SIZE_MB=64`.)*

### C. Safe Dual-Boot Flashing (Preserves Bank 1 & First 4 MB Stock Zelda!)
`gnwmanager` hashes every 256 KB packet and skips unchanged external flash packets automatically (~10 s for code-only updates, ~3.5 min for a full 11.6 MB write):
```bash
/home/star/.local/bin/gnwmanager info  # Confirm ZELDA, 16.0 MB, UNLOCKED

/home/star/.local/bin/gnwmanager --verbosity info \
  flash 0x08100000 build/gw_retro_go_intflash.bin \
  -- flash ext build/gw_retro_go_extflash.bin --offset=4194304 \
  -- start 0x08100000
```

---

## 7. Prioritized Roadmap for Next Coding Agent

1. **Build System Hygiene (Quick Win, High Safety)**
   - Fix `Makefile.common` so `build/cps1/c68k.o` explicitly depends on `cps1_core/cpu/m68k_tcm/{c68k_op.c,c68kmacro.h,c68k_optbl.h,c68k_handlers.inc}` (and `cz80.o` on `cz80_op*.c` / `cz80macro.h`), eliminating stale-object traps.
   - Add automated host regression tests in `linux/cps1/main.c` covering all 8 `*_16_m` shift/rotate EA modes (`d16(An)`, `(An)+`, `-(An)`, `d8(An,Xn)`, `xxx.W`, `xxx.L`) and `test_lzma` 128 KB dictionary verification.
2. **CPS1 Real-Hardware Performance Profiling & Tuning**
   - Use `Perf HUD` (`main_cps1.c`) + DWT cycle counter on real hardware to profile `dino` & `wof` worst-case scenes (heavy sprite/scroll scenes): break down M68K vs Z80 vs QSound vs Video Blitter vs Tile Cache miss cycles.
   - Explore placing hot `cps1_video.c` strip blitter / QSound mixer buffers into unused `SRAM4` (32 KB free) or `AHBRAM` (127 KB free) if DTCM/AXI contention appears.
   - Consider optional CPS1 audio quality / Z80 cycle-budget toggle in Pause menu for extra battery life or zero frameskip in peak arcade action.
3. **FC (`fceumm-go`) Polish**
   - Call `FCEUI_DisableFourScore(1)` during `app_main_nes_fceu()` init in `Core/Src/porting/nes_fceu/main_nes_fceu.c` (matches libretro standard default for 1P/2P games so games checking Four Score signature bits don't misdetect an adapter).
   - Expose per-ROM or default palette / overscan persistence if desired.
4. **NJEMU-Grade UX Enhancements**
   - **Per-game settings** (e.g., per-game CPS1 display mode `Fit 6:5` vs `Crop 1:1`, per-game Turbo A/B defaults, CPS1 DIP switch editor for difficulty/lives/free-play).
   - **CPS1 2P / Character Select convenience**: optional quick-switch P1/P2 input toggle in Pause menu (useful for selecting P2-only characters in beat-'em-ups) and configurable combo macro buttons (`A+B` / `A+B+C`).
5. **64 MB Flash Upgrade Readiness**
   - Once the user upgrades the hardware chip to 64 MB, restore `roms_64mb_stash/` (all 16 CPS1 + 69 FC games + 332 cheats already verified at 59.6 MB / 60.4 MB with 814 KB free!) and test raster-IRQ / vertical-TATE games (`1941`, `varth`, `mercs`, `forgottn` dial mode, `sf2ce`, `punisher`) on real hardware.
