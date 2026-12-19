#include "build/config.h"

#ifdef ENABLE_EMULATOR_GEN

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
#include "main_gen.h"
#include "gen.h"

/* ============================================================================
 * Zero-Extra-RAM OSPI Flash SaveState Adapter (reuses 384 KB ROM cache scratch)
 * ========================================================================== */

static bool gen_save_to_flash(const uint8_t *flash_ptr, uint32_t flash_size)
{
    if (!flash_ptr || flash_size < 0x10000u) return false;

    const uint8_t *buf = NULL;
    uint32_t comp_len = gen_save_state_scratch(&buf, flash_size);
    bool ok = false;
    if (comp_len > 0u && buf != NULL) {
        gw_flash_stream_t fs;
        if (gw_flash_stream_open_write(&fs, flash_ptr, flash_size)) {
            ok = gw_flash_stream_write(&fs, buf, comp_len) && gw_flash_stream_flush(&fs);
        }
    }
    gen_save_state_scratch_done();
    return ok;
}

static bool SaveState(char *pathName)
{
    if (!ACTIVE_FILE || !ACTIVE_FILE->save_address) return false;
    bool ok = gen_save_to_flash(ACTIVE_FILE->save_address, ACTIVE_FILE->save_size);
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
    return gen_load_state(ACTIVE_FILE->save_address, ACTIVE_FILE->save_size);
}

/* ============================================================================
 * Live XIP-Safe Cheats (MD Game Genie XXXX-XXXX & PAR XXXXXX:YYYY / :YY)
 * ========================================================================== */

void update_cheats_gen(void)
{
    gen_cheat_clear();
#if CHEAT_CODES == 1
    if (ACTIVE_FILE != NULL) {
        for (int i = 0; i < MAX_CHEAT_CODES && i < ACTIVE_FILE->cheat_count; i++) {
            if (odroid_settings_ActiveGameGenieCodes_is_enabled(ACTIVE_FILE->id, i)) {
                gen_cheat_set((uint32_t)i, ACTIVE_FILE->cheat_codes[i], true);
            }
        }
        gen_cheat_commit();
    }
#endif
}

/* ============================================================================
 * Per-ROM Genesis Options, 4 Button Presets (3-Btn & 6-Btn) & 6-Key Turbo
 *   rom_config_t mapping (0 struct growth):
 *     video_cfg[0]   = scale_mode (0=Full 320, 1=1:1 H32)
 *     video_cfg[1]   = pad_type   (0=3-Btn, 1=6-Btn)
 *     video_cfg[3:2] = preset     (0=Action, 1=ABC, 2=6-Btn Fighter, 3=Alt)
 *     video_cfg[5:4] = region     (0=Auto, 1=US, 2=JP, 3=PAL)
 *     flags          = ROM_FLAG_PERF_HUD
 * ========================================================================== */

static uint8_t gen_scale_mode = GEN_SCALE_FULL;
static uint8_t gen_pad_type   = GEN_PAD_6BTN;
static uint8_t gen_preset     = 0u;
static uint8_t gen_region     = GEN_REGION_AUTO;
static uint8_t gen_perf_hud   = 0u;
static uint8_t gen_region_dirty = 0u;

/* Private frame audio scratch in AXI RAM_EMU (0 bytes of DTCM stack!) */
static int16_t s_gen_audio_tmp[1088];

static void gen_sync_rom_cfg(void)
{
    if (!ACTIVE_FILE) return;
    rom_config_t *rc = odroid_settings_rom_get(ACTIVE_FILE->id);
    if (!rc) return;
    rc->video_cfg = (uint8_t)((gen_scale_mode & 1u) |
                              ((gen_pad_type & 1u) << 1) |
                              ((gen_preset & 3u) << 2) |
                              ((gen_region & 3u) << 4));
    if (gen_perf_hud) rc->flags |= ROM_FLAG_PERF_HUD;
    else              rc->flags &= (uint16_t)~ROM_FLAG_PERF_HUD;
}

uint8_t gen_fe_get_scale_mode(void) { return gen_scale_mode; }
void gen_fe_set_scale_mode(uint8_t mode)
{
    gen_scale_mode = mode & 1u;
    gen_set_scale_mode(gen_scale_mode);
    gen_sync_rom_cfg();
}

uint8_t gen_fe_get_pad_type(void) { return gen_pad_type; }
void gen_fe_set_pad_type(uint8_t pad_type)
{
    gen_pad_type = pad_type & 1u;
    gen_set_pad_type(gen_pad_type);
    gen_sync_rom_cfg();
}

uint8_t gen_fe_get_preset(void) { return gen_preset; }
void gen_fe_set_preset(uint8_t preset)
{
    gen_preset = preset & 3u;
    if (gen_preset == 2u) {
        gen_pad_type = GEN_PAD_6BTN;
        gen_set_pad_type(gen_pad_type);
    }
    gen_sync_rom_cfg();
}

uint8_t gen_fe_get_region(void) { return gen_region; }
void gen_fe_set_region(uint8_t region)
{
    gen_region = region & 3u;
    gen_set_region(gen_region);
    gen_region_dirty = 1u;
    gen_sync_rom_cfg();
}

bool gen_fe_get_perf_hud(void) { return gen_perf_hud != 0u; }
void gen_fe_set_perf_hud(bool on)
{
    gen_perf_hud = on ? 1u : 0u;
    gen_sync_rom_cfg();
}

void gen_fe_reset_game(void)
{
    gen_reset(true);
    update_cheats_gen();
}

static uint8_t gen_default_preset_for_rom(const char *title)
{
    if (!title) return 0u;
    if (strstr(title, "STREET FIGHTER") || strstr(title, "MORTAL KOMBAT") ||
        strstr(title, "ETERNAL CHAMP") || strstr(title, "COMIX ZONE")) {
        return 2u; /* 6-Button Fighter preset */
    }
    return 0u; /* Preset 0: Action/Platformer (B=MD B Action, A=MD C Jump, SEL=MD A, STA=Start) */
}

static uint16_t build_gen_input(const odroid_gamepad_state_t *js, const odroid_gamepad_state_t *raw)
{
    uint16_t pad = 0u;

    if (js->values[ODROID_INPUT_UP])    pad |= GEN_BTN_UP;
    if (js->values[ODROID_INPUT_DOWN])  pad |= GEN_BTN_DOWN;
    if (js->values[ODROID_INPUT_LEFT])  pad |= GEN_BTN_LEFT;
    if (js->values[ODROID_INPUT_RIGHT]) pad |= GEN_BTN_RIGHT;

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

    switch (gen_preset) {
    case 0u: /* Action / Platformer (CPS1/SNES habit: B=Action(MD B), A=Jump(MD C)) */
        if (phys_b)   pad |= GEN_BTN_B;
        if (phys_a)   pad |= GEN_BTN_C;
        if (phys_sel) pad |= GEN_BTN_A;
        if (phys_sta) pad |= GEN_BTN_START;
        if (phys_gm)  pad |= GEN_BTN_A;
        if (phys_tm)  pad |= GEN_BTN_START;
        break;

    case 1u: /* ABC Classic (B=MD A, A=MD B, SEL=MD C, STA=Start) */
        if (phys_b)   pad |= GEN_BTN_A;
        if (phys_a)   pad |= GEN_BTN_B;
        if (phys_sel) pad |= GEN_BTN_C;
        if (phys_sta) pad |= GEN_BTN_START;
        if (phys_gm)  pad |= GEN_BTN_C;
        if (phys_tm)  pad |= GEN_BTN_START;
        break;

    case 2u: /* 6-Button Fighter (B=B, A=C, SEL=A, STA=Y, GAME=X, TIME=Z, G+T=Start, S+S=Mode) */
        if (raw_gm && raw_tm) {
            pad |= GEN_BTN_START;
        } else if (raw_sel && raw_sta) {
            pad |= GEN_BTN_MODE;
        } else {
            if (phys_b)   pad |= GEN_BTN_B;
            if (phys_a)   pad |= GEN_BTN_C;
            if (phys_sel) pad |= GEN_BTN_A;
            if (phys_sta) pad |= GEN_BTN_Y;
            if (phys_gm)  pad |= GEN_BTN_X;
            if (phys_tm)  pad |= GEN_BTN_Z;
        }
        break;

    default: /* Preset 3: Alt 3-Btn (B=C, A=B, SEL=A, STA=Start, GAME=Mode, TIME=Start) */
        if (phys_b)   pad |= GEN_BTN_C;
        if (phys_a)   pad |= GEN_BTN_B;
        if (phys_sel) pad |= GEN_BTN_A;
        if (phys_sta) pad |= GEN_BTN_START;
        if (phys_gm)  pad |= GEN_BTN_MODE;
        if (phys_tm)  pad |= GEN_BTN_START;
        break;
    }

    return pad;
}

static void draw_gen_perf_hud(bool muted)
{
    if (!gen_perf_hud) return;
    static char hud[44];
    static uint8_t hud_tick = 0;
    if ((hud_tick++ & 7u) == 0u || hud[0] == '\0') {
        snprintf(hud, sizeof(hud), "%s %uM V%u C:%u%% W:%u%% %s",
                 odroid_settings_console_region_jp_get() ? "MD" : "GEN",
                 (unsigned)power_get_sysclk_mhz(),
                 (unsigned)power_get_vos_level(),
                 (unsigned)common_emu_dvfs_get_busy_pct(),
                 (unsigned)common_cpumon_get_wfi_pct(),
                 muted ? "MUTE" : "53k");
    }
    odroid_overlay_draw_perf_hud(hud);
}

static void gen_repaint_menu_bg(void)
{
    gen_repaint(lcd_get_active_buffer(), GW_LCD_WIDTH);
}

static uint32_t gen_reconfigure_av_timing(void)
{
    bool pal = gen_is_pal();
    uint32_t rate = gen_get_audio_rate();
    uint32_t samples_per_frame = pal ? 1056u : 888u; /* 52781/50=1055.62, 53267/60=887.78 */
    uint32_t fps = pal ? 50u : 60u;

    lcd_set_refresh_rate(fps);
    /* Exact SAI half-buffer period in 10 us units: 888/53267=1667, 1056/52781=2001 */
    common_emu_state.frame_time_10us = pal ? 2001u : 1667u;
    audio_set_configured_frequency(rate);
    audio_start_playing((uint16_t)samples_per_frame);
    return samples_per_frame;
}

/* ============================================================================
 * Main Retro-Go Application Entry for Sega Genesis / Mega Drive
 * ========================================================================== */

int app_main_gen(uint8_t load_state, uint8_t start_paused, uint8_t save_slot)
{
    odroid_gamepad_state_t joystick;
    gen_rom_info_t rom_info;

    lcd_clear_buffers();
    common_emu_frame_loop_reset();
    common_emu_state.pause_after_frames = start_paused ? 2 : 0;

    if (!gen_init(ROM_DATA, ROM_DATA_LENGTH)) {
        odroid_overlay_alert("Invalid Genesis / .mdx ROM!");
        odroid_system_switch_app(0);
        return 0;
    }
    gen_get_rom_info(&rom_info);

    /* Per-ROM persistent config init & load */
    uint8_t def_preset = gen_default_preset_for_rom(rom_info.title);
    uint8_t def_vcfg   = (uint8_t)(GEN_SCALE_FULL | (GEN_PAD_6BTN << 1) |
                                   ((def_preset & 3u) << 2) | (GEN_REGION_AUTO << 4));
    rom_config_t *rc_pre = odroid_settings_rom_get(ACTIVE_FILE->id);
    bool first_init = (rc_pre != NULL) && ((rc_pre->flags & ROM_FLAG_CONFIGURED) == 0u);
    odroid_settings_rom_ensure_init(ACTIVE_FILE->id, true, def_vcfg);

    rom_config_t *rc = odroid_settings_rom_get(ACTIVE_FILE->id);
    if (rc && first_init) {
        rc->turbo_ext = 0u;
    }
    if (rc) {
        gen_scale_mode = rc->video_cfg & 1u;
        gen_pad_type   = (rc->video_cfg >> 1) & 1u;
        gen_preset     = (rc->video_cfg >> 2) & 3u;
        gen_region     = (rc->video_cfg >> 4) & 3u;
        gen_perf_hud   = (rc->flags & ROM_FLAG_PERF_HUD) ? 1u : 0u;
    } else {
        gen_scale_mode = GEN_SCALE_FULL;
        gen_pad_type   = GEN_PAD_6BTN;
        gen_preset     = def_preset;
        gen_region     = GEN_REGION_AUTO;
        gen_perf_hud   = 0u;
    }

    gen_set_scale_mode(gen_scale_mode);
    gen_set_pad_type(gen_pad_type);
    gen_set_region(gen_region);
    gen_region_dirty = 0u;

    odroid_system_init(APPID_GEN, (int)gen_get_audio_rate());
    odroid_system_emu_init(&LoadState, &SaveState, NULL);

    uint32_t samples_per_frame = gen_reconfigure_av_timing();

    if (load_state) {
#if OFF_SAVESTATE == 1
        if (save_slot == 1) {
            gen_load_state((const uint8_t *)&__OFFSAVEFLASH_START__, ACTIVE_FILE->save_size);
        } else
#endif
        {
            LoadState("");
        }
    }

    update_cheats_gen();

    common_emu_dvfs_reset(POWER_TIER_P4_280M);

    uint32_t last_audio_dma = dma_counter - 1u;
    uint8_t  consec_skips   = 0u;

    while (1) {
        wdog_refresh();

        if (gen_region_dirty) {
            gen_region_dirty = 0u;
            samples_per_frame = gen_reconfigure_av_timing();
            common_emu_frame_loop_reset_integrator();
        }

        bool draw_frame = common_emu_frame_loop();
        if (draw_frame && lcd_is_swap_pending()) {
            /* If LTDC is already approaching VBlank reload (lines 232..247, e.g. muted sync at
             * line 239 or multisync waking slightly before line 248), wait the sub-millisecond
             * remainder for VBR to clear instead of locking onto 30 FPS even-frame skip! */
            uint32_t cur_y = lcd_get_pixel_position() & 0xFFFFu;
            if (cur_y >= 232u && cur_y < GW_LCD_RELOAD_LINE) {
                lcd_sleep_while_swap_pending();
            } else {
                draw_frame = false;
            }
        }
        /* Anti-deadlock liveness guarantee: never skip >1 consecutive video frame */
        if (!draw_frame && consec_skips >= 1u) {
            lcd_sleep_while_swap_pending();
            draw_frame = true;
        }
        consec_skips = draw_frame ? 0u : (uint8_t)(consec_skips + 1u);

        odroid_input_read_gamepad(&joystick);
        common_emu_input_loop(&joystick, NULL, &gen_repaint_menu_bg);
        odroid_gamepad_state_t raw_js = joystick;
        common_emu_input_loop_handle_turbo(&joystick);

        common_emu_clear_dwt_cycles();

        gen_set_joypad(build_gen_input(&joystick, &raw_js), 0u);

        bool muted = common_emu_sound_loop_is_muted();
        gen_set_mute(muted);
        uint16_t audio_len = muted ? (uint16_t)samples_per_frame : audio_get_buffer_length();
        if (audio_len > 1088u) audio_len = 1088u;
        if (!muted) {
            gen_set_volume_scale((uint16_t)common_emu_sound_get_volume());
        }

        uint16_t *fb = draw_frame ? lcd_get_active_buffer() : NULL;
        gen_run_frame(fb, GW_LCD_WIDTH, muted ? NULL : s_gen_audio_tmp, (uint32_t)audio_len);

        if (draw_frame) {
            common_ingame_overlay();
        }

        /* Capture true CPU work cycles BEFORE sleeping for SAI DMA / VBlank */
        uint32_t busy_cycles = common_emu_get_dwt_cycles();

        /* Arm LTDC VBlank swap BEFORE sleeping for SAI DMA (which multisync locks to
         * GW_LCD_RELOAD_LINE = 248). Calling lcd_swap() after SAI DMA misses line 248
         * and permanently locks lcd_is_swap_pending() into 30 FPS even-frame skip! */
        if (draw_frame) {
            draw_gen_perf_hud(muted);
            lcd_swap();
        }

        if (!muted) {
            bool waited_dma = false;
            while (dma_counter == last_audio_dma && audio_is_hw_active()) {
                waited_dma = true;
                cpumon_sleep();
            }
            if (waited_dma) {
                common_emu_frame_loop_reset_integrator();
            }
            memcpy(audio_get_active_buffer(), s_gen_audio_tmp, (size_t)audio_len * sizeof(int16_t));
            last_audio_dma = dma_counter;
            common_emu_sound_sync_mark_dma();
        } else {
            common_emu_sound_sync(false);
        }

        /* Auto-DVFS: P2 144M..P4 280M when unmuted, all the way down to P1 84M when muted! */
        common_emu_dvfs_update(busy_cycles, !draw_frame,
                               muted ? POWER_TIER_P1_84M : POWER_TIER_P2_144M,
                               POWER_TIER_P4_280M);
    }

    return 0;
}

#endif /* ENABLE_EMULATOR_GEN */
