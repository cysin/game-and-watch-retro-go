#include "build/config.h"

#ifdef ENABLE_EMULATOR_CPS1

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
#include "main_cps1.h"
#include "cps1.h"

/* ============================================================================
 * 256-Byte Streaming OSPI Flash Adapter (via shared gw_flash_stream)
 * ========================================================================== */

static int flash_stream_write(void *ctx, const void *buf, uint32_t len)
{
    return gw_flash_stream_write((gw_flash_stream_t *)ctx, buf, len) ? 1 : 0;
}

static int flash_stream_read(void *ctx, void *buf, uint32_t len)
{
    return gw_flash_stream_read((gw_flash_stream_t *)ctx, buf, len) ? 1 : 0;
}

static bool cps1_save_to_flash(const uint8_t *flash_ptr, uint32_t flash_size)
{
    if (!flash_ptr || flash_size < 0x8000u) return false;
    gw_flash_stream_t fs;
    if (!gw_flash_stream_open_write(&fs, flash_ptr, flash_size)) return false;

    cps1_stream_io_t io = { NULL, flash_stream_write, &fs };
    int ok = cps1_state_save(&io);
    if (ok) ok = gw_flash_stream_flush(&fs) ? 1 : 0;
    return ok != 0;
}

static bool cps1_load_from_flash(const uint8_t *flash_ptr, uint32_t flash_size)
{
    if (!flash_ptr || flash_size < 0x8000u) return false;
    gw_flash_stream_t fs;
    gw_flash_stream_open_read(&fs, flash_ptr, flash_size);

    cps1_stream_io_t io = { flash_stream_read, NULL, &fs };
    return cps1_state_load(&io) != 0;
}

static bool SaveState(char *pathName)
{
    (void)pathName;
    if (!ACTIVE_FILE || !ACTIVE_FILE->save_address) return false;
    bool ok = cps1_save_to_flash(ACTIVE_FILE->save_address, ACTIVE_FILE->save_size);
    if (ok) {
        odroid_settings_rom_save_time_set(ACTIVE_FILE->id, rg_rtc_pack_now());
        odroid_settings_commit();
    }
    return ok;
}

static bool LoadState(char *pathName)
{
    (void)pathName;
    if (!ACTIVE_FILE || !ACTIVE_FILE->save_address) return false;
    return cps1_load_from_flash(ACTIVE_FILE->save_address, ACTIVE_FILE->save_size);
}

/* ============================================================================
 * Live In-Game Cheats (called from odroid_overlay.c cheat dialog immediately!)
 * ========================================================================== */

void update_cheats_cps1(void)
{
    cps1_cheat_clear();
#if CHEAT_CODES == 1
    if (ACTIVE_FILE != NULL) {
        for (int i = 0; i < MAX_CHEAT_CODES && i < ACTIVE_FILE->cheat_count; i++) {
            if (odroid_settings_ActiveGameGenieCodes_is_enabled(ACTIVE_FILE->id, i)) {
                cps1_cheat_add_string(ACTIVE_FILE->cheat_codes[i]);
            }
        }
    }
#endif
}

/* ============================================================================
 * CPS1 In-Game Options & Zelda Ergonomic Controls
 * ========================================================================== */

static cps1_display_mode_t cps1_disp_mode   = CPS1_DISP_FIT_6_5;
static uint8_t             cps1_dial_mode   = 0; /* 0=GAME/TIME buttons, 1=Auto-Aim */
static uint8_t             cps1_perf_hud    = 0; /* 0=Off, 1=Show FPS/WFI% */
static uint8_t             cps1_swap_ab     = 0; /* 0=B:Btn1 A:Btn2 (default), 1=A:Btn1 B:Btn2 */
static uint8_t             cps1_serv_frames = 0; /* Pulses CPS1_BTN_SERV into QSound Test Menu */
static int16_t             cps1_auto_angle  = 0;

static void cps1_sync_rom_cfg(void)
{
    if (!ACTIVE_FILE) return;
    rom_config_t *rc = odroid_settings_rom_get(ACTIVE_FILE->id);
    if (!rc) return;
    rc->video_cfg = (uint8_t)(cps1_disp_mode & 3u);
    if (cps1_dial_mode) rc->flags |= ROM_FLAG_DIAL_AUTO;
    else                rc->flags &= (uint16_t)~ROM_FLAG_DIAL_AUTO;
    if (cps1_perf_hud)  rc->flags |= ROM_FLAG_PERF_HUD;
    else                rc->flags &= (uint16_t)~ROM_FLAG_PERF_HUD;
    if (cps1_swap_ab)   rc->flags |= ROM_FLAG_SWAP_AB;
    else                rc->flags &= (uint16_t)~ROM_FLAG_SWAP_AB;
}

static void cps1_apply_rom_dips(void)
{
    uint8_t def[3];
    cps1_get_default_dips(def);
    rom_config_t *rc = ACTIVE_FILE ? odroid_settings_rom_get(ACTIVE_FILE->id) : NULL;
    if (rc && (rc->flags & ROM_FLAG_DIP_CUSTOM)) {
        cps1_set_dip(0, rc->dip[0]);
        cps1_set_dip(1, rc->dip[1]);
        cps1_set_dip(2, rc->dip[2]);
    } else {
        cps1_set_dip(0, def[0]);
        cps1_set_dip(1, def[1]);
        cps1_set_dip(2, def[2]);
    }
}

uint8_t cps1_fe_get_disp_mode(void) { return (uint8_t)cps1_disp_mode; }
void cps1_fe_set_disp_mode(uint8_t mode) {
    cps1_disp_mode = (cps1_display_mode_t)(mode & 3u);
    cps1_sync_rom_cfg();
}
uint8_t cps1_fe_get_dial_mode(void) { return cps1_dial_mode; }
void cps1_fe_set_dial_mode(uint8_t mode) {
    cps1_dial_mode = mode ? 1u : 0u;
    cps1_sync_rom_cfg();
}
bool cps1_fe_get_perf_hud(void) { return cps1_perf_hud != 0u; }
void cps1_fe_set_perf_hud(bool on) {
    cps1_perf_hud = on ? 1u : 0u;
    cps1_sync_rom_cfg();
}
bool cps1_fe_get_swap_ab(void) { return cps1_swap_ab != 0u; }
void cps1_fe_set_swap_ab(bool swap) {
    cps1_swap_ab = swap ? 1u : 0u;
    cps1_sync_rom_cfg();
}
bool cps1_fe_is_vertical(void) { return cps1_is_vertical() != 0; }
bool cps1_fe_is_qsound(void)   { return cps1_is_qsound() != 0; }
bool cps1_fe_is_dial(void)     { return cps1_is_dial() != 0; }
void cps1_fe_get_dips(uint8_t out[3]) {
    if (!out) return;
    out[0] = cps1_get_dip(0);
    out[1] = cps1_get_dip(1);
    out[2] = cps1_get_dip(2);
}
void cps1_fe_set_dip(int bank, uint8_t val) {
    if (bank < 0 || bank >= 3) return;
    cps1_set_dip(bank, val);
    rom_config_t *rc = ACTIVE_FILE ? odroid_settings_rom_get(ACTIVE_FILE->id) : NULL;
    if (rc) {
        if (!(rc->flags & ROM_FLAG_DIP_CUSTOM)) {
            uint8_t def[3];
            cps1_get_default_dips(def);
            rc->dip[0] = def[0];
            rc->dip[1] = def[1];
            rc->dip[2] = def[2];
            rc->flags |= ROM_FLAG_DIP_CUSTOM;
        }
        rc->dip[bank] = val;
    }
}
void cps1_fe_reset_dips(void) {
    rom_config_t *rc = ACTIVE_FILE ? odroid_settings_rom_get(ACTIVE_FILE->id) : NULL;
    if (rc) rc->flags &= (uint16_t)~ROM_FLAG_DIP_CUSTOM;
    cps1_apply_rom_dips();
}
void cps1_fe_trigger_service_menu(void) { cps1_serv_frames = 18u; }
void cps1_fe_set_z80_mute_skip(uint8_t en) { cps1_set_z80_mute_skip(en); }
void cps1_fe_reset_game(void) {
    cps1_apply_rom_dips();
    cps1_reset();
    update_cheats_cps1();
}

static void build_cps1_input(const odroid_gamepad_state_t *js, cps1_input_t *out)
{
    uint16_t b = 0;
    int16_t dial = 0;

    /* Auto-rotate D-pad 90 deg CCW when playing vertical TATE games holding Zelda vertically! */
    if (cps1_disp_mode == CPS1_DISP_TATE_90) {
        if (js->values[ODROID_INPUT_RIGHT]) b |= CPS1_BTN_UP;
        if (js->values[ODROID_INPUT_LEFT])  b |= CPS1_BTN_DOWN;
        if (js->values[ODROID_INPUT_UP])    b |= CPS1_BTN_LEFT;
        if (js->values[ODROID_INPUT_DOWN])  b |= CPS1_BTN_RIGHT;
    } else {
        if (js->values[ODROID_INPUT_RIGHT]) b |= CPS1_BTN_RIGHT;
        if (js->values[ODROID_INPUT_LEFT])  b |= CPS1_BTN_LEFT;
        if (js->values[ODROID_INPUT_DOWN])  b |= CPS1_BTN_DOWN;
        if (js->values[ODROID_INPUT_UP])    b |= CPS1_BTN_UP;
    }

    /* Physical B/A (already turbo-pulsed per physical button by common_emu_input_loop_handle_turbo):
     *   default (cps1_swap_ab == 0): Left [B] -> Arcade Btn 1 (Action), Right [A] -> Arcade Btn 2 (Jump)
     *   swapped (cps1_swap_ab != 0): Right [A] -> Arcade Btn 1, Left [B] -> Arcade Btn 2 */
    if (!cps1_swap_ab) {
        if (js->values[ODROID_INPUT_B]) b |= CPS1_BTN_1;
        if (js->values[ODROID_INPUT_A]) b |= CPS1_BTN_2;
    } else {
        if (js->values[ODROID_INPUT_A]) b |= CPS1_BTN_1;
        if (js->values[ODROID_INPUT_B]) b |= CPS1_BTN_2;
    }

    /* Zelda START (X) -> 1P Start, Zelda SELECT (Y) -> Coin */
    if (js->values[ODROID_INPUT_X]) b |= CPS1_BTN_START;
    if (js->values[ODROID_INPUT_Y]) b |= CPS1_BTN_COIN;

    /* Zelda GAME (START) / TIME (SELECT) mapping */
    bool handle_gametime = true;
    if (cps1_is_dial()) {
        /* Forgotten Worlds rotary dial */
        if (cps1_dial_mode == 0) {
            if (js->values[ODROID_INPUT_START])  dial += 4; /* GAME = CW */
            if (js->values[ODROID_INPUT_SELECT]) dial -= 4; /* TIME = CCW */
            handle_gametime = false;
        } else {
            /* Auto-Aim: rotate toward current D-pad direction */
            static const int8_t dir_target[16] = {
                -1, 0, 8, -1, 4, 2, 6, -1, 12, 14, 10, -1, -1, -1, -1, -1
            };
            int8_t tgt = dir_target[b & 0x0fu];
            if (tgt >= 0) {
                int16_t diff = (int16_t)((tgt * 16 - cps1_auto_angle) & 0xff);
                if (diff > 128) diff -= 256;
                if (diff > 4)       dial = 4;
                else if (diff < -4) dial = -4;
                else                dial = diff;
                cps1_auto_angle = (int16_t)((cps1_auto_angle + dial) & 0xff);
            }
        }
    }
    if (handle_gametime) {
        /*
         * Unified NJEMU-style GAME/TIME hold mapping (configured in Turbo Fire menu):
         *   0 = Auto(Btn3 or A+B Mega Crash) + TIME=Turbo-A Hold
         *   1 = GAME=A+B Mega Crash          + TIME=Turbo-A Hold
         *   2 = GAME=Button 3                + TIME=Turbo-A Hold
         *   3 = GAME=Turbo-A Hold            + TIME=Turbo-B Hold
         */
        uint8_t gt = odroid_settings_cps1_gametime_mode_get();
        bool pulse = common_turbo_is_active();
        if (gt == 3u) {
            if (js->values[ODROID_INPUT_START]  && pulse) b |= CPS1_BTN_1;
            if (js->values[ODROID_INPUT_SELECT] && pulse) b |= CPS1_BTN_2;
        } else {
            if (js->values[ODROID_INPUT_START]) {
                if (gt == 2u || (gt == 0u && cps1_has_3btn())) {
                    b |= CPS1_BTN_3;
                } else {
                    b |= CPS1_BTN_1 | CPS1_BTN_2;
                }
            }
            if (js->values[ODROID_INPUT_SELECT] && pulse) {
                b |= CPS1_BTN_1;
            }
        }
    }

    if (cps1_serv_frames > 0u) {
        cps1_serv_frames--;
        b |= CPS1_BTN_SERV;
    }

    out->buttons    = b;
    out->dial_delta = dial;
}

static void draw_cps1_perf_hud(bool muted)
{
    if (!cps1_perf_hud) return;
    static char hud[40];
    static uint8_t hud_tick = 0;
    if ((hud_tick++ & 7u) == 0u || hud[0] == '\0') {
        const char *aud = muted ? "MUTE" : (cps1_is_qsound() ? "24k" : "22k");
        snprintf(hud, sizeof(hud), "CPS %uM V%u C:%u%% W:%u%% %s",
                 (unsigned)power_get_sysclk_mhz(),
                 (unsigned)power_get_vos_level(),
                 (unsigned)common_emu_dvfs_get_busy_pct(),
                 (unsigned)common_cpumon_get_wfi_pct(), aud);
    }
    odroid_overlay_draw_perf_hud(hud);
}

static void cps1_repaint_menu_bg(void)
{
    cps1_video_render_frame(lcd_get_active_buffer(), cps1_disp_mode, 0);
    common_ingame_overlay();
}

/* ============================================================================
 * Main Retro-Go Application Entry for CPS1
 * ========================================================================== */

int app_main_cps1(uint8_t load_state, uint8_t start_paused, uint8_t save_slot)
{
    odroid_gamepad_state_t joystick;
    cps1_input_t inp;

    lcd_clear_buffers();
    common_emu_frame_loop_reset();
    common_emu_state.pause_after_frames = start_paused ? 2 : 0;

    uint32_t free_ram_size = (uint32_t)(uintptr_t)&_CPS1_FREE_RAM_SIZE;
    if (!cps1_init(ROM_DATA, ROM_DATA_LENGTH, _CPS1_FREE_RAM_START, free_ram_size)) {
        odroid_overlay_alert("Invalid .cps1x ROM bundle!");
        odroid_system_switch_app(0);
        return 0;
    }

    /* Per-game persistent config initialization & load */
    uint8_t def_disp = cps1_is_vertical() ? (uint8_t)CPS1_DISP_TATE_90 : (uint8_t)CPS1_DISP_FIT_6_5;
    odroid_settings_rom_ensure_init(ACTIVE_FILE->id, true, def_disp);
    rom_config_t *rc = odroid_settings_rom_get(ACTIVE_FILE->id);
    if (rc) {
        uint8_t dm = rc->video_cfg & 3u;
        if (cps1_is_vertical()) {
            cps1_disp_mode = (dm == CPS1_DISP_YOKO_FIT) ? CPS1_DISP_YOKO_FIT : CPS1_DISP_TATE_90;
        } else {
            cps1_disp_mode = (dm == CPS1_DISP_CROP_1_1) ? CPS1_DISP_CROP_1_1 : CPS1_DISP_FIT_6_5;
        }
        cps1_dial_mode = (rc->flags & ROM_FLAG_DIAL_AUTO) ? 1u : 0u;
        cps1_perf_hud  = (rc->flags & ROM_FLAG_PERF_HUD)  ? 1u : 0u;
        cps1_swap_ab   = (rc->flags & ROM_FLAG_SWAP_AB)   ? 1u : 0u;
    } else {
        cps1_disp_mode = (cps1_display_mode_t)def_disp;
        cps1_dial_mode = 0u;
        cps1_perf_hud  = 0u;
        cps1_swap_ab   = 0u;
    }
    cps1_serv_frames = 0u;
    cps1_auto_angle  = 0;
    cps1_apply_rom_dips();

    uint32_t snd_rate = (uint32_t)cps1_audio_rate(); /* 22050 or 24000 Hz */
    uint32_t samples_per_frame = snd_rate / 60u;     /* 367 or 400 samples */

    odroid_system_init(APPID_CPS1, (int)snd_rate);
    odroid_system_emu_init(&LoadState, &SaveState, NULL);

    lcd_set_refresh_rate(60);
    common_emu_state.frame_time_10us = (uint16_t)(100000 / 60 + 0.5f);

    audio_start_playing((uint16_t)samples_per_frame);

    if (load_state) {
#if OFF_SAVESTATE == 1
        if (save_slot == 1) {
            cps1_load_from_flash((const uint8_t *)&__OFFSAVEFLASH_START__, ACTIVE_FILE->save_size);
        } else
#endif
        {
            LoadState("");
        }
    }

    update_cheats_cps1();
    cps1_set_z80_mute_skip(odroid_settings_cps1_z80_mute_skip_get());

    /* Start CPS1 at P4 280 MHz for fast boot/load; Auto-DVFS scales down to P2/P3 when headroom allows */
    common_emu_dvfs_reset(POWER_TIER_P4_280M);

    while (1) {
        wdog_refresh();

        bool draw_frame = common_emu_frame_loop();

        odroid_input_read_gamepad(&joystick);
        common_emu_input_loop(&joystick, NULL, &cps1_repaint_menu_bg);
        common_emu_input_loop_handle_turbo(&joystick);

        common_emu_clear_dwt_cycles();

        build_cps1_input(&joystick, &inp);

        /* Skip audio synthesis (and Z80 sound CPU) completely when muted! */
        bool muted = common_emu_sound_loop_is_muted();
        int16_t *audio_buf = muted ? NULL : audio_get_active_buffer();
        uint16_t audio_len = muted ? 0u   : audio_get_buffer_length();

        uint16_t *fb = draw_frame ? lcd_get_active_buffer() : NULL;
        cps1_run_frame(fb, draw_frame ? 1 : 0, audio_buf, (int)audio_len, &inp, cps1_disp_mode);

        /* Apply volume scaling in-place on active DMA buffer */
        if (audio_buf && audio_len > 0) {
            int32_t factor = common_emu_sound_get_volume();
            for (uint16_t i = 0; i < audio_len; i++) {
                audio_buf[i] = (int16_t)(((int32_t)audio_buf[i] * factor) >> 8);
            }
        }

        if (draw_frame) {
            common_ingame_overlay();
        }

        /* Capture true emu + render + audio cycles BEFORE optional Perf HUD so HUD never biases DVFS */
        uint32_t busy_cycles = common_emu_get_dwt_cycles();

        if (draw_frame) {
            draw_cps1_perf_hud(muted);
            lcd_swap();
        }

        common_emu_sound_sync(false);

        common_emu_dvfs_update(busy_cycles, !draw_frame, POWER_TIER_P1_84M, POWER_TIER_P4_280M);
    }

    return 0;
}

#endif /* ENABLE_EMULATOR_CPS1 */
