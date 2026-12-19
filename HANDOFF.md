# Project Handoff — CHRONO OS (64 MB Dual-Boot Game & Watch Zelda)

> **Last Updated**: 2026-12-19  
> **Primary Repository**: `/home/star/work/game_watch/game-and-watch-retro-go` (also mirrored at workspace root `/home/star/work/game_watch/handoff.md`)  
> **Git Branch**: `zelda-fc-cps1` | **Status**: Simplified Chinese UI + extensible translation table + SNES ITCM clean-build fix flashed, verified, committed & pushed  
> **Hardware**: Nintendo Game & Watch: The Legend of Zelda (`STM32H7B0VBT6` Cortex-M7 @ 280 MHz, **upgraded 64 MB Macronix `MX25U51245GZ4I00` OSPI Flash**)  
> **Active Emulators (5 Systems, 33 Games)**: **NES** · **Capcom CPS-1** · **SNK Neo Geo MVS** · **Super NES** · **Sega Genesis**  
> **OS Shell**: **CHRONO OS** — 100% original handheld OS (custom horology hourglass logo, Home Launcher, Split Physical Cartridge Library, Dual-Pane Control Hub, Two-Column In-Game Action Deck, Watch Mode, Visual Zelda G&W Keymap, Bottom-Center Capsule Toasts).

---

## 1. Current State & Immediate Next Steps (READ FIRST!)

### Committed & Real-Hardware Flashed State (2026-12-19)
The tip of `zelda-fc-cps1` inside `/home/star/work/game_watch/game-and-watch-retro-go` includes the complete **CHRONO OS** overhaul (`2571c86a`), SNES Mode 1 priority + horology UI/UX unification (`0c7355f3`), Genesis/SNES 60 FPS VBlank timing & launch debounce (`49b3d4c9`), regional console naming (`1c1467ae`), and today's Simplified Chinese localization:
- **2026-12-19 Pass 2 — Simplified Chinese UI & Extensible Translation Table**:
  - **Translation table (`rg_i18n_strings.h`, `rg_i18n_lang.h`, `rg_i18n.h`, `i18n/rg_i18n_en_us.c`, `i18n/rg_i18n_zh_cn.c`)**: All 254 user-visible UI strings live in one X-macro table (`X(TXT_ID, "English")`); code uses `TR(TXT_ID)` (418 literals replaced across `chrono_os.c`, `rg_ui_njemu.c`, `rg_emulators.c`, `rg_main.c`, `common.c`, `odroid_overlay.c`). Each language is one `const char * const <code>_strings[TXT_COUNT]` file with designated initializers; missing entries fall back to English. printf specifiers must match English. Legacy 97-field `lang_t` replaced by `{code, name, strings}`.
  - **To add a language**: copy `rg_i18n_zh_cn.c`, register it in `gui_lang[]` + `LANG_COUNT` (`rg_i18n.h`/`rg_i18n.c`), then run `python3 tools/i18n/gen_cjk_font.py --ttf <fusion-pixel-12px-proportional-zh_hans.ttf>` (Fusion Pixel Font, SIL OFL 1.1 — `tools/i18n/fonts/OFL.txt`; TTF not committed, download from github.com/TakWolf/fusion-pixel-font releases).
  - **Mixed UTF-8 renderer (`i18n/rg_i18n.c`)**: ASCII keeps the original 1-bit `Sans` font unchanged; multi-byte UTF-8 is decoded and binary-searched in a generated 12x12 1-bit glyph subset (`fonts/font_cjk_subset.h`, 282 glyphs = 5.6 KB, Bank 2). Missing glyphs draw a hollow box. `make check-binary` (and `make check-i18n`) runs `gen_cjk_font.py --check` and fails if any translated character lacks a glyph.
  - **Language setting**: Control Hub -> `DISPLAY` row 3 `Language` (`English` / `简体中文`), applied live. Stored in the former `font` byte as `LANG_CFG_TAG (0xA0) | index` so legacy font values read as English; `CONFIG_VERSION = 14` unchanged. Game titles and console names intentionally stay English.
  - **SNES ITCM clean-build fix (`snes_core/snes_dsp.c`)**: A clean build of the previous tip overflowed `itcm_snes` by 664 B (previous flashes linked stale, smaller objects). Moved `snes_dsp_render` + `dsp_step_envelope_cnt` (~6 KB, 8 slices/frame) from ITCM to cached AXI `RAM_EMU`; `itcm_snes` now `60,152 B` (5,384 B free). `make -C linux -f Makefile.snes test` passes 100%.
- **2026-12-19 Console Regional Naming Toggle & SYSTEM Footer**:
  - **Live Western ↔ Asian Console Naming (`odroid_settings.{h,c}`, `rg_ui_njemu.c`, `chrono_os.c`, `rg_emulators.c`, `main_nes_fceu.c`, `main_snes.c`, `main_gen.c`)**: Added `Console Names` (`< NES/SNES/GEN >` ↔ `< FC/SFC/MD >`) in Control Hub -> `DISPLAY` (row 3), persisted in the 2nd natural padding byte (`console_region_jp`) of `persistent_config_t` with zero impact to `CONFIG_VERSION = 14` saves/settings (`offsetof(startup_file) == 24` statically asserted). Dynamically switches full names (`FAMICOM` / `SUPER FAMICOM` / `MEGA DRIVE` vs `NINTENDO NES` / `SUPER NES` / `SEGA GENESIS`), short tags (`FC`/`SFC`/`MD` vs `NES`/`SNES`/`GEN`), Keymap headers/callouts (`FC A`/`FC B`), Cartridge Info, Pause telemetry, and in-game Perf HUD across the entire OS.
  - **Control Hub `SYSTEM` Footer (`chrono_os.c`)**: Replaced the git hash footer inside the `SYSTEM` card with `CHRONO OS 64M | blueflycn@gmail.com` (`198 px` wide, cleanly centered with zero truncation).
- **2026-12-17 Real-Hardware Timing, Input & UI Polish**:
  - **Genesis & SNES True 60 FPS VBlank Timing Fix (`main_gen.c`, `main_snes.c`, `common.c`, `common.h`)**: Fixed a subtle 30 FPS even-frame lockstep bug where calling `lcd_swap()` *after* waiting for SAI DMA (locked by `gw_multisync` to `GW_LCD_RELOAD_LINE = 248`) missed the line-248 VBlank reload window, making `lcd_is_swap_pending()` permanently skip every odd frame and erase 30 Hz blinking sprites (such as Ray's armored-truck exit intro in Genesis *Contra - Hard Corps*). Moved `lcd_swap()` and `busy_cycles` capture *before* the SAI DMA wait, replaced redundant `common_emu_sound_sync(false)` with `common_emu_sound_sync_mark_dma()` when unmuted, and added a sub-millisecond reload-window guard (`cur_y >= 232 && cur_y < 248` -> `lcd_sleep_while_swap_pending()`) so both unmuted multisync and muted line-239 sync hold locked 60 FPS with accurate DVFS CPU metrics.
  - **Zero-Leak Launch / Resume Button Debounce (`common.h`, `common.c`, `rg_emulators.c`)**: Added `common_emu_input_reset_for_launch()` called in `emulator_start()` across all 5 emulators. Captures held launch buttons (e.g. `A`/`START` from Continue Playing, Library, or Drawer) and swallows them until cleanly released for 2 consecutive frames (~33 ms), eliminating accidental in-game `A` triggers on resume with 0 ms boot latency; also clears pre-pause input snapshot on return from `njemu_pause_menu()`.
  - **Unified Bottom Keycap Styling & Full Labels (`rg_ui_njemu.c`, `chrono_os.c`)**: Unified all bottom keycap hints (`njemu_ui_draw_footer_dir_hint` / `njemu_ui_draw_footer_key_hint`) to a single restrained horology style (muted dark-green chamfered `border_c` + warm gold `sel_c` glyph/arrows + crisp white `text_c` label). Expanded `Opt` -> `Options` (Home + Library, dropping redundant `[T] Watch` from Library footer while keeping `TIME` active globally; updated Library right-pane row 3 to `A: Resume State` / `A: Start Game`) and `Adj` -> `Adjust` (Control Hub + Quick Deck).
  - **Clean Large Cartridges & Single Crisp `Sans` Font (`chrono_os.c`, `rg_i18n.h`, `rg_i18n.c`, removed `font_cp1252_Sans_serif_Bold.h`)**: Removed bottom edge connector gold fingers from the large right-pane NES and CPS-1 cartridges (expanding CPS-1 PCB to full symmetric `104×108` with 4 brass corner mounts). Locked the OS to the single original crisp 1-bit pixel `Sans` font (`font_cp1252_Sans_serif.h`), removed `Font Style` from Control Hub `DISPLAY` (5 clean rows, full `Look & Sound` subtitle without truncation), and saved ~3.8 KB Bank 2 IntFlash while keeping `CONFIGFLASH` v14 100% compatible.
- **2026-12-16 Real-Hardware Polish & Fixes**:
  - **Boot & Sleep Ceremonies (`chrono_os.c`)**: Boot animation plays smoothly (70 ms/step, never aborted by held boot/dual-boot keys) and holds the finished screen for **3.0 s** before Home; Sleep ceremony holds the `STANDBY` screen for **1.0 s** followed by a crisp **2× faster 60 fps** horizontal shutter collapse.
  - **Accurate Zelda Game & Watch Keymap + HardFault Fix (`rg_ui_njemu.c`, `rg_ui_njemu.h`, `chrono_os.c`)**: Rebuilt the handheld diagram to match the real Zelda G&W faceplate (`B`/`A` circular red parallel buttons at bottom-right, `SELECT`/`START` horizontal capsule directly above `B`/`A`, `GAME`/`TIME`/`PAUSE` vertical inner-right stack, `POWER` side button nub on upper-right edge, `G&W` top-left emblem, `D-PAD` lower-left, zero-crossing leaders). Fixed HardFault when opening `Controller Keymap` from the Game List drawer by guarding `*_fe_*()` overlay calls (`0x2404bxxx`) behind `overlay_live` (`ACTIVE_FILE != NULL && emu_id matches`) and reading persisted per-ROM settings safely from Bank 2 `odroid_settings_rom_get()`.
  - **Quick Deck & Native 1.0x Lock (`rg_ui_njemu.c`, `common.c`, `common.h`)**: Completely removed game speed adjustment (Quick Deck row, `PAUSE+TIME` macro, toast, legend hints) so all 5 emulators run strictly at rock-solid native **1.0x** sync (with clean integrator reset on Pause Menu resume). Expanded `QUICK DECK` (`178 px`) to display full `"Brightness"` and `"Volume"` labels with right-aligned bars (`rx + 81`), and aligned all 6 `QUICK DECK` rows 1:1 horizontally with the left `ACTIONS` card.
  - **UI Consistency & Navigation (`chrono_os.c`, `scripts/update_githash.sh`)**: Unified the `Continue Playing` 52×62 CPS-1 mini cartridge frame (removed bottom protruding fingers that collided with `"CPS1"`), kept the Cartridge Detail Drawer open when returning via `B` from `Cheats` / `Keymap` / `Cartridge Info` (preserving cursor and refreshing counts/status live), replaced UTF-8 `•` in the `SYSTEM` footer with ASCII `|` (fixing CP1252 garbled glyphs), and removed the legacy `"Rabbit (...)"` prefix from `GIT_HASH`.
- **2026-12-16 Pass 2 — SNES Mode 1 Foreground Occlusion Fix & Unified CHRONO OS Horology UI/UX**:
  - **SNES Mode 1 Foreground Priority Fix (`snes_core/snes_ppu.c`)**: Aligned Mode 1 layer priority tables (normal path + `fused_sub_id` + `fused_m1_bg3_main`) 1:1 with `bsnes` (`bg3_hi=0`: `BG1={6,9}, BG2={5,8}, BG3={1,3}, OBJ={2,4,7,10}`; `bg3_hi=1`: `BG1={5,8}, BG2={4,7}, BG3={1,10}, OBJ={2,3,6,9}`). Fixes *Final Fight 3* (and all Mode 1 SNES games) where sprites walked over foreground BG obstacles (e.g., Stage 1 chain-link fence). Verified via host *Final Fight 3* pixel diff + 100% pass on `make -C linux -f Makefile.snes test`.
  - **Unified Horology Directional Affordance & Hardware Keycap Language (`rg_ui_njemu.h`, `rg_ui_njemu.c`, `chrono_os.c`, `odroid_overlay.c`)**:
    - Exported shared 0-ExtFlash procedural primitives (`njemu_ui_draw_tri_*`, `njemu_ui_draw_dir_keycap`, `njemu_ui_draw_footer_*_hint`, `njemu_ui_draw_val_r`) across the entire OS.
    - **Home Launcher**: Fixed `▌ CONTINUE PLAYING` / `▌ CONSOLES` headers (zero horizontal jump), procedural `◀ ▪ ▬ ▪ ▶` recent carousel, `◀ CONSOLE (n) ▶` dock readout, and context-aware hardware keycap bar (`[▼] Consoles` / `[▲] Recent`).
    - **Split Cartridge Library**: Fixed-width chamfered top console switcher capsule `[ ◀ [icon] CONSOLE [cnt] ▶ ]` (flashes white on active slide direction) + 6-console color-coded jewel pagination track safely clear of the top-right Clock+Battery even at `"100%"` in Bold Font 1; intuitive Nintendo button mapping (`A`/`START` = Start/Resume, `SELECT` = Options Drawer, `B`/`GAME` = Return to Home, `LEFT`/`RIGHT` = Switch Console).
    - **OS-Wide Menu Unification**: Standardized In-Game Action Deck, all In-Game Sub-Sheets (`Input & Turbo`, `Core & Video`, `CPS-1 DIP`, `Live Cheats`), Control Hub, Keymap (`[B] Close`), Watch Mode (`[B] Return  [PWR] Sleep`), and generic Modal Dialogs (`odroid_overlay_draw_dialog` scroll triangles + centered `[A] OK [B] Back` / `[B] Close` footer) to the identical 22 px keycap bar & procedural `◀ val ▶` / `▶` triangle grammar.
- **Verification Status**:
  - ✅ Committed & pushed on `origin/zelda-fc-cps1` (clean working tree, `fceumm-go` submodule 100% clean).
  - ✅ Compiles cleanly with **0 warnings** using system `/usr/bin/arm-none-eabi-gcc` (14.1.0) for 64 MB Dual-Boot Bank 2.
  - ✅ `make check-binary` passes: `[ OK ] SP=0x20020000 Reset=0x0811e64d intflash=162300/262144 extflash=60934888/62914560` + `[ I18N ] OK: 282 non-ASCII glyphs covered`.
  - ✅ Host `Makefile.gen` + `Makefile.snes` regression suites + 1:1 PNG UI previews verified with zero collisions and 0 non-ASCII UI strings.
  - ✅ **Flashed & zero-diff verified (`0it`)** on the physical Zelda Game & Watch!

### Immediate Next Actions When Resuming
1. Continue real-hardware testing of **CHRONO OS** across all 5 consoles and iterate on any visual/UX tweaks requested (always visually verify via host 1:1 PNG preview before reflashing; flash only when user explicitly requests!).
2. Note user direction: User explicitly decided **NOT to pursue GBA** (`不考虑GBA`) and **NOT to include game speed adjustment**; keep focus on rock-solid native 60 FPS across the 5 consoles + CHRONO OS polish.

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
- **`A` / `START` / `SELECT` / `B`**: On Home = `A` launches/opens immediately, `B` opens Cartridge Detail Drawer on Hero; in **Library** = `A` or `START` launches/resumes immediately, `SELECT` opens the **Cartridge Detail Drawer** (New Game, Cheats, Favorite, Delete State, Keymap, Info), `B` (or `GAME`) returns cleanly to Home, and `LEFT`/`RIGHT` switches consoles.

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

### Verified Memory & Flash Footprint (`make check-binary`, 2026-12-19)

| Region | Used | Capacity | Free | Notes |
| :--- | ---: | ---: | ---: | :--- |
| **`flash` (Bank 2 IntFlash)** | **`162,300 B`** | `262,144 B` | **`99,844 B`** | Includes entire CHRONO OS (all logos, cartridges, Home, Library, Control Hub, Action Deck, Watch, Keymap, unified keycaps, `Sans` font, EN/ZH translation tables + 5.6 KB CJK glyph subset) |
| **`extflash` (OSPI @ +4 MB)** | **`60,934,888 B`** | `61,026,304 B` | **`91,416 B`** | Keep all UI assets in Bank 2 IntFlash! |
| **`saveflash`** | `1,884,160 B` | `1,884,160 B` | `0 B` | Unified per-game savestate slots |
| **`dtcram` (0-wait DTCM)** | **`91,856 B`** | `131,072 B` | **`39,216 B`** | Shared with `dtcm_gen` (`23,296 / 40,960 B`) |
| **`ram_uc` (LTDC FB x2)** | `307,200 B` | `307,200 B` | `0 B` | Two 320×240 RGB565 framebuffers |
| **`itcm_nes` / `cps1` / `mvs` / `snes` / `gen`** | `47,008` / `64,056` / `63,656` / `60,152` / `62,744 B` | `65,536 B` | `18.5K` / `1.4K` / `1.9K` / `5.4K` / `2.8K` | Mutually exclusive overlays loaded into ITCM on game launch (always verify with a CLEAN build — stale objects can hide overflows!) |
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
   - Only `96,464 B` remains free in ExtFlash. Keep all UI code, procedural icons, logos, and cartridges inside Bank 2 IntFlash (`111 KB` free).
7. **CRITICAL — Never Call Emulator Overlay Functions (`0x2404bxxx`) From Launcher (`ACTIVE_FILE == NULL`)**:
   - All `*_fe_*()` helpers live in mutually exclusive AXI SRAM overlays (`0x2404bxxx`) that are NOT loaded while in Home/Library/Control Hub. Any Bank 2 UI reachable from the launcher MUST guard overlay calls with `ACTIVE_FILE != NULL && emu_id_for_file(ACTIVE_FILE) == emu_id` and fall back to Bank 2 `odroid_settings_rom_get()`.
8. **Single-Byte CP1252 Font — Pure ASCII Only in UI Strings**:
   - `rg_i18n.c` renders single-byte CP1252 glyphs; multi-byte UTF-8 punctuation (such as `•` or `—`) in UI string literals will display as garbled characters. Use pure ASCII (`|`, `-`, `*`) in all UI strings!

---

## 7. Build, Test, Visual Preview & Flash Playbook

### Environment Setup
```bash
export PATH="/home/star/.local/bin:$PATH"
cd /home/star/work/game_watch/game-and-watch-retro-go
# System /usr/bin/arm-none-eabi-gcc (Fedora 14.1.0) compiles cleanly with 0 warnings (no custom GCC_PATH needed).
```

### 1. Build 64 MB Dual-Boot Bank 2 Firmware & Binary Checks
```bash
make -j8 GNW_TARGET=zelda EXTFLASH_SIZE_MB=64 INTFLASH_BANK=2 EXTFLASH_OFFSET=4194304
make check-binary GNW_TARGET=zelda EXTFLASH_SIZE_MB=64 INTFLASH_BANK=2 EXTFLASH_OFFSET=4194304
```

### 2. Run All 7 Host Regression Test Suites
```bash
make test
# Runs: cps1, nes-fastcore (5 ROM parity + cheat stress), mvs, snes, gen (incl. Contra HC DMA regression), cps1_packer, mvs_packer
```

### 3. Safe Dual-Boot Incremental Flash + Verification (ONLY when user requests!)
```bash
# Step A: Flash Bank 2 IntFlash (0x08100000) + incremental ExtFlash (+4MB offset ONLY — never touches Bank 1 or 0..4MB!)
gnwmanager flash 0x08100000 build/gw_retro_go_intflash.bin \
  -- flash ext build/gw_retro_go_extflash.bin --offset=4194304 \
  -- start 0x08100000

# Step B: Confirm 0 remaining ExtFlash diff blocks & boot Bank 2
gnwmanager flash ext build/gw_retro_go_extflash.bin --offset=4194304 -- start 0x08100000
# Expected output: 0it [00:00, ?it/s]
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
