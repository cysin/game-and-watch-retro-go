# Coding Agent Handoff — Game & Watch Zelda (`zelda-fc-cps1`)

> **Branch**: `zelda-fc-cps1` (NJEMU UX, 8-theme semantic palette, unified NES naming, `fast_core/cheat.c` rewrite, `CONFIGFLASH v11`)  
> **Target Device**: Nintendo Game & Watch: The Legend of Zelda (`STM32H7B0VBT6`, ARM Cortex-M7, stock max 280 MHz)  
> **Scope**: Dual-emulator custom firmware retaining **only NES (`fceumm-go` + local `fast_core/` acceleration, zero-malloc cheat engine & FCEUX surgical backports) + custom zero-wait CPS1**, preserving Stock Zelda dual-boot in Bank 1 + external Flash `0x00000000..0x003FFFFF` (4.00 MB).  
> **Current Status**: **Verified running on real Zelda hardware** (flashed Bank 2 `185,804 B` + ExtFlash `12,141,000 B` @ +4 MB); clean 0-warning 16 MB dual-boot ARM build, `make check-binary`, and full host test suite (`make test`: CPS1 + 5 NES `fast_core` bit-exact parity ROMs + NES cheat engine GG6/GG8/RAM/PAR & 50x toggle stress + `cps1_packer`) ALL PASSING.

---

## 1. Hardware & Dual-Boot Invariants (READ FIRST!)

| Parameter | Verified Real Hardware Value | Critical Rules / Notes |
| :--- | :--- | :--- |
| **MCU** | `STM32H7B0VBT6` (Cortex-M7, Thumb-2 only) | Strict datasheet VOS limits (`0% CPU OC`): **P0 64M (HSI VOS3, PLL1 OFF)** / **P1 88M (VOS3)** / **P2 160M (VOS2)** / **P3 224M (VOS1)** / **P4 280M (VOS0)**. |
| **Internal Flash** | Dual 256 KB banks (`BIG_BANK=1`) | **Bank 1 (`0x08000000..0x0803FFFF`) = Stock Zelda dual-boot patch — NEVER ERASE OR OVERWRITE!** Retro-Go lives exclusively in **Bank 2 (`0x08100000..0x0813FFFF`)**. |
| **External OSPI Flash** | **16.0 MB** Macronix `MX25U12832F/MX25U12835F` (`JEDEC 0x3825C2`, 104–133 MHz) | **Offset `0x00000000..0x003FFFFF` (4.00 MB) = Stock Zelda — NEVER TOUCH!** Retro-Go starts at `EXTFLASH_OFFSET=4194304` (`0x90400000`). Usable space = **12.00 MB** (16 MB chip) or **60.00 MB** (future 64 MB upgrade). |
| **OSPI Bus Clock & Standby** | Dynamic by tier (`64` / `80` / `89.6` / `93.33 MHz`) + **Auto-Standby (`TimeOutPeriod = 512`)** | +45.8% XIP peak throughput vs stock 64 MHz with 0% CPU OC; Macronix `nCS` auto-releases HIGH during `__WFI()` and menus without breaking CPS1 bursts. Fallback `EXTFLASH_SAFE_64MHZ=1` exists in `Core/Src/main.c`. |
| **Display & MPU** | 320×240 RGB565 LTDC (double buffered in 300 KB `RAM_UC` @ `0x24000000`) | MPU regions 3–6 configured as **Normal Non-Cacheable (`MPU_TEX_LEVEL1`, `C=0`, `B=0`)** for posted AXI burst writes with 0 D-cache pollution; `lcd_swap()` issues `__DSB()` before LTDC reload. |
| **Audio HW** | Single mono speaker via SAI1 DMA (`AHBRAM`) + MAX98357A (`PE3`) | **Fully powered down when muted or in menus**: `PE3` LOW, SAI1 DMA stopped, `SAI1`/`DMA1` gated, `PLL2` OFF, audio `*LPENR` cleared, LTDC `PLL3FRACN` centered. |
| **Debug Probe** | ST-Link V2 (`0483:3748`), SWD 3-wire (`SWCLK`, `SWDIO`, `GND`) | Host udev rule `/etc/udev/rules.d/49-stlinkv2.rules` allows non-root `gnwmanager` / `openocd`. |
| **Dual-Boot Hotkey** | Hold `LEFT` + press `POWER` | Switches between Stock Zelda (Bank 1) and Retro-Go (Bank 2). |

---

## 2. Repository Architecture & Modular File Map

All legacy OpenOCD scripts (`flashapp`, `sha256`), Coverflow/JPEG/DMA2D, 16 unused HAL `.c` files, 10 unused i18n languages, 16 unused fonts (~15.4 MB), and ~249 inactive NES mapper compilations were pruned. Only `fceumm-go` remains as a **100% clean, unmodified git submodule** — all NES hot-path overrides, zero-malloc cheat engine, and surgical FCEUX bugfixes live locally in `Core/Src/porting/nes_fceu/fast_core/`.

| Path | Responsibility |
| :--- | :--- |
| `STM32H7B0VBTx_FLASH.ld` | Linker script: 64 KB ITCM (`.overlay_cps1_itcm` in Bank 2, `.overlay_nes_fceu_itcm` in ExtFlash), 128 KB DTCM (`._dtcm_emu` shared with `._dtcm_emu_nes`), 300 KB `RAM_UC`, 724 KB `RAM_EMU`, Bank 2 `FLASH`, `EXTFLASH` (now also hosts `rom_manager.o (.rodata*)` and `.extflash_logo` so Bank 2 scales O(1) with ROM count even on 64 MB builds!). |
| `Makefile` & `Makefile.common` | Clean 2-emulator build (`parse_roms.py` auto-generates `build/nes_boards.mk` so only active mappers compile — ~5.5 s clean ARM build!). Includes `make check-binary` (ELF/vector/size/submodule guard) and `make test` (CPS1 + NES parity/cheat tests + packer). Full `-include $(BUILD_DIR)/*/*.d` header dependency tracking. |
| `Core/Src/gw_power.c`, `Core/Inc/gw_power.h` | Modular 5-tier Multi-VOS DVFS (`P0 64M`..`P4 280M`), CSleep `*LPENR` clock gating, `GW_EnterDeepSleep()`, and dual-boot `gw_reboot_to_bank()`. |
| `Core/Src/gw_flash_stream.c`, `Core/Inc/gw_flash_stream.h` | Shared 256-byte OSPI page-buffered flash stream writer/reader used by CPS1 savestates. |
| `Core/Inc/gw_input.h` | Zelda-native logical button macros (`GW_BTN_SELECT`, `GW_BTN_START`, `GW_BTN_GAME`, `GW_BTN_TIME`, `GW_BTN_PAUSE`) eliminating legacy Mario-era `X`/`Y`/`VOLUME` indirection. |
| `Core/Inc/emu_interface.h`, `Core/Src/retro-go/rg_emulators.c` | Typed `emu_driver_t` vtable (replaces all `strcmp(emu->system_name, ...)`), `<1 µs` XIP savestate magic validation (`"FCS"` / `"CPSS"`), Favorites `*` tab management, 1-tap instant launch (unsaved ROMs) & `B` Game Options card. |
| `Core/Src/retro-go/rg_ui_njemu.c`, `Core/Inc/retro-go/rg_ui_njemu.h` | Direct-to-LTDC NJEMU graphics primitives (0 DTCM scratch buffers), accelerating key-repeat (`180 ms -> 110 ms -> 45 ms`, no `HAL_Delay(50)`), contextual `TIME` Help Overlay, and **NJEMU Flat Multi-Tab In-Game Pause Menu** (`GAME | STATE | INPUT | CFG | DIP | CHT`). |
| `Core/Src/retro-go/gui.c`, `Core/Src/retro-go/rg_main.c` | **NJEMU 3-Zone `320×240` ROM Browser** with **8 curated 12-role semantic UI themes** (default **`Zelda Gold`** + `NJEMU Blue`, `Carbon Dark`, `NES Classic`, `Nord Frost`, `Amber Retro`, `Sakura Dark`, `Forest Olive`), 24 px header (`[NES n] [CPS1 n] [* n]` pills + clock + battery), 196 px 11-row list with 3 px accent strip + multi-color XIP badges (`*` `[S]` `[C]` `[V]` `[Q]`) + scrollbar, 20 px footer hint bar, `PAUSE/SET` 1-tap quick-resume, and `<150 ms` warm return. |
| `Core/Src/porting/odroid_settings.c`, `Core/Inc/odroid/odroid_settings.h` | **CONFIGFLASH v11** (4 KB @ `0x90FFF000`, smooth v10→v11 global migration): packed 20 B/ROM `rom_config_t` (up to 192 ROMs) persisting per-game cheats (32-bit), RTC save timestamp, Favorites `*`, recent play order, per-game `Button Layout` (`ROM_FLAG_SWAP_AB`; CPS1 defaults to `B:Btn1 A:Btn2`, NES to `B/A`), CPS1 DIP A/B/C, Video/Palette/Scaling/Overscan/OC, Turbo A/B + Speed + `GAME/TIME` mode, Audio mode, Power override, Perf HUD, plus global in-game **`Battery HUD`** (Time + Battery Icon + %, default ON, 18 px aligned with `Perf HUD` & Pause Menu)! |
| `Core/Src/retro-go/rg_rtc.c` | Pure-integer Gregorian/Sakamoto/Hinnant calendar math (no `mktime`/`localtime_r`), plus 32-bit packed RTC timestamps (`rg_rtc_pack_now()` / `rg_rtc_format_packed()`) for savestates. |
| `Core/Src/porting/common.c` | VBlank Auto-DVFS governor (respecting per-game power override), `cpumon` WFI%, LTDC vs SAI pacing, Auto-Dim/Auto-Sleep, phase-safe Turbo Fire, immediate `PAUSE/SET` gameplay input isolation + `220 ms` hold floating macro-hint pill + safe quick-load guard on `PAUSE+B`. |
| `Core/Src/porting/nes_fceu/fast_core/` | Bit-exact NES hot-path overrides (`x6502.c`, `ppu.c`, `pputile.h`, `fceu.c`, `fceu-sound.c`), zero-`malloc` zero-`MemRead`-pollution `cheat.c` (page-mask Game Genie + multi-compare + periodic RAM/WRAM), lean `ines.c` (no `pow()` / no 34.6 KB `ines-correct.h` / no `md5.o`), and surgical FCEUX backports (`fceu-cart.c`, `vrc2and4.c`, `mmc1.c`, `mmc3.c`, `mmc5.c`). |
| `Core/Src/porting/nes_fceu/main_nes_fceu.c` | Lean NES frontend: 8 curated RGB888 palettes (`1.5 KB` vs `5.6 KB`), direct 32-bit ITCM blitters, `FCEUI_DisableFourScore(1)`, fixed live cheat sync (`GG6`/`GG8`/raw RAM/PAR), per-game config sync, `nes_fe_*` frontend hooks. |
| `Core/Src/porting/cps1/main_cps1.c`, `cps1_core/` | Custom zero-wait CPS1 emulator + frontend: XIP `.cps1x`, `cps1_set_dip`/`cps1_get_dip`, QSound `Test / Service Menu` (`CPS1_BTN_SERV` pulse for 93C46 EEPROM), per-game config sync, `gw_flash_stream` SaveState v3. |
| `linux/Makefile.nes-fastcore`, `linux/test_nes_fastcore.c` | Headless host bit-exact parity + cheat suite comparing stock `fceumm-go` vs `fast_core/` across 5 real ROMs (UNROM, NROM w/ dirty DiskDude header, MMC3, VRC4, MMC1) plus GG6/GG8 multi-compare, RAM/PAR, and 50× live-toggle cheat tests. |

---

## 3. Verified Memory & Flash Budgets (16 MB Active Dual-Boot Build)

Measured via `make check-binary GNW_TARGET=zelda EXTFLASH_SIZE_MB=16 INTFLASH_BANK=2 EXTFLASH_OFFSET=4194304` (`dino` + `wof` + 16 NES games):

| Region | Before Refactor | After Refactor | Capacity | Free | Improvement |
| :--- | ---: | ---: | ---: | ---: | :--- |
| **`flash`** (Internal Bank 2) | `258,188 B` | **`185,804 B`** | `262,144 B` | **`76,340 B`** | **-72.4 KB** (with NJEMU UI + 8 Semantic Themes + Config v11 + Aligned HUDs + Cheat Engine!) |
| **`dtcram`** (0-wait DTCM) | `127,392 B` | **`70,480 B`** | `131,072 B` | **`60,592 B`** | **-56.9 KB** (deleted 56 KB dead overlay buffers!) |
| **`extflash`** (OSPI @ +4 MB) | `12,185,944 B` | **`12,141,000 B`** | `12,201,984 B` | **`60,984 B`** | **-57.2 KB** (no `ines-correct.h`/`md5`, 8 RGB888 palettes, active boards only) |
| **`itcm_cps1`** (0-wait ITCM) | `63,280 B` | **`63,280 B`** | `65,536 B` | `2,256 B` | Unchanged (full M68K + Z80 + blitter in ITCM) |
| **`itcm_nes`** (0-wait ITCM) | `45,352 B` | **`43,976 B`** | `65,536 B` | `21,560 B` | -1.4 KB |
| **`ram_emu_nes_fceu`** | `115,732 B` | **`101,708 B`** | `741,376 B` | `639,668 B` | -14.0 KB (624 KB free for ROM unpack!) |
| **`ram_emu_cps1`** | `360,000 B` | **`360,080 B`** | `741,376 B` | `381,296 B` | 372 KB free for Z80 cache + Tile Cache |

---

## 4. NJEMU-Style Controls Quick Reference (Zelda Game & Watch)

### ROM Browser
- **`D-Pad Up/Down`**: Scroll ROMs (accelerating repeat) | **`SELECT` / `START`**: Page Up / Page Down (11 rows)
- **`D-Pad Left/Right`**: Switch System Tab (`[NES n]` / `[CPS1 n]` / `[* n]` Favorites)
- **`A`**: **1-Tap Instant Launch** (if unsaved) or **Resume / New Game** card (if saved, showing RTC timestamp)
- **`B`**: **Game Options** (`Start/Resume`, `Add/Remove Favorite (*)`, `Cheats`, `Delete Save`, `Game Info`)
- **`GAME`**: **System Menu** (`Display & Power`, `Date & Time`, `About & Debug`, `Reboot to Zelda Stock OS`)
- **`TIME`**: **Contextual Help Overlay** (Zelda button legend)
- **`PAUSE/SET`**: **1-Tap Quick-Resume** most recently played game!
- **`POWER`**: Deep Sleep (`D-Pad + POWER`: Reboot)

### In-Game & Flat Multi-Tab Pause Menu
- **`PAUSE/SET` (tap)**: Open / Close **NJEMU Flat Pause Menu** (`[GAME | STATE | INPUT | CFG | DIP | CHT]`)
  - **`SELECT` / `START`**: Switch tabs | **`D-Pad`**: Navigate / Adjust inline bars & `< Value >` | **`A`**: Confirm / Toggle | **`TIME`**: Help | **`B`/`PAUSE`**: Resume
  - **`DIP` tab** (CPS1 non-QSound): Interactive 8-bit DIP A/B/C switch editor + reset-on-change prompt
  - **`CFG` tab** (CPS1 QSound): **`Arcade Test / Service Menu`** pulses `CPS1_BTN_SERV` into Capcom's 93C46 EEPROM menu
  - **`CHT` tab**: Live cheats toggled with `A` and applied immediately without exiting the menu
- **`PAUSE/SET` (hold >220 ms)**: Gameplay input is isolated immediately + bottom macro-hint pill appears:
  - **`+A`**: Quick Save | **`+B`**: Quick Load (guarded if empty!) | **`+Up/Down`**: Brightness | **`+Left/Right`**: Volume | **`+TIME`**: Fast-Forward | **`+START/SELECT`**: Toggle Turbo A/B | **`+POWER`**: Sleep without saving

---

## 5. Critical Bugs Fixed & Invariants (DO NOT REGRESS!)

1. **Fixed Critical Frozen `uptime_get()` Bug**: Removing `TIM1` previously froze `uptime_s` at `0`, silently breaking Auto-Dim, Auto-Sleep, 10 s battery polling, and 1 Hz clock updates. `uptime_get()` now cleanly returns `HAL_GetTick() / 1000U`.
2. **Fixed Memory/Safety Bugs**: `ahb_calloc(count, size)` (was ignoring `count`!), `ahb_malloc` clamped to 64 KB `AHBSRAM1`, `itc_malloc`/`itc_calloc` redirected away from executable ITCM, `rg_realloc()` `DEBUG_RG_ALLOC` header offset fix, `odroid_display.c` Y-bounds/clipping fix, `odroid_settings.c` cheat bounds fix, `odroid_overlay.c` NULL value deref + `MAX_OPTIONS_COUNT` bounds check, `parse_roms.py` `"DiskDude!"` header sanitizer (restored `Mario Bros..nes` to Mapper 0).
3. **Linker & Audio Invariants**: Keep `.overlay_cps1_itcm` AFTER `.data` in Bank 2, keep `audio_power_down()` using `HAL_SAI_DMAStop()` (never `DeInit`), keep `OSPI TimeOutPeriod = 512`, and NEVER call `gnwmanager disable-debug`.

---

## 6. Build, Test & Flash Playbook

```bash
export GCC_PATH=/home/star/.local/toolchains/arm-gnu-toolchain-14.3.rel1-x86_64-arm-none-eabi/bin

# 1. Run ALL host unit, parity & cheat tests (CPS1 + 5 NES ROMs + NES cheats + cps1_packer)
make test

# 2. Clean 16 MB dual-boot ARM build + automated binary/vector/size/submodule checks
make clean && make -j$(nproc) \
  GCC_PATH="$GCC_PATH" \
  GNW_TARGET=zelda EXTFLASH_SIZE_MB=16 INTFLASH_BANK=2 EXTFLASH_OFFSET=4194304

make check-binary \
  GCC_PATH="$GCC_PATH" \
  GNW_TARGET=zelda EXTFLASH_SIZE_MB=16 INTFLASH_BANK=2 EXTFLASH_OFFSET=4194304

# 3. Safe Dual-Boot Flash (Bank 2 + ExtFlash @ +4MB ONLY — NEVER touch Bank 1 or 0..4MB!)
/home/star/.local/bin/gnwmanager info
/home/star/.local/bin/gnwmanager --verbosity info \
  flash 0x08100000 build/gw_retro_go_intflash.bin \
  -- flash ext build/gw_retro_go_extflash.bin --offset=4194304 \
  -- start 0x08100000
```
