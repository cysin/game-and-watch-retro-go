# Project Handoff — CHRONO OS (64 MB Dual-Boot Game & Watch Zelda)

> **Last Updated**: 2026-12-15  
> **Primary Repository**: `/home/star/work/game_watch/game-and-watch-retro-go` (also mirrored at workspace root `/home/star/work/game_watch/handoff.md`)  
> **Git Branch**: `zelda-fc-cps1` | **Status**: CHRONO OS overhaul committed & pushed (built, checked & host-tested; pending next hardware flash)  
> **Hardware**: Nintendo Game & Watch: The Legend of Zelda (`STM32H7B0VBT6` Cortex-M7 @ 280 MHz, **upgraded 64 MB Macronix `MX25U51245GZ4I00` OSPI Flash**)  
> **Active Emulators (5 Systems, 33 Games)**: **NES** · **Capcom CPS-1** · **SNK Neo Geo MVS** · **Super NES** · **Sega Genesis**  
> **OS Shell**: **CHRONO OS** — 100% original handheld OS (custom horology hourglass logo, Home Launcher, Split Physical Cartridge Library, Dual-Pane Control Hub, Two-Column In-Game Action Deck, Watch Mode, Visual Zelda G&W Keymap, Bottom-Center Capsule Toasts).

---

## 1. Current State & Immediate Next Steps (READ FIRST!)

### Committed State (Built, Tested, Visually Verified — Ready to Flash)
The tip of `zelda-fc-cps1` inside `/home/star/work/game_watch/game-and-watch-retro-go` contains the complete **CHRONO OS** overhaul on top of `a95e985`:
- **Status**:
  - ✅ Committed & pushed on `origin/zelda-fc-cps1` (clean working tree, `fceumm-go` submodule 100% clean).
  - ✅ Compiles cleanly with **0 warnings** for 64 MB Dual-Boot Bank 2.
  - ✅ `make check-binary` passes: `[ OK ] SP=0x20020000 Reset=0x0811c5a5 intflash=149096/262144 extflash=60929832/62914560`.
  - ✅ **0 bytes ExtFlash growth** (`60,929,832 B` identical to `a95e985`, `96,472 B` free); Bank 2 IntFlash has `113,048 B` (110 KB) free; DTCM has `39,216 B` free.
  - ✅ All **7 host regression test suites** (`make test`) pass 100%.
  - ✅ All **12 CHRONO OS screens** rendered 1:1 to 320×240 PNGs on host and pixel-verified (`chrono_all_12.png`).
  - ⏳ **NOT YET FLASHED** to the physical Zelda Game & Watch (the device still runs the intermediate pre-CHRONO-OS UI build flashed earlier; flash only when user explicitly requests!).

### Immediate Next Actions When Resuming
1. If the user asks to **flash now**: run the safe incremental dual-boot flash command in Section 7 (flashes Bank 2 IntFlash + the ~3 changed ExtFlash emulator overlay blocks + verifies `0it` ExtFlash diff + boots `0x08100000`).
2. After real-hardware testing of **CHRONO OS**, iterate on any visual/UX tweaks the user requests (use the 2-second host PNG preview harness in Section 7 before reflashing!).
3. Note user direction: User explicitly decided **NOT to pursue GBA** (`不考虑GBA`) after technical feasibility evaluation; keep focus on the 5 existing 60 FPS consoles + CHRONO OS polish.

---

## 2. Hardware & Dual-Boot Safety Invariants (CRITICAL!)

| Parameter | Verified Real Hardware Value | Strict Rules / Never Violate |
| :--- | :--- | :--- |
| **MCU** | `STM32H7B0VBT6` (ARM Cortex-M7, Thumb-2 only, no 32-bit ARM) | Strict VOS limits (0% CPU OC): **P0 64M (HSI, VOS3, PLL1 OFF)** / **P1 88M (VOS3)** / **P2 160M (VOS2)** / **P3 224M (VOS1)** / **P4 280M (VOS0)**. |
| **Internal Flash** | Dual 256 KB banks (`BIG_BANK=1`) | **Bank 1 (`0x08000000..0x0803FFFF`) = Stock Zelda OS — NEVER ERASE OR OVERWRITE!** CHRONO OS lives exclusively in **Bank 2 (`0x08100000..0x0813FFFF`)**. |
| **External OSPI Flash** | **64.0 MB** Macronix `MX25U51245GZ4I00` (`JEDEC C2 25 3A`, 4 KB sector) | **Offset `0x00000000..0x003FFFFF` (4.00 MB) = Stock Zelda OS — NEVER TOUCH!** Firmware starts at `EXTFLASH_OFFSET=4194304` (`0x90400000`). Usable ROM/overlay space = `61,026,304 B` (`58.199 MB`), plus `SAVEFLASH` (`1,884,160 B`) and `CONFIGFLASH` (`4,096 B`). |
| **OSPI Bus & Standby** | Dynamic tier clock + **Auto-Standby (`TimeOutPeriod = 512`)** | Do NOT break Macronix `nCS` auto-release during `__WFI()`. Fallback `EXTFLASH_SAFE_64MHZ=1` exists in `Core/Src/main.c`. |
| **Display & MPU** | 320×240 RGB565 LTDC (double buffered in 300 KB `RAM_UC` @ `0x24000000`) | Normal Non-Cacheable MPU regions; `lcd_swap()` issues `__DSB()`. |
| **Audio HW** | Mono speaker via SAI1 DMA (`AHBRAM`) + MAX98357A (`PE3`) | Powered down cleanly when muted or in menus (`HAL_SAI_DMAStop()`, never `DeInit`; `PE3` LOW, `PLL2` OFF). Zero-decode mute implemented in CPS1/MVS/SNES/Genesis. |
| **Battery Driver** | Stock Zelda PC4 ADC (`bq24072.c`) | Uses Stock Zelda calibration/filtering; `uptime_get()` derives from `HAL_GetTick() / 1000U`. |
| **Debug Probe** | ST-Link V2 (`0483:3748`), 3-wire SWD | Non-root udev rule installed. **NEVER** run `gnwmanager disable-debug`. |
| **Dual-Boot Hotkey** | Hold `LEFT` + press `POWER` (or `Control Hub -> System -> Reboot Zelda Stock OS`) | Cleanly switches between Bank 1 Stock Zelda and Bank 2 CHRONO OS. |

---

## 3. Latest Milestone: Complete CHRONO OS UI/UX Overhaul

All CHRONO OS code & procedural art lives in **Bank 2 IntFlash** (`0 bytes` added to ExtFlash, `+96 bytes` static DTCM). Legacy Retro-Go logos (`logo_rgo`, `logo_gnw`), flat list-first home flow, and nested modal system dialogs have been completely replaced.

### Key CHRONO OS Files

| Status | File | Summary of Changes |
| :---: | :--- | :--- |
| **NEW** | `Core/Inc/retro-go/chrono_os.h` | Public API for CHRONO OS brand primitives, procedural cartridges, Home Launcher, Split Library, Dual-Pane Control Hub, main loop, and portable `chrono_hw_info_t` platform hooks. |
| **NEW** | `Core/Src/retro-go/chrono_os.c` | Complete CHRONO OS implementation (~1,150 lines):<br>• **Brand & Ceremonies**: `16×14` mini watch emblem, procedural `48×48` octagonal bezel + twin-triangle hourglass emblem, bespoke `14×16` chamfered geometric `CHRONO [OS]` wordmark, interruptible boot ceremony (`chrono_boot_ceremony`), shutter-collapse sleep ceremony (`chrono_sleep_ceremony`).<br>• **Procedural Physical Cartridges & Arcade PCBs**: Full `104×108` & mini `52×62` hardware art for **NES** (notched grey cart + grip ribs + connector teeth), **CPS-1** (JAMMA PCB + 4 brass corner holes + 4 ROM ICs + gold edge fingers + amber marquee), **MVS** (ribbed black cart + cyan spine), **SNES** (beveled shoulders + side grip grooves + violet banner), **Genesis** (curved top arch + right lock notch + cobalt stripe), with word-boundary wrapped titles (`draw_wrapped_words`) and live Save/Cheat/Favorite LEDs.<br>• **Home Launcher (`chrono_draw_home_frame`)**: Top `CHRONO [OS]` bar + Hero `CONTINUE PLAYING` card (Recent Top 3 L/R carousel + mini cartridge + save time + 1-tap `A` resume) + 6-card horizontal Console Dock (`NES`, `CPS1`, `MVS`, `SNES`, `GEN`, `FAV`) with 3px active lift.<br>• **Split Cartridge Library (`chrono_draw_library_frame`)**: Left 9-row cleaned list with compact status dots + Right live physical cartridge & metadata card; `A` = zero-friction auto-resume/launch, `B` = Cartridge Detail Drawer (Resume / New Game / Favorite / Direct Cheats / Delete State / Keymap / Info), `L/R` or `SEL/STA` = 3-frame animated console switch.<br>• **Dual-Pane Control Hub (`chrono_show_control_hub`)**: Replaces ALL Retro-Go nested dialogs (`System Menu`, `Options`, `Time`, `Date`, `About`, `Debug`) with 4 full-screen tabs (`DISPLAY` / `POWER` / `CLOCK` / `SYSTEM`), live 4-swatch theme switching, inline `H:M:S / Y-M-D` editing, live battery telemetry, and single `odroid_settings_commit()` on exit. |
| `M` | `Makefile.common` | Added `Core/Src/retro-go/chrono_os.c` to Bank 2 core `C_SOURCES`. |
| `M` | `Core/Src/retro-go/rg_main.c` | Pruned ~580 lines of legacy Retro-Go nested menus; implemented `chrono_platform_get_hw_info()`, `chrono_platform_update_debug_clock()`, `chrono_platform_reboot_stock_os()`; wired `app_logo()`, `app_sleep_logo()`, `app_check_data_loop()`, and `retro_loop()` to CHRONO OS. |
| `M` | `Core/Inc/retro-go/rg_ui_njemu.h`<br>`Core/Src/retro-go/rg_ui_njemu.c` | • Added shared ChronoDeck primitives: `njemu_ui_draw_card` (chamfered corners + soft shadow), `njemu_ui_draw_chamfer_pill`, 8 procedural 1-bit `16×12` hardware/OS icons, procedural beveled 7-segment LCD digits (`njemu_ui_draw_7seg_digit`), platform signature accent colors (`njemu_emu_accent_color`), and display-layer ROM title cleaner (`njemu_clean_rom_title`).<br>• Replaced text help table with **Visual Zelda Game & Watch Controller Keymap** (`njemu_draw_help_overlay_frame`) showing physical handheld silhouette, live per-preset/per-system callouts, and green Turbo indicators.<br>• Added **CHRONO Watch Mode** (`njemu_show_watch_mode`): P0 64 MHz precision 7-segment LCD clock with ghost segments, `CHRONO WATCH` emblem header, date/weekday, battery, and last-played strip.<br>• Replaced legacy 4-tab Pause Menu with **Two-Column In-Game Action Deck** (`njemu_draw_action_deck_frame` + `njemu_pause_menu`): Left `ACTIONS` card (7 high-frequency actions) + Right `QUICK DECK` card (Bri/Vol bars, Speed, live Input Preset/Swap, Cheats, Core & Video, Keymap) + clean full-width sub-sheets (`Input & Turbo`, `Live Cheats`, `Core & Video`, `CPS-1 DIP Switches`). |
| `M` | `Core/Inc/retro-go/rg_emulators.h`<br>`Core/Src/retro-go/rg_emulators.c` | Added `emulator_get_recent_files(out, max_count)` (sorted by `rom_config_t.recent_seq`), `emulator_show_cheats_dialog(file, repaint)`, `emulator_show_file_info_ex(file, repaint)`, and cleaned dialog titles via `njemu_clean_rom_title()`. |
| `M` | `Core/Inc/retro-go/gui.h`<br>`Core/Src/retro-go/gui.c` | Upgraded fallback list helpers & theme palettes (8 curated themes in `gui_colors[]`, default `Zelda Gold`) and `gui_draw_notice` chamfered pill. |
| `M` | `Core/Src/porting/odroid_overlay.c` | Unified `odroid_overlay_draw_dialog()` into matching CHRONO chamfered cards + soft drop shadow + 2px header accent + flush-aligned graphical Brightness/Volume bars. Kept `odroid_overlay_draw_battery_hud()` and `odroid_overlay_draw_perf_hud()` pixel-identical (`GW_HUD_BAR_H = 18`, `y = 0..17`). |
| `M` | `Core/Src/porting/common.c` | Replaced legacy bulky top-right vertical overlay bar (which hid Battery HUD) with sleek **Bottom-Center Floating Capsule Toasts** (`y = 216..234`, 850 ms auto-clear) for Vol/Mute, Brightness, Save/Load/No-State, Speedup, Turbo A/B, and Screenshot. Battery HUD stays permanently visible & flicker-free! |

### Hardware Silkscreen Button Philosophy (Zelda Game & Watch)
- **`GAME`**: On Home = launch active Hero game / enter selected Console; in Library / Watch / Control Hub = return cleanly to **Home Launcher**.
- **`TIME`**: Anywhere in OS = **1-tap toggle CHRONO Watch Mode**; inside In-Game Action Deck = open **Visual Zelda G&W Keymap**.
- **`PAUSE/SET`**: Anywhere in OS = **1-tap toggle Dual-Pane Control Hub** (fixes the previous UX flaw where `PAUSE/SET` accidentally relaunched an exited game!); in-game tap = **Two-Column Action Deck**; in-game hold >220 ms = isolated shortcut combos (`+A/B` Save/Load, `+U/D` Brightness, `+L/R` Volume, `+T` Speed, `+SEL/STA` Turbo, `+PWR` Sleep No Save).
- **`A` / `B`**: In Library & Hero = `A` launches immediately (auto-resuming saved state if present), `B` opens the **Cartridge Detail Drawer** (New Game, Cheats, Favorite, Delete State, Keymap, Info).

---

## 4. Five-Emulator Architecture (Committed Baseline `a95e985`)

| System | Core & Frontend Paths | Packer / Format | Key Technical Highlights |
| :--- | :--- | :--- | :--- |
| **NES** | `fceumm-go/` (clean submodule) + `Core/Src/porting/nes_fceu/fast_core/` + `main_nes_fceu.c` | Raw `.nes` (active boards auto-detected by `parse_roms.py` -> `build/nes_boards.mk`) | ITCM hot 6502/PPU/APU/mappers; zero-malloc `cheat.c` (GG6/GG8/RAM/PAR); FCEUX surgical backports; 8 palettes; 24 kHz Eco / 48 kHz HQ audio. |
| **CPS-1** | `cps1_core/` + `Core/Src/porting/cps1/main_cps1.c` | `tools/cps1_packer/cps1_pack` -> `.cps1x` (Tier-1 / Tier-2 Nibble-RLE + AXI Tile Cache) | Zero-wait ITCM Cyclone/C68K + CZ80; YM2151 + OKI6295 + QSound 24 kHz mono; 93C46 EEPROM Service Menu; 8-bit DIP A/B/C editor; vertical Yoko 90°/Tate (`1941`). |
| **Neo Geo MVS** | `mvs_core/` + `Core/Src/porting/mvs/main_mvs.c` | `tools/mvs_packer/mvs_pack` -> `.mvsx` + `mvs_bios.bin` | ITCM 68K+Z80; 16 kHz YM2610 (ADPCM-A/B + FM + SSG) with zero-decode mute; fixed `B/A/SEL/STA = A/B/C/D`, `GAME/TIME = 1P/Coin`; UniBIOS & Hardware Test menu. |
| **Super NES** | `snes_core/` + `Core/Src/porting/snes/main_snes.c` | `tools/snes_packer/snes_pack` -> `.snesx` (LZ4-HC 16 KB XIP pages) | ITCM 65816 + PPU; 16 kHz anti-aliased S-DSP; 4 button presets + 6-key physical Turbo; XIP-safe cheats; `6bd8919` fix for `frame_integrator` clamp & Load State reset (fixed Contra III Bomb freeze). |
| **Sega Genesis** | `gen_core/` + `Core/Src/porting/gen/main_gen.c` | `tools/gen_packer/gen_pack` -> `.mdx` (LZ4-HC 16 KB XIP pages) | ITCM 68K+Z80+VDP (`C68K_BUS_GENESIS`, `CZ80_PREFIX_GENESIS`); native 53.3 kHz YM2612+PSG; 4 presets + 3/6-btn pad + region override; automatic `$00018E` ROM header checksum compensation for Game Genie cheats; `a95e985` fixes for 4-word SAT dirty tracking & YM7101 DMA fill/copy byte order (fixed Contra Hard Corps). |

### Persistent Settings (`CONFIGFLASH`, `CONFIG_VERSION = 14`)
- Defined in `Core/Inc/odroid/odroid_settings.h` & `Core/Src/porting/odroid_settings.c`.
- 4 KB sector @ end of ExtFlash; stores global UI/power/audio/HUD settings + packed per-ROM `rom_config_t` (active cheats 32-bit bitmask, `save_time_packed`, `flags`, `recent_seq`, CPS1 DIPs, `video_cfg`, `turbo_cfg`, `turbo_ext`, `power_override`, `nes_oc_mode`).
- **Rule**: If you ever change `rom_config_t` layout or add/remove ROMs shifting `rom->id` indices, bump `CONFIG_VERSION` and cleanly zero `rom[]` on migration (preserving global settings) to prevent stale per-ROM flags (e.g. accidental PAL region lockout).

---

## 5. Active 64 MB ROM Catalog (33 Games + MVS BIOS) & Memory Budgets

### Active ROMs (`roms/` inside `game-and-watch-retro-go/`)
- **NES (16)**: `76in1kh.nes` (2.1M), `Contra (U) [!].invincible.nes`, `Contra Force (U) [!].invincible.nes`, `Crisis Force (J).invincible.nes`, `Cross Fire (J).zip.Cross Fire (J)-invincible.nes`, `Double Dragon II - The Revenge (U) (PRG1) [!].nes` (+ `.cht`), `Double Dragon III - The Sacred Stones (U) [!].invincible.nes`, `Jackal (U) [!].invincible.nes`, `Life Force (U) [!].invincible_no_death.nes`, `Mighty Final Fight (U) [!p].invincible.nes`, `POW-invincible.nes`, `Rush'n Attack (U) [!].invincible.nes`, `S.C.A.T. - Special Cybernetic Attack Team (U) [!p]-invincible.nes`, `SHADNINJ_MODIFIED.NES` (+ `.cht`), `Super Contra (J).invincible.nes`, `Teenage Mutant Ninja Turtles III - The Manhattan Project.nes` (+ `.cht`).
- **CPS-1 (7, all with `.cht`)**: `1941` (2.3M), `captcomm` (3.8M), `dino` (5.1M), `ffight` (2.2M), `knights` (3.4M), `punisher` (4.9M), `wof` (4.6M).
- **Neo Geo MVS (1, with `.cht`)**: `mslug.mvsx` (19M) + `mvs_bios.bin` (323K).
- **Super NES (5, all with `.cht`)**: `Contra III - The Alien Wars (USA)` (853K), `Final Fight 3 (USA)` (2.2M), `Gradius III (USA)` (471K), `Super Mario World (USA)` (411K), `Teenage Mutant Ninja Turtles IV - Turtles in Time (USA)` (902K). *(Stashed games live in `roms_64mb_stash/` — `linux/test_snes.c` automatically checks `roms_64mb_stash/snes/` fallback).*
- **Sega Genesis (4, all with `.cht`)**: `Contra - Hard Corps (USA, Korea)` (1.6M), `Sonic The Hedgehog 2 (World)` (842K), `Streets of Rage 2 (USA)` (1.3M), `Thunder Force IV (Europe)` (851K).

### Verified Memory & Flash Footprint (`make check-binary`, 2026-12-15)

| Region | Used | Capacity | Free | Notes |
| :--- | ---: | ---: | ---: | :--- |
| **`flash` (Bank 2 IntFlash)** | **`149,096 B`** | `262,144 B` | **`113,048 B`** | Includes entire CHRONO OS (all logos, cartridges, Home, Library, Control Hub, Action Deck, Watch, Keymap) |
| **`extflash` (OSPI @ +4 MB)** | **`60,929,832 B`** | `61,026,304 B` | **`96,472 B`** | **+0 B growth** from CHRONO OS! Keep all UI assets in Bank 2 IntFlash! |
| **`saveflash`** | `1,884,160 B` | `1,884,160 B` | `0 B` | Unified per-game savestate slots |
| **`dtcram` (0-wait DTCM)** | **`91,856 B`** | `131,072 B` | **`39,216 B`** | Shared with `dtcm_gen` (`23,296 / 40,960 B`) |
| **`ram_uc` (LTDC FB x2)** | `307,200 B` | `307,200 B` | `0 B` | Two 320×240 RGB565 framebuffers |
| **`itcm_nes` / `cps1` / `mvs` / `snes` / `gen`** | `46,280` / `63,976` / `63,480` / `64,952` / `62,600 B` | `65,536 B` | `19.2K` / `1.5K` / `2.0K` / `584 B` / `2.9K` | Mutually exclusive overlays loaded into ITCM on game launch (`itcm_snes` has only 584 B free — watch carefully!) |
| **`ram_emu_*` (AXI SRAM)** | NES `100K` · CPS1 `355K` · MVS `188K` · SNES `674K` · GEN `635K` | `741,376 B` | `640K` · `385K` · `553K` · `67K` · `106K` | Mutually exclusive overlays loaded on game launch |
| **`ahbram` / `sram4`** | `88,320 B` / `32,768 B` | `131,072 B` / `32,768 B` | `42,752 B` / `0 B` | SAI audio DMA + scratch |

---

## 6. Hard-Won Lessons & Pitfalls (DO NOT REPEAT!)

1. **CRITICAL — Bank 2 Changes Also Shift ExtFlash Overlay Call Addresses**:
   - The 5 emulator overlays live at the tail of `gw_retro_go_extflash.bin` and call functions in Bank 2 (`common_ingame_overlay`, `njemu_pause_menu`, etc.). Whenever Bank 2 code changes, **ALWAYS flash BOTH `intflash.bin` AND incremental `extflash.bin` via `make flash_gnwmanager`** (hash-diff skips unchanged ~56 MB of ROMs and only updates ~3 overlay blocks in ~10 s). Flashing `intflash.bin` alone will HardFault on game launch!
2. **CRITICAL — `gnwmanager` 3-Block Pipeline Flush Verification**:
   - `gnwmanager` pipelines up to 3×256 KB blocks asynchronously (`blocking=False`). After any `make flash_gnwmanager` that wrote ExtFlash blocks, ALWAYS run a quick zero-diff verify (`gnwmanager flash ext build/gw_retro_go_extflash.bin --offset=4194304 -- start 0x08100000`) and confirm `0it` (0 blocks remaining) so no trailing overlay block is left unflushed!
3. **Editing `.cht` Files Does Not Auto-Trigger `*_roms.c` Rebuild**:
   - `build/rom_files.txt` only tracks filenames, not timestamps/hashes of `.cht` contents. Whenever you edit any `.cht` file, run `rm -f build/rom_files.txt` before `make`!
4. **Top-Bar Perf HUD & Battery HUD Invariant**:
   - Both `odroid_overlay_draw_perf_hud()` (top-left) and `odroid_overlay_draw_battery_hud()` (top-right) MUST remain exact height `GW_HUD_BAR_H = 18` (`y = 0..17`), with Battery HUD unconditionally drawn (never hidden by toasts). In-game capsule toasts MUST stay at bottom-center (`y = 216..234`).
5. **Keep `fceumm-go` Submodule 100% Clean**:
   - `Makefile` enforces `CheckDirtySubmodules`. All NES core fixes go in `Core/Src/porting/nes_fceu/fast_core/`.
6. **Zero-ExtFlash Rule for UI**:
   - Only `96,472 B` remains free in ExtFlash. Keep all UI code, procedural icons, logos, and cartridges inside Bank 2 IntFlash (`113 KB` free).

---

## 7. Build, Test, Visual Preview & Flash Playbook

### Environment Setup
```bash
export PATH="/home/star/.local/bin:$PATH"
export GCC_PATH=/home/star/.local/toolchains/arm-gnu-toolchain-14.3.rel1-x86_64-arm-none-eabi/bin
cd /home/star/work/game_watch/game-and-watch-retro-go
```

### 1. Build 64 MB Dual-Boot Bank 2 Firmware & Binary Checks
```bash
make -j8 GNW_TARGET=zelda EXTFLASH_SIZE_MB=64 INTFLASH_BANK=2 EXTFLASH_OFFSET=4194304 GCC_PATH="$GCC_PATH"
make check-binary GNW_TARGET=zelda EXTFLASH_SIZE_MB=64 INTFLASH_BANK=2 EXTFLASH_OFFSET=4194304 GCC_PATH="$GCC_PATH"
```

### 2. Run All 7 Host Regression Test Suites
```bash
make test
# Runs: cps1, nes-fastcore (5 ROM parity + cheat stress), mvs, snes, gen (incl. Contra HC DMA regression), cps1_packer, mvs_packer
```

### 3. Safe Dual-Boot Incremental Flash + Verification (ONLY when user requests!)
```bash
# Step A: Flash Bank 2 IntFlash (0x08100000) + incremental ExtFlash (+4MB offset ONLY — never touches Bank 1 or 0..4MB!)
make flash_gnwmanager GNW_TARGET=zelda EXTFLASH_SIZE_MB=64 INTFLASH_BANK=2 EXTFLASH_OFFSET=4194304 GCC_PATH="$GCC_PATH"

# Step B: Confirm 0 remaining ExtFlash diff blocks & boot Bank 2
gnwmanager flash ext build/gw_retro_go_extflash.bin --offset=4194304 -- start 0x08100000
# Expected output: gw_retro_go_extflash.bin: 0it [00:00, ?it/s]
```

### 4. Host 1:1 Pixel Visual Preview Harness (Zero-Flash UI Verification!)
A standalone Linux host renderer compiles the **real unmodified firmware UI sources** (`chrono_os.c`, `gui.c`, `rg_ui_njemu.c`, `rg_i18n.c`, `rg_logos.c`, `odroid_overlay.c`, `common.c`) against thin stubs and dumps 12 crisp 320×240 (2× PNG) screens + contact sheet `chrono_all_12.png`:
```bash
cd /home/star/.gemini/antigravity-cli/brain/5b6ae50e-6825-4ad4-9d6c-3b0b291d09c5/scratch/ui_preview
REPO=/home/star/work/game_watch/game-and-watch-retro-go
gcc -O2 -Wall -Wno-unused-function -I stubs \
    -I "$REPO/Core/Inc" -I "$REPO/Core/Inc/odroid" -I "$REPO/Core/Inc/porting" \
    -I "$REPO/Core/Inc/retro-go" -I "$REPO/Core/Inc/retro-go/i18n" -I "$REPO/Core/Src/retro-go/i18n" \
    -DCHEAT_CODES=1 -DINTFLASH_BANK=2 -DGNW_TARGET_ZELDA=1 \
    chrono_preview.c "$REPO/Core/Src/retro-go/chrono_os.c" "$REPO/Core/Src/retro-go/gui.c" \
    "$REPO/Core/Src/retro-go/rg_ui_njemu.c" "$REPO/Core/Src/retro-go/i18n/rg_i18n.c" \
    "$REPO/Core/Src/retro-go/rg_logos.c" "$REPO/Core/Src/porting/odroid_overlay.c" \
    "$REPO/Core/Src/porting/common.c" \
    -o chrono_preview && ./chrono_preview && python3 to_png_chrono.py
```

---

## 8. Workspace Reference Directories (`/home/star/work/game_watch/`)
- `game-and-watch-retro-go/` — **Active custom firmware repository** (`zelda-fc-cps1`).
- `roms/` — Source ROM archive workspace (unpacked/raw ROMs outside firmware repo).
- `game-and-watch-backup.20230309/` — Stock Zelda backup reference.
- `FBNeo/`, `NJEMU/`, `fceux/`, `snes9x/`, `bsnes/`, `gwenesis/`, `picodrive/`, `Genesis-Plus-GX/`, `clownmdemu-core/` — Read-only upstream reference codebases used during emulator core porting.
