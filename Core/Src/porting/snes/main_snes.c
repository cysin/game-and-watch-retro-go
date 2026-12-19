#include "build/config.h"

#ifdef ENABLE_EMULATOR_SNES

#include <stdio.h>
#include <string.h>
#include <odroid_system.h>
#include <odroid_overlay.h>
#include "main.h"
#include "gw_buttons.h"
#include "gw_lcd.h"
#include "gw_audio.h"
#include "gw_flash.h"
#include "gw_flash_stream.h"
#include "gw_linker.h"
#include "common.h"
#include "rom_manager.h"
#include "rg_i18n.h"
#include "rg_rtc.h"
#include "gui.h"
#include "appid.h"
#include "main_snes.h"
#include "snes.h"

/* ============================================================================
 * Zero-Extra-RAM OSPI Flash SaveState Adapter (reuses 256 KB block_cache)
 * ========================================================================== */

static bool snes_save_to_flash(const uint8_t *flash_ptr, uint32_t flash_size)
{
    if (!flash_ptr || flash_size < 0x10000u) return false;

    const uint8_t *buf = NULL;
    uint32_t comp_len = snes_save_state_scratch(&buf, flash_size);
    bool ok = false;
    if (comp_len > 0u && buf != NULL) {
        gw_flash_stream_t fs;
        if (gw_flash_stream_open_write(&fs, flash_ptr, flash_size)) {
            ok = gw_flash_stream_write(&fs, buf, comp_len) && gw_flash_stream_flush(&fs);
        }
    }
    snes_save_state_scratch_done();
    return ok;
}

static bool SaveState(char *pathName)
{
    if (!ACTIVE_FILE || !ACTIVE_FILE->save_address) return false;
    bool ok = snes_save_to_flash(ACTIVE_FILE->save_address, ACTIVE_FILE->save_size);
    if (ok) {
        odroid_settings_rom_save_time_set(ACTIVE_FILE->id, rg_rtc_pack_now());
        if (!pathName || strcmp(pathName, "0_defer") != 0) {
            odroid_settings_commit();
        }
    }
    return ok;
}

static bool LoadState(char *pathName)
{
    (void)pathName;
    if (!ACTIVE_FILE || !ACTIVE_FILE->save_address) return false;
    return snes_load_state(ACTIVE_FILE->save_address, ACTIVE_FILE->save_size);
}

/* ============================================================================
 * Live XIP-Safe Cheats (Game Genie / PAR / Compare-Byte)
 * ========================================================================== */

void update_cheats_snes(void)
{
    snes_cheat_clear();
#if CHEAT_CODES == 1
    if (ACTIVE_FILE != NULL) {
        for (int i = 0; i < MAX_CHEAT_CODES && i < ACTIVE_FILE->cheat_count; i++) {
            if (odroid_settings_ActiveGameGenieCodes_is_enabled(ACTIVE_FILE->id, i)) {
                snes_cheat_set((uint32_t)i, ACTIVE_FILE->cheat_codes[i], true);
            }
        }
        snes_cheat_commit();
    }
#endif
}

/* ============================================================================
 * Per-ROM SNES Options, 4 Button Presets & 6-Button Turbo (16 kHz Dedicated Audio)
 *   rom_config_t mapping (0 struct growth):
 *     video_cfg[1:0] = scale_mode (0=4:3, 1=1:1, 2=Full)
 *     video_cfg[3:2] = preset     (0=Action, 1=RPG, 2=Shooter/LR, 3=4-Face)
 *     flags          = ROM_FLAG_PERF_HUD
 * ========================================================================== */

static uint8_t snes_scale_mode      = SNES_SCALE_4_3;
static uint8_t snes_preset          = 0u;
static uint8_t snes_perf_hud        = 0u;
static uint8_t snes_is_pal          = 0u;

static void snes_sync_rom_cfg(void)
{
    if (!ACTIVE_FILE) return;
    rom_config_t *rc = odroid_settings_rom_get(ACTIVE_FILE->id);
    if (!rc) return;
    rc->video_cfg = (uint8_t)((snes_scale_mode & 3u) | ((snes_preset & 3u) << 2));
    if (snes_perf_hud)   rc->flags |= ROM_FLAG_PERF_HUD;
    else                 rc->flags &= (uint16_t)~ROM_FLAG_PERF_HUD;
}

uint8_t snes_fe_get_scale_mode(void) { return snes_scale_mode; }
void snes_fe_set_scale_mode(uint8_t mode) {
    snes_scale_mode = (mode % 3u);
    snes_set_scale_mode(snes_scale_mode);
    snes_sync_rom_cfg();
}

uint8_t snes_fe_get_preset(void) { return snes_preset; }
void snes_fe_set_preset(uint8_t preset) {
    snes_preset = preset & 3u;
    snes_sync_rom_cfg();
}

bool snes_fe_get_perf_hud(void) { return snes_perf_hud != 0u; }
void snes_fe_set_perf_hud(bool on) {
    snes_perf_hud = on ? 1u : 0u;
    snes_sync_rom_cfg();
}

void snes_fe_reset_game(void)
{
    snes_reset();
    update_cheats_snes();
}

/* Auto-pick smart default preset for recognized game titles on first launch */
static uint8_t snes_default_preset_for_rom(const char *title)
{
    if (!title) return 0u;
    if (strstr(title, "ZELDA") || strstr(title, "CHRONO") || strstr(title, "FINAL FANTASY")) {
        return 1u; /* Preset 1: RPG / Adventure (B=B, A=A, SEL=Sel, STA=Start, G=Y, T=X) */
    }
    if (strstr(title, "METROID") || strstr(title, "F-ZERO") || strstr(title, "MARIO KART")) {
        return 2u; /* Preset 2: Shooter / L-R Heavy */
    }
    return 0u; /* Preset 0: Action / Platformer (B=Y, A=B, SEL=X, STA=A, G=R, T=Start) */
}

/* Map Zelda G&W 6 physical gameplay buttons -> 8 SNES buttons.
 * Physical Turbo has already been applied to `js`; `raw` preserves chord combos cleanly! */
static uint16_t build_snes_input(const odroid_gamepad_state_t *js, const odroid_gamepad_state_t *raw)
{
    uint16_t pad = 0u;

    if (js->values[ODROID_INPUT_UP])    pad |= SNES_BTN_UP;
    if (js->values[ODROID_INPUT_DOWN])  pad |= SNES_BTN_DOWN;
    if (js->values[ODROID_INPUT_LEFT])  pad |= SNES_BTN_LEFT;
    if (js->values[ODROID_INPUT_RIGHT]) pad |= SNES_BTN_RIGHT;

    bool phys_b   = js->values[ODROID_INPUT_B]      != 0;
    bool phys_a   = js->values[ODROID_INPUT_A]      != 0;
    bool phys_sel = js->values[ODROID_INPUT_Y]      != 0; /* Physical SELECT */
    bool phys_sta = js->values[ODROID_INPUT_X]      != 0; /* Physical START */
    bool phys_gm  = js->values[ODROID_INPUT_START]  != 0; /* Physical GAME */
    bool phys_tm  = js->values[ODROID_INPUT_SELECT] != 0; /* Physical TIME */

    bool raw_sel  = raw->values[ODROID_INPUT_Y]      != 0;
    bool raw_sta  = raw->values[ODROID_INPUT_X]      != 0;
    bool raw_gm   = raw->values[ODROID_INPUT_START]  != 0;
    bool raw_tm   = raw->values[ODROID_INPUT_SELECT] != 0;

    switch (snes_preset) {
        case 0u: /* Action / Platformer: SMW, Contra III, Castlevania IV, Gradius III, TMNT IV, FF3 */
            if (raw_gm && raw_tm) {
                pad |= SNES_BTN_SELECT;
            } else if (raw_sel && raw_gm) {
                pad |= SNES_BTN_L;
            } else {
                if (phys_b)   pad |= SNES_BTN_Y;
                if (phys_a)   pad |= SNES_BTN_B;
                if (phys_sel) pad |= SNES_BTN_X;
                if (phys_sta) pad |= SNES_BTN_A;
                if (phys_gm)  pad |= SNES_BTN_R;
                if (phys_tm)  pad |= SNES_BTN_START;
            }
            break;

        case 1u: /* RPG / Adventure: Zelda ALttP, Chrono Trigger, FF6 */
            if (raw_gm && raw_tm) {
                pad |= SNES_BTN_L | SNES_BTN_R;
            } else {
                if (phys_b)   pad |= SNES_BTN_B;
                if (phys_a)   pad |= SNES_BTN_A;
                if (phys_sel) pad |= SNES_BTN_SELECT;
                if (phys_sta) pad |= SNES_BTN_START;
                if (phys_gm)  pad |= SNES_BTN_Y;
                if (phys_tm)  pad |= SNES_BTN_X;
            }
            break;

        case 2u: /* Shooter / L-R Heavy: Super Metroid, Contra III Lock, F-Zero */
            if (raw_gm && raw_tm) {
                pad |= SNES_BTN_SELECT;
            } else if (raw_sel && raw_sta) {
                pad |= SNES_BTN_X;
            } else {
                if (phys_b)   pad |= SNES_BTN_Y;
                if (phys_a)   pad |= SNES_BTN_B;
                if (phys_sel) pad |= SNES_BTN_L;
                if (phys_sta) pad |= SNES_BTN_R;
                if (phys_gm)  pad |= SNES_BTN_A;
                if (phys_tm)  pad |= SNES_BTN_START;
            }
            break;

        default: /* Preset 3: 4-Face Classic */
            if (raw_sel && raw_gm) {
                pad |= SNES_BTN_L;
            } else if (raw_sta && raw_tm) {
                pad |= SNES_BTN_R;
            } else {
                if (phys_b)   pad |= SNES_BTN_Y;
                if (phys_a)   pad |= SNES_BTN_B;
                if (phys_sel) pad |= SNES_BTN_X;
                if (phys_sta) pad |= SNES_BTN_A;
                if (phys_gm)  pad |= SNES_BTN_SELECT;
                if (phys_tm)  pad |= SNES_BTN_START;
            }
            break;
    }

    return pad;
}

static void draw_snes_perf_hud(bool muted)
{
    if (!snes_perf_hud) return;
    static char hud[44];
    static uint8_t hud_tick = 0;
    if ((hud_tick++ & 7u) == 0u || hud[0] == '\0') {
        snprintf(hud, sizeof(hud), "%s %uM V%u C:%u%% W:%u%% %s",
                 odroid_settings_console_region_jp_get() ? "SFC" : "SNES",
                 (unsigned)power_get_sysclk_mhz(),
                 (unsigned)power_get_vos_level(),
                 (unsigned)common_emu_dvfs_get_busy_pct(),
                 (unsigned)common_cpumon_get_wfi_pct(),
                 muted ? "MUTE" : "16k");
    }
    odroid_overlay_draw_perf_hud(hud);
}

static void snes_repaint_menu_bg(void)
{
    snes_repaint(lcd_get_active_buffer(), GW_LCD_WIDTH);
}

/* ============================================================================
 * Main Retro-Go Application Entry for Super NES
 * ========================================================================== */

int app_main_snes(uint8_t load_state, uint8_t start_paused, uint8_t save_slot)
{
    odroid_gamepad_state_t joystick;
    snes_rom_info_t rom_info;

    lcd_clear_buffers();
    common_emu_frame_loop_reset();
    common_emu_state.pause_after_frames = start_paused ? 2 : 0;

    if (!snes_init(ROM_DATA, ROM_DATA_LENGTH)) {
        odroid_overlay_alert("Invalid SNES / .snesx ROM!");
        odroid_system_switch_app(0);
        return 0;
    }
    snes_get_rom_info(&rom_info);
    snes_is_pal = rom_info.is_pal ? 1u : 0u;

    /* Per-ROM persistent config init & load */
    uint8_t def_preset = snes_default_preset_for_rom(rom_info.title);
    uint8_t def_vcfg   = (uint8_t)(SNES_SCALE_4_3 | (def_preset << 2));
    rom_config_t *rc_pre = odroid_settings_rom_get(ACTIVE_FILE->id);
    bool first_init = (rc_pre != NULL) && ((rc_pre->flags & ROM_FLAG_CONFIGURED) == 0u);
    odroid_settings_rom_ensure_init(ACTIVE_FILE->id, true, def_vcfg);

    rom_config_t *rc = odroid_settings_rom_get(ACTIVE_FILE->id);
    if (rc && first_init) {
        rc->turbo_ext = 0u; /* Extra physical button Turbo off */
    }
    if (rc) {
        snes_scale_mode = (rc->video_cfg & 3u) % 3u;
        snes_preset     = (rc->video_cfg >> 2) & 3u;
        snes_perf_hud   = (rc->flags & ROM_FLAG_PERF_HUD) ? 1u : 0u;
    } else {
        snes_scale_mode = SNES_SCALE_4_3;
        snes_preset     = def_preset;
        snes_perf_hud   = 0u;
    }

    snes_set_scale_mode(snes_scale_mode);
    snes_set_audio_mode(SNES_AUDIO_16K);

    uint32_t samples_per_frame = snes_is_pal ? 320u : 267u;
    odroid_system_init(APPID_SNES, (int)SAI_AUDIO_FREQUENCY_16K);
    odroid_system_emu_init(&LoadState, &SaveState, NULL);

    uint32_t fps = snes_is_pal ? 50u : 60u;
    lcd_set_refresh_rate(fps);
    /* Match exact SAI DMA half-buffer period (267/16000 = 16.6875 ms -> 1669; PAL 320/16000 = 20.0 ms -> 2000)
     * so frame_integrator never drifts into false frame-skips / DMA audio pops! */
    common_emu_state.frame_time_10us = snes_is_pal ? 2000u : 1669u;

    audio_start_playing((uint16_t)samples_per_frame);

    if (load_state) {
#if OFF_SAVESTATE == 1
        if (save_slot == 1) {
            snes_load_state((const uint8_t *)&__OFFSAVEFLASH_START__, ACTIVE_FILE->save_size);
        } else
#endif
        {
            LoadState("");
        }
    }

    update_cheats_snes();

    /* Start at P4 280 MHz for smooth IPL boot; Auto-DVFS scales down automatically */
    common_emu_dvfs_reset(POWER_TIER_P4_280M);

    /* Private frame audio scratch (640 B): avoids overwriting live SAI DMA half-buffer on spikes */
    int16_t audio_tmp[320];
    uint32_t last_audio_dma = dma_counter - 1u;
    uint8_t  consec_skips   = 0u;

    while (1) {
        wdog_refresh();

        bool draw_frame = common_emu_frame_loop();
        /* Never draw into the active buffer while LTDC still has a pending VBlank swap.
         * If LTDC is already approaching VBlank reload (lines 232..247), wait the sub-ms
         * remainder for VBR to clear instead of locking onto 30 FPS even-frame skip! */
        if (draw_frame && lcd_is_swap_pending()) {
            uint32_t cur_y = lcd_get_pixel_position() & 0xFFFFu;
            if (cur_y >= 232u && cur_y < GW_LCD_RELOAD_LINE) {
                lcd_sleep_while_swap_pending();
            } else {
                draw_frame = false;
            }
        }
        /* Hard liveness guarantee: NEVER skip more than 1 consecutive video frame!
         * Prevents any permanent frozen-screen deadlock during sustained >16.68 ms blasts
         * (e.g. Contra III Bomb HDMA), guaranteeing >=30 FPS even on worst spikes. */
        if (!draw_frame && consec_skips >= 1u) {
            lcd_sleep_while_swap_pending();
            draw_frame = true;
        }
        consec_skips = draw_frame ? 0u : (uint8_t)(consec_skips + 1u);

        odroid_input_read_gamepad(&joystick);
        common_emu_input_loop(&joystick, NULL, &snes_repaint_menu_bg);
        odroid_gamepad_state_t raw_js = joystick;
        common_emu_input_loop_handle_turbo(&joystick);

        common_emu_clear_dwt_cycles();

        snes_set_joypad(build_snes_input(&joystick, &raw_js), 0u);

        bool muted = common_emu_sound_loop_is_muted();
        snes_set_mute(muted);
        uint16_t audio_len = muted ? (uint16_t)samples_per_frame : audio_get_buffer_length();
        if (audio_len > 320u) audio_len = 320u;
        if (!muted) {
            snes_set_volume_scale((uint16_t)common_emu_sound_get_volume());
        }

        uint16_t *fb = draw_frame ? lcd_get_active_buffer() : NULL;
        snes_run_frame(fb, GW_LCD_WIDTH, muted ? NULL : audio_tmp, (uint32_t)audio_len);

        if (draw_frame) {
            common_ingame_overlay();
        }

        /* Capture true CPU work cycles BEFORE sleeping for SAI DMA / VBlank */
        uint32_t busy_cycles = common_emu_get_dwt_cycles();

        /* Arm LTDC VBlank swap BEFORE sleeping for SAI DMA (multisync locks to line 248) */
        if (draw_frame) {
            draw_snes_perf_hud(muted);
            lcd_swap();
        }

        if (!muted) {
            /* Never overwrite an unplayed DMA half-buffer at 1x speed.
             * Whenever we arrive before the next DMA tick (waited in WFI), we are fully
             * caught up to real-time audio pacing -> reset frame_integrator so 60 FPS resumes! */
            bool waited_dma = false;
            while (dma_counter == last_audio_dma && audio_is_hw_active()) {
                waited_dma = true;
                cpumon_sleep();
            }
            if (waited_dma) {
                common_emu_frame_loop_reset_integrator();
            }
            memcpy(audio_get_active_buffer(), audio_tmp, (size_t)audio_len * sizeof(int16_t));
            last_audio_dma = dma_counter;
            common_emu_sound_sync_mark_dma();
        } else {
            common_emu_sound_sync(false);
        }

        /* Keep unmuted SNES at P4 280 MHz (eliminates 224->280M PLL1/VOS/OSPI re-lock stalls
         * & frame-spike audio underruns during opening fades/Color Math while still using WFI sleep);
         * muted gameplay still scales all the way down to P1 88 MHz for battery life. */
        common_emu_dvfs_update(busy_cycles, !draw_frame,
                               muted ? POWER_TIER_P1_84M : POWER_TIER_P4_280M,
                               POWER_TIER_P4_280M);
    }

    return 0;
}

#endif /* ENABLE_EMULATOR_SNES */
