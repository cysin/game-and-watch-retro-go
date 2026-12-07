# Coding Agent Handoff — Game & Watch Zelda (`zelda-fc-cps1`)

> **Branch**: `zelda-fc-cps1` (base commit: `50c6334`)  
> **Target Device**: Nintendo Game & Watch: The Legend of Zelda (`STM32H7B0VBT6`, ARM Cortex-M7, stock max 280 MHz)  
> **Scope**: Dual-emulator custom firmware retaining **only FC (`fceumm-go` + local `fast_core/` acceleration) + custom zero-wait CPS1**, preserving Stock Zelda dual-boot in Bank 1 + external Flash `0x00000000..0x003FFFFF` (4.00 MB).  
> **Current Status**: **Verified running on real hardware** (16 MB Flash build: `dino` + `wof` + 16 FC games, 5-tier Multi-VOS DVFS, zero-decode mute + full audio HW/PLL2 shutdown, OSPI Auto-Standby, CSleep `*LPENR` gating, Normal Non-Cacheable LCD framebuffer MPU, FC zero-wait ITCM/DTCM `fast_core`, unified `Perf HUD`, QSound audio, Save/Load, Live Cheats, NJEMU-style Turbo Fire). Ready for further optimization and feature work.

---

## 1. Hardware & Dual-Boot Invariants (READ FIRST!)

| Parameter | Verified Real Hardware Value | Critical Rules / Notes |
| :--- | :--- | :--- |
| **MCU** | `STM32H7B0VBT6` (Cortex-M7, Thumb-2 only) | Strict datasheet VOS limits (`oc_level = 0`): **P0 64M (HSI VOS3, PLL1 OFF)** / **P1 88M (VOS3)** / **P2 160M (VOS2)** / **P3 224M (VOS1)** / **P4 280M (VOS0)**. Do NOT rely on CPU overclocking. |
| **Internal Flash** | Dual 256 KB banks (`BIG_BANK=1`) | **Bank 1 (`0x08000000..0x0803FFFF`) = Stock Zelda dual-boot patch — NEVER ERASE OR OVERWRITE!** Retro-Go lives exclusively in **Bank 2 (`0x08100000..0x0813FFFF`)**. |
| **External OSPI Flash** | **16.0 MB** Macronix `MX25U12832F/MX25U12835F` (`JEDEC 0x3825C2`, rated 104–133 MHz) | **Offset `0x00000000..0x003FFFFF` (4.00 MB) = Stock Zelda — NEVER TOUCH!** Retro-Go starts at `EXTFLASH_OFFSET=4194304` (`0x90400000`). Usable space = **12.00 MB** (`16 MB` chip) or **60.00 MB** (future `64 MB` chip upgrade). |
| **OSPI Bus Clock & Standby** | Dynamic by tier (`64` / `80` / `89.6` / `93.33 MHz`) + **Auto-Standby (`TimeOutPeriod = 512`)** | +45.8% XIP peak throughput vs stock 64 MHz with 0% CPU OC; Macronix `nCS` auto-releases HIGH (~15 µA standby) during `__WFI()` and menus without breaking mid-frame CPS1 bursts. Fallback `EXTFLASH_SAFE_64MHZ=1` exists in `Core/Src/main.c`. |
| **Display & MPU** | 320×240 RGB565 LTDC (double buffered in 300 KB `RAM_UC` @ `0x24000000`) | MPU regions 3–6 configured as **Normal Non-Cacheable (`MPU_TEX_LEVEL1`, `C=0`, `B=0`)** for posted AXI burst writes with 0 D-cache pollution; `lcd_swap()` issues `__DSB()` before LTDC reload. |
| **Audio HW** | Single mono speaker via SAI1 DMA (`AHBRAM`) + MAX98357A (`PE3`) | **Fully powered down when muted or in menus**: `PE3` LOW, SAI1 DMA stopped, `SAI1`/`DMA1` gated, `PLL2` OFF, audio `*LPENR` cleared, LTDC `PLL3FRACN` centered. |
| **Debug Probe** | ST-Link V2 (`0483:3748`), SWD 3-wire (`SWCLK`, `SWDIO`, `GND`) | Host udev rule `/etc/udev/rules.d/49-stlinkv2.rules` allows non-root `gnwmanager` / `openocd`. |
| **Dual-Boot Hotkey** | Hold `LEFT` + press `POWER` | Switches between Stock Zelda (Bank 1) and Retro-Go (Bank 2). |

---

## 2. Repository Architecture & File Map

All non-FC/CPS1 emulators and 9 unused submodules were pruned. Only `fceumm-go` remains as a **100% clean, unmodified git submodule** (all FC hot-path overrides live locally in `Core/Src/porting/nes_fceu/fast_core/`).

| Path | Responsibility |
| :--- | :--- |
| `STM32H7B0VBTx_FLASH.ld` | Custom linker script: 64 KB ITCM (mutually exclusive `.overlay_cps1_itcm` in Bank 2 & `.overlay_nes_fceu_itcm` in ExtFlash), 128 KB DTCM (mutually exclusive `._dtcm_emu` CPS1 & `._dtcm_emu_nes` FC overlay — 0 extra DTCM), 300 KB `RAM_UC`, 724 KB mutually exclusive `RAM_EMU`, 128 KB `AHBRAM`, 32 KB `SRAM4`, Bank 2 `FLASH`, `EXTFLASH` with `EXTFLASH_OFFSET` subtracted accurately. |
| `Makefile` & `Makefile.common` | Build rules (`OPT ?= -Os` globally; CPS1 core `-O3 -fomit-frame-pointer -DTARGET_GNW`; FC hot files `fceu-sound/fceu/fceu-cart/filter` at `-O3`, `x6502/ppu/main_nes_fceu` at `-O2`, cold NES mappers at `-Os`). Routes `x6502.c`, `ppu.c`, `fceu.c`, `fceu-sound.c` to `Core/Src/porting/nes_fceu/fast_core/`. `objcopy` extracts `.overlay_cps1_itcm` into `intflash.bin` and `.overlay_nes_fceu_itcm` into `extflash.bin`. |
| `parse_roms.py` | Packs `roms/nes/` (128 KB-dict extreme LZMA) and `roms/cps1/` (`.cps1x` raw XIP, 32 KB save slots), parses `.cht` cheats and `roms/roms.json` display names, emits `Core/Src/retro-go/{nes,cps1}_roms.c` & `build/saveflash.ld`. |
| `Core/Src/main.c`, `Core/Inc/main.h` | 5-tier Multi-VOS DVFS (`power_set_tier()`, `P0 64M`..`P4 280M`), Normal Non-Cacheable `RAM_UC` MPU (`TEX=1`), `SPI2` permanent DeInit+gate after `lcd_init()`, `ADC1` decoupled from `PLL2` (`CLKP/4 = 16 MHz`), `PE3` default LOW, unused `AHBSRAM2` disabled, CSleep `*LPENR` clock gating (`power_configure_csleep_gating()`, `power_set_audio_csleep_clocks()`), `TIM1` 1 Hz wakeup removed. |
| `Core/Src/gw_flash.c` | OSPI Memory-Mapped Auto-Standby (`TimeOutActivation = ENABLE`, `TimeOutPeriod = 512`, ~5.5 µs @ 93 MHz). |
| `Core/Src/gw_lcd.c` | LTDC driver + `__DSB()` barrier in `lcd_swap()` for Normal Non-Cacheable `RAM_UC`. |
| `Core/Src/bq24072.c`, `Core/Inc/bq24072.h` | On-demand 10 s LSE RTC (`uptime_get()`) battery polling (`bq24072_poll_if_due()` invoked from thread-mode `wdog_refresh()`) with `ADC12` clock & `ADC12LPEN` gated outside conversion. |
| `Core/Src/gw_audio.c`, `Core/Inc/gw_audio.h`, `Core/Src/porting/odroid_audio.c` | Exact 0.00%-error `24,000 Hz` SAI/PLL2 preset; `audio_power_down()` / `audio_power_up()` (turns `PLL2` OFF, gates `SAI1`/`DMA1`, pulls `PE3` LOW, restores `PLL3FRACN` center, preserves `SAI1_client` refcount); `audio_set_menu_pause(bool)`; `audio_set_configured_frequency()` runtime 24kHz↔48kHz switching. |
| `Core/Src/retro-go/rg_main.c` | Main menu drops to `P0_64M (VOS3, PLL1 OFF)` with audio HW OFF, dirty-flag + 1 Hz clock repaint + `lcd_wait_for_vblank()` (`__WFI()`), Auto-Dim wakeup; automatic `DBGMCU->CR` management (`DBG_SLEEPCD` awake, `0` on sleep). |
| `Core/Src/retro-go/rg_emulators.c` | Boosts to `P4_280M` for fast load, gates menu peripherals (`JPEG`/`DMA2D`), clears shared `._dtcm_emu` overlay, loads `.overlay_nes_fceu_itcm` / `.overlay_cps1_itcm` -> ITCM and AXI overlays -> `RAM_EMU` with cache clean/invalidate + `DSB`/`ISB`. |
| `Core/Src/porting/common.c`, `Core/Inc/porting/common.h` | VBlank Auto-DVFS governor (`common_emu_dvfs_reset/update`, Q3 fixed-point EMA), accurate `cpumon` WFI% sampling (`common_cpumon_get_wfi_pct()`), seamless LTDC VBlank vs SAI DMA pacing in `common_emu_sound_sync()`, Auto-Dim + In-Game Auto-Sleep (`common_power_check_idle()`), NJEMU-style phase-safe Turbo Fire. |
| `Core/Src/porting/odroid_display.c`, `Core/Inc/odroid/odroid_display.h` | Smooth Auto-Dim (`odroid_display_set_dimmed()` / `odroid_display_is_dimmed()`) dimming to level 0 without overwriting user's saved brightness. |
| `Core/Src/porting/odroid_overlay.c` | Pause menu drops to `P0_64M` + `audio_set_menu_pause(true)` + dirty-flag repaint; top-level `Turbo Fire`, live `Cheat Codes`, and power settings (`Auto Dim`, `Game Sleep`) menus. |
| `Core/Src/porting/odroid_settings.c`, `Core/Inc/retro-go/rg_i18n.h` | Persistent Flash config **v10**: `turbo_interval`, `fc_gametime_mode`, `cps1_gametime_mode`, `power_profile` (`0=Auto Eco`), `fc_audio_rate` (`0=24kHz Eco`), `cps1_z80_mute_skip` (`1=On`), `auto_dim_mode` (`2=60s`), `ingame_sleep_mode` (`1=5m`). |
| `Core/Src/porting/nes_fceu/main_nes_fceu.c` | FC frontend: 128 KB LZMA unpack, `24kHz Eco` default (runtime `24kHz`/`48kHz` toggle), true zero-decode mute (`FCEUI_Sound(0)` + direct `FCEUPPU_Loop`), direct 32-bit `mix50_565` blitters in ITCM, unified `Perf HUD` (sampled before HUD draw), `GAME`/`TIME` hold-turbo A/B, live cheats. |
| `Core/Src/porting/nes_fceu/fast_core/` | Local bit-exact hot overrides (`x6502.c`, `ppu.c`, `pputile.h`, `fceu.c`, `fceu-sound.c`) delivering **+73% to +92% FC core speedup** without dirtying `fceumm-go` submodule. |
| `Core/Src/porting/cps1/main_cps1.c` | CPS1 frontend: XIP `.cps1x` launch, `Mute Z80 Skip` toggle, Auto-DVFS (`P1..P4`), unified `Perf HUD` (sampled before HUD draw), display modes (`Fit 6:5`, `Crop 1:1`, `Tate 90`, `Yoko`), live cheats, 32 KB streaming Flash SaveState. |
| `cps1_core/` | Custom zero-wait CPS1 emulator: EA-folded `C68K-TCM`, lean `CZ80` (with safe mute-skip after frame 30), 16-line DTCM strip renderer + 2-way tile cache, DP-LZ128 v2 + 1/2/3bpp tiles, 4-bit block-float QSound, YM2151/OKI6295 mono, 93C46 EEPROM, SaveState v3. |
| `tools/cps1_packer/`, `tools/import_fbneo_cheats.py`, `linux/` | Offline `--hd` `.cps1x` packer with mandatory bit-exact verify, FBNeo cheat importer, and Linux host test harness (`make -C linux -f Makefile.cps1 clean test`, ~8,175 FPS). |

---

## 3. Verified Memory & Flash Budgets (16 MB Active Build)

Measured via `GCC_PATH="$GCC_PATH" ./scripts/size.sh build/gw_retro_go.elf` (`dino` + `wof` + 16 FC games):

| Region | Used | Capacity | Free | Notes |
| :--- | ---: | ---: | ---: | :--- |
| **`itcm_cps1`** (0-wait ITCM) | `63,280 B` | `65,536 B` | `2,256 B` | Entire M68K + Z80 + DP-LZ128 Blitter in ITCM (loaded from Bank 2). Watch 2.2 KB headroom! |
| **`itcm_nes`** (0-wait ITCM) | `45,352 B` | `65,536 B` | `20,184 B` | `x6502` (+`CycTable`), `ppu`, `fceu-sound`, `fceu`, `fceu-cart`, `filter`, `input`, `datalatch`, `mmc1`, `mmc3`, `_blit.0` (loaded from ExtFlash). |
| **`dtcram`** (0-wait DTCM) | `127,392 B` | `131,072 B` | `3,680 B` | Shared 19.9 KB `._dtcm_emu` overlay hosts CPS1 (`19,888 B`) OR FC (`._dtcm_emu_nes` = `12,128 B`, 0 extra DTCM!). |
| **`ram_uc`** (AXI Normal NC) | `307,200 B` | `307,200 B` | `0 B` | LTDC double 320×240 RGB565 framebuffers (`MPU_TEX_LEVEL1`, `C=0`, `B=0`). |
| **`ram_emu_cps1`** (AXI Cached) | `360,000 B` | `741,376 B` | `381,376 B` | Free 372 KB dynamically hosts Z80 unpacked ROM + 2-way Tile Cache. |
| **`ram_emu_nes_fceu`** (AXI Cached) | `115,732 B` | `741,376 B` | `625,644 B` | Hosts unpacked NES ROM (611 KB free; max 512 KB NES ROMs fit cleanly). |
| **`ahbram`** / **`sram4`** | `3,840 B` / `0 B` | `131,072 B` / `32,768 B` | `127 KB` / `32 KB` | `AHBSRAM2` (upper 64 KB of `0x30010000`) clock-gated OFF for power savings. |
| **`flash`** (Internal Bank 2) | `258,188 B` | `262,144 B` | `3,956 B` | `.isr_vector` @ `0x08100000`, `.text`, `.rodata`, `.data`, `.overlay_cps1_itcm`. |
| **`extflash`** (OSPI @ +4 MB) | `12,185,944 B` | `12,189,696 B` | `3,752 B` | `0x90400000..0x90F9F158`. Tight on 16 MB; ~814 KB free on 64 MB build with 16 CPS1 + 69 FC games. |
| **`saveflash`** (OSPI Saves) | `389,120 B` | `389,120 B` | `0 B` | `0x90FA0000..0x90FFEFFF`: 18 independent save slots (`2 × 32 KB` CPS1 + 16 FC). |

### Local ROM Directories (Ignored by Git — Never Commit!)
- `roms/cps1/` & `roms/nes/`: Active 16 MB set (`dino`, `wof` + 16 user-selected FC ROMs + `.cht` + `roms/roms.json`).
- `roms_64mb_stash/`: Safely stashed remainder (14 other CPS1 games + 53 other FC games + `.cht`) for future 64 MB chip upgrade.

---

## 4. Key Engineering Details & Design Decisions

### A. 5-Layer Battery & Power Optimization Architecture (Hardware-Verified)
1. **5-Tier Multi-VOS DVFS (`Core/Src/main.c` + `common.c`)**:
   - Tiers strictly match `STM32H7B0` (`RM0455` / `DS13196`) wait states & VCO specs:
     - `P0`: **64 MHz HSI, VOS3 (~1.0V), PLL1 OFF**, OSPI 64M CLKP, 2 WS (Main Menu & Pause Menu!)
     - `P1`: **88 MHz, VOS3 (~1.0V)**, VCO 352M (`PLLM=16, PLLN=88, PLLP=4`), OSPI 64M CLKP, 3 WS
     - `P2`: **160 MHz, VOS2 (~1.1V)**, VCO 320M (`PLLN=80, PLLP=2, PLLQ=4`), OSPI 80M, 4 WS
     - `P3`: **224 MHz, VOS1 (~1.2V)**, VCO 448M (`PLLN=112, PLLP=2, PLLQ=5`), OSPI 89.6M, 5 WS
     - `P4`: **280 MHz, VOS0 (~1.3V)**, VCO 560M (`PLLN=140, PLLP=2, PLLQ=6`), OSPI 93.33M, 6 WS
   - Governor (`common_emu_dvfs_update()`): measures true frame `DWT->CYCCNT` **before** optional Perf HUD draw. `Auto Eco` (`down_pred=85%`, `up_thresh=94%`, `down_frames=30`, `>=97%` or skipped-frame instant 2-tier boost); `Max Batt` (`88%/96%/20f`); `Perf 280M` locks `P4`.
   - **Verified Real-Hardware Operating Points**:
     - Main Menu / Pause Menu: **`64M V3`** (PLL1 OFF, audio HW OFF)
     - FC `Contra (U)` Muted: **`160M V2`** (down from 280M V0!) | With `24k` Audio: **`224M V1`** (`~35-40% WFI`)
     - CPS1 `dino` Title/Select: **`224M V1`** | Gameplay: **`280M V0`** (`~72%` load / `~30% WFI` when muted)
2. **True Zero-Decode Mute & Audio Hardware Shutdown**:
   - `audio_power_down()` pulls `PE3` LOW, calls `HAL_SAI_DMAStop()` (never `DeInit`), gates `SAI1` + `DMA1`, clears audio `*LPENR`, turns **PLL2 OFF**, and restores `PLL3FRACN = GW_LCD_PLL_FRACN_CENTER`. `common_emu_sound_sync()` paces cleanly on LTDC VBlank (`frame_counter`) via `__WFI()`.
   - **FC**: `FCEUI_Sound(0)` sets `DoSQ1..DoPCM = Dummyfunc` and skips `FlushEmulateSound()`/`SexyFilter()`/`update_sound_nes()`. Unmuted defaults to **`24 kHz Eco`** (0.00% PLL2 error, toggleable `24kHz Eco` / `48kHz HQ` at runtime).
   - **CPS1**: `Mute Z80 Skip` (default On) skips `Cz80_Exec` + audio DSP when muted after boot frame 30 (verified 100% pixel-identical on `dino` & `wof` over 1200 frames, `-97.5%` Z80 cycles, clean mid-song unmute resume).
3. **Peripheral, SRAM, OSPI, & Backlight Power Savings**:
   - OSPI Auto-Standby (`TimeOutPeriod = 512`), `SPI2` permanently DeInit + gated after `lcd_init()`, unused `AHBSRAM2` disabled, `TIM1` 1 Hz interrupt replaced by 10 s LSE RTC on-demand `ADC1` polling (`ADC12LPEN` gated), CSleep `*LPENR` configured in `power_configure_csleep_gating()`.
   - Menu dirty-flag + 1 Hz clock repaint (`rg_main.c`, `odroid_overlay.c`), Auto-Dim (`60s` default -> level 0), In-Game Auto-Sleep (`5m` default -> saves state & enters Deep Sleep).

### B. FC (`fast_core/`) Bit-Exact Acceleration Architecture
To keep the `fceumm-go` submodule 100% clean while overcoming `-DFCEU_LOW_RAM` overhead (~3.6M cycles/frame stock -> ~2.0M cycles/frame!), 5 hot files are overridden locally in `Core/Src/porting/nes_fceu/fast_core/`:
1. **2 KB Page Bitmask Fast-Path (`fceu.c`, `x6502.c`)**: `fceu_fast_cartbr_mask` (32-bit mask) + `fceu_fast_ram_{read,write}_ok` rebuilt on `SetReadHandler`/`SetWriteHandler`/`PowerNES`. Inlines 5-cycle `Page[A >> 11][A]` opcode fetch and leaf `RdMemNorm`, cutting `fceu_read` calls on `Contra` from `20,756/frame` to `39/frame` (**532× reduction**) while remaining 100% mapper- and Game-Genie-cheat-safe.
2. **Inline `SoundCPUHook` Fast-Path + Local 6502 Registers (`x6502.c`, `fceu-sound.c`)**: Keeps `PC/A/P` in ARM registers (zero stack spills), puts `fhcnt`/`DMCacc`/`DMCSize`/`DMCHaveDMA`/`overclocked` in DTCM and `CycTable` in ITCM, and only invokes `FCEU_SoundCPUHook_Slow()` on timer/DMA trigger.
3. **Zero-Wait DTCM PPU Pipeline (`ppu.c`, `pputile.h`)**: Renders scanlines in 0-wait DTCM `ppu_linebuf[272]`, uses a 512-byte 2-pixel lookup table `pal_pair[256]`, hoists `pshift`/`atlatch`/nametable row state into registers in `RefreshLine()`, span-clips `RefreshSprites`/`CopySprites`, and fuses grayscale/emphasis into one 64-word DTCM→AXI burst write per scanline.
4. **Direct 32-Bit `mix50_565` Blitters in ITCM (`main_nes_fceu.c`)**: Eliminated `palette_spaced_565`, `CONV()`, `linebuf`, and `memcpy`; writes 32-bit packed pixels directly to Normal Non-Cacheable `RAM_UC` (`_blit.0` in ITCM).
5. **Verified Bit-Exact Speedups (Linux Host 3,000-frame hash check)**:
   - `Contra (U)` MUTE: `6,289 -> 10,893 FPS` (**+73.2%**, `fbHash=CB2AB6C8` identical)
   - `Double Dragon II` MUTE: `7,864 -> 15,122 FPS` (**+92.3%**, `fbHash=C2A09A31` identical)
   - `Life Force (U)` 24k: `5,736 -> 10,096 FPS` (**+76.0%**, `fbHash=F43EB8D2`, `sndHash=1F3E1107` identical)

### C. CPS1 High-Density Codecs (`cps1_pack --hd`) & Unified UX
- **DP-LZ128 v2 + 1/2/3bpp tiles**, **O(1) 4-bit block-float QSound** (`33 B / 64 samples`), **LZSS4K Z80 boot compression**, **SaveState v3 (8–16 KB)**.
- **Unified NJEMU-Style Turbo Fire**: 5 phase-safe speeds (`24/20/15/10/6 Hz`, no period-2 lockstep on 30 FPS NES games, rising-edge phase reset) + context-aware Zelda `GAME / TIME` mapping.
- **Unified Perf HUD**: Both FC and CPS1 report `<SYS> <MHz>M V<vos> C:<busy>% W:<wfi>% <audio>`, refreshed every 8 frames and excluded from DVFS cycle budgets.

---

## 5. Hardware-Verified Bugs Fixed & Critical Gotchas (DO NOT REGRESS!)

1. **CRITICAL — Linker & `objcopy` Overlay Placement**
   - In `STM32H7B0VBTx_FLASH.ld`, `.overlay_cps1_itcm` MUST stay **AFTER `.data`** (so `.isr_vector` stays at `0x08100000`) and ONLY in `gw_retro_go_intflash.bin`. `.overlay_nes_fceu_itcm` stays in `gw_retro_go_extflash.bin`.
   - `._dtcm_emu_nes` overlays `._dtcm_emu` at `__dtcm_emu_start__`; **NEVER** match `.nes_dtcm` inside `._dtcm_emu`, and always zero `__dtcm_emu_start__..__dtcm_emu_end__` in `rg_emulators.c` on `emulator_start()`.
   - **Rule**: ALWAYS inspect `ls -l build/gw_retro_go*.bin`, `arm-none-eabi-objdump -h build/gw_retro_go.elf`, `hexdump -C -n 16 build/gw_retro_go_intflash.bin` (first 8 bytes = `00 00 02 20 xx xx 11 08`), and `./scripts/size.sh` before flashing!
2. **CRITICAL — `audio_power_down()` Must NEVER Call `HAL_SAI_DeInit()`**
   - `HAL_SAI_MspDeInit()` decrements the static `SAI1_client` refcount in `stm32h7xx_hal_msp.c`. Calling `HAL_SAI_DeInit()` in `audio_power_down()` causes refcount underflow when `audio_set_frequency()` later runs `DeInit + Init`. Always stop via `HAL_SAI_DMAStop()` + RCC clock gate + `PLL2` disable only!
3. **CRITICAL — `OSPI TimeOutPeriod = 512` (Do Not Lower to `16`)**
   - `TimeOutPeriod = 16` (~171 ns) prematurely terminates mid-frame sequential CPS1 OSPI XIP bursts (pinning CPS1 at 280M 90%). `512` (~5.5 µs) keeps bursts uninterrupted while still releasing `nCS` HIGH during `__WFI()` and menus.
4. **CRITICAL — `c68k.c` `#include "c68k_op.c"` Make Dependency Trap**
   - Always `rm -f build/cps1/c68k.o` before `make` after editing any file in `cps1_core/cpu/m68k_tcm/` (until explicit deps are added to `Makefile.common`). Note `build/nes_fceu/ppu.o` already has its explicit `fast_core/pputile.h` dependency.
5. **Fixed — `wof` Crash (`*_16_m` shift EA folding)**, **30 FPS NES Turbo (`Double Dragon II/III`)**, **Pure-White `0xFFFF` CPS1 Palette**, **HUD Observer Effect & `W:0%` / `C:93%` Truncation Bugs**.
6. **Hardware SWD Quirk — Never Call `gnwmanager disable-debug`**
   - `rg_main.c` sets `DBGMCU_CR_DBG_SLEEPCD` while awake and clears `DBGMCU->CR = 0` on sleep. If SWD refuses to attach, press `POWER` (or `LEFT+POWER`) to wake into Retro-Go first.

---

## 6. Build, Test & Flash Playbook

### Toolchain & Host Environment
- ARM GCC 14.3: `export GCC_PATH=/home/star/.local/toolchains/arm-gnu-toolchain-14.3.rel1-x86_64-arm-none-eabi/bin`
- Flasher: `/home/star/.local/bin/gnwmanager` (`0.25.3`, uses system `/usr/bin/openocd` `0.12.0+dev`)

### A. Host Unit & Regression Tests (Run Before Every Firmware Build!)
```bash
# 1. CPS1 full end-to-end host regression suite (~8,175 FPS)
make -C linux -f Makefile.cps1 clean test

# 2. Pack a CPS1 ROM (.zip -> .cps1x) in high-density mode
make -C tools/cps1_packer
./tools/cps1_packer/cps1_pack --hd roms/cps1/dino.zip roms/cps1/dino.cps1x
```

### B. Build Firmware (16 MB Active Dual-Boot vs 64 MB Future Upgrade)
```bash
make -j$(nproc) \
  GCC_PATH="$GCC_PATH" \
  GNW_TARGET=zelda EXTFLASH_SIZE_MB=16 INTFLASH_BANK=2 \
  EXTFLASH_OFFSET=4194304 CHEAT_CODES=1 CHECK_DIRTY_SUBMODULE=0 \
  build/gw_retro_go_intflash.bin build/gw_retro_go_extflash.bin

# Mandatory pre-flash sanity checks:
ls -l build/gw_retro_go*.bin
"$GCC_PATH/arm-none-eabi-objdump" -h build/gw_retro_go.elf | grep -E "isr_vector|\.text|\.data|overlay|dtcm_emu|persistent|extflash|saveflash"
hexdump -C -n 16 build/gw_retro_go_intflash.bin   # MUST start with 00 00 02 20 xx xx 11 08
GCC_PATH="$GCC_PATH" ./scripts/size.sh build/gw_retro_go.elf
GCC_PATH="$GCC_PATH" ./scripts/extflash_size.sh build/gw_retro_go.elf
git submodule status                              # MUST show clean fceumm-go
```
*(For a future **64 MB** Flash chip upgrade: move stashed ROMs back from `roms_64mb_stash/` into `roms/cps1/` & `roms/nes/`, optionally raise `SAVE_SIZES["cps1"]` back to `64 * 1024` in `parse_roms.py`, and build with `EXTFLASH_SIZE_MB=64`.)*

### C. Safe Dual-Boot Flashing (Preserves Bank 1 & First 4 MB Stock Zelda!)
Delta flashing skips unchanged 256 KB external flash packets (~13–17 s for code-only updates):
```bash
/home/star/.local/bin/gnwmanager info  # Confirm ZELDA, 16.0 MB, UNLOCKED

/home/star/.local/bin/gnwmanager --verbosity info \
  flash 0x08100000 build/gw_retro_go_intflash.bin \
  -- flash ext build/gw_retro_go_extflash.bin --offset=4194304 \
  -- start 0x08100000
```

---

## 7. Prioritized Roadmap for Next Coding Agent

1. **Build System & Automated Test Hygiene**
   - Add explicit prerequisites in `Makefile.common` for `build/cps1/c68k.o` (`c68k_op.c`, `c68kmacro.h`, `c68k_optbl.h`, `c68k_handlers.inc`) and `build/cps1/cz80.o` (`cz80_op*.c`, `cz80macro.h`).
   - Add automated host tests in `linux/` for `fast_core/` vs stock `fceumm-go` bit-exact parity across UNROM/MMC1/MMC3 and all 8 `*_16_m` shift/rotate EA modes in `linux/cps1/main.c`.
2. **Optional Further Power / Performance Squeeze**
   - **FC Audio @ `160 MHz VOS2`**: `Contra (U)` already runs at `160M V2` when muted and `224M V1` (~60% busy) with `24k` audio; optimizing `fceu-sound.c` `RDoSQLQ`/`RDoTriangleNoisePCMLQ` or `X6502_Run` direct `ops.h` zero-page/branch paths could push even unmuted `Contra` solidly into `160M V2` and lighter FC titles into `88M V3`.
   - **CPS1 Heavy-Scene Profiling**: `dino` runs `224M V1` in menus and `~72% @ 280M V0` muted in gameplay; profiling M68K vs Tile Cache vs Strip Blitter could unlock `224M V1` during calm gameplay stages too (unused `SRAM4` 32 KB is available).
3. **FC (`fceumm-go`) Polish**
   - Call `FCEUI_DisableFourScore(1)` during `app_main_nes_fceu()` init in `Core/Src/porting/nes_fceu/main_nes_fceu.c`.
   - Persist per-ROM or global NES palette & overscan defaults if desired.
4. **NJEMU-Grade UX Enhancements**
   - Per-game settings (CPS1 display mode, Turbo A/B defaults, CPS1 DIP switch editor for difficulty/lives/free-play).
   - CPS1 quick P1/P2 input toggle in Pause menu (for P2-only character selection in beat-'em-ups) and configurable combo macro buttons (`A+B` / `A+B+C`).
5. **64 MB Flash Upgrade Readiness**
   - Once hardware chip is upgraded to 64 MB, restore `roms_64mb_stash/` (16 CPS1 + 69 FC + 332 cheats, ~814 KB free) and verify vertical-TATE / raster-IRQ / dial titles (`1941`, `varth`, `mercs`, `forgottn`, `sf2ce`, `punisher`) on real hardware.
