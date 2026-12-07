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
#include "gw_linker.h"
#include "common.h"
#include "rom_manager.h"
#include "rg_i18n.h"
#include "appid.h"
#include "main_cps1.h"
#include "cps1.h"

/* ============================================================================
 * 256-Byte Streaming OSPI Flash Adapter (0-copy read, 256 B RAM write buffer)
 * ========================================================================== */

#define CPS1_FLASH_PAGE_SIZE 256u

typedef struct {
    const uint8_t *base;
    uint32_t       max_size;
    uint32_t       pos;
    uint32_t       page_pos;
    uint32_t       page_flash_addr;
    uint8_t        page_buf[CPS1_FLASH_PAGE_SIZE];
} cps1_flash_stream_t;

static void flash_stream_flush_page(cps1_flash_stream_t *fs)
{
    if (fs->page_pos == 0) return;
    if (fs->page_pos < CPS1_FLASH_PAGE_SIZE) {
        memset(&fs->page_buf[fs->page_pos], 0xff, CPS1_FLASH_PAGE_SIZE - fs->page_pos);
    }
    wdog_refresh();
    OSPI_DisableMemoryMappedMode();
    OSPI_Program(fs->page_flash_addr, fs->page_buf, CPS1_FLASH_PAGE_SIZE);
    OSPI_EnableMemoryMappedMode();
    fs->page_flash_addr += CPS1_FLASH_PAGE_SIZE;
    fs->page_pos = 0;
}

static int flash_stream_write(void *ctx, const void *buf, uint32_t len)
{
    cps1_flash_stream_t *fs = (cps1_flash_stream_t *)ctx;
    if (fs->pos + len > fs->max_size) return 0;
    const uint8_t *src = (const uint8_t *)buf;
    while (len > 0) {
        uint32_t space = CPS1_FLASH_PAGE_SIZE - fs->page_pos;
        uint32_t take  = len < space ? len : space;
        memcpy(&fs->page_buf[fs->page_pos], src, take);
        fs->page_pos += take;
        fs->pos      += take;
        src          += take;
        len          -= take;
        if (fs->page_pos == CPS1_FLASH_PAGE_SIZE) {
            flash_stream_flush_page(fs);
        }
    }
    return 1;
}

static int flash_stream_read(void *ctx, void *buf, uint32_t len)
{
    cps1_flash_stream_t *fs = (cps1_flash_stream_t *)ctx;
    if (fs->pos + len > fs->max_size) return 0;
    memcpy(buf, fs->base + fs->pos, len);
    fs->pos += len;
    return 1;
}

static bool cps1_save_to_flash(const uint8_t *flash_ptr, uint32_t flash_size)
{
    if (!flash_ptr || flash_size < 0x8000u) return false;
    wdog_refresh();
    store_erase(flash_ptr, flash_size);

    cps1_flash_stream_t fs;
    fs.base            = flash_ptr;
    fs.max_size        = flash_size;
    fs.pos             = 0;
    fs.page_pos        = 0;
    fs.page_flash_addr = (uint32_t)(flash_ptr - &__EXTFLASH_BASE__);

    cps1_stream_io_t io = { NULL, flash_stream_write, &fs };
    int ok = cps1_state_save(&io);
    if (ok) flash_stream_flush_page(&fs);
    return ok != 0;
}

static bool cps1_load_from_flash(const uint8_t *flash_ptr, uint32_t flash_size)
{
    if (!flash_ptr || flash_size < 0x8000u) return false;
    cps1_flash_stream_t fs;
    memset(&fs, 0, sizeof(fs));
    fs.base     = flash_ptr;
    fs.max_size = flash_size;

    cps1_stream_io_t io = { flash_stream_read, NULL, &fs };
    return cps1_state_load(&io) != 0;
}

static bool SaveState(char *pathName)
{
    (void)pathName;
    if (!ACTIVE_FILE || !ACTIVE_FILE->save_address) return false;
    return cps1_save_to_flash(ACTIVE_FILE->save_address, ACTIVE_FILE->save_size);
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
static int16_t             cps1_auto_angle  = 0;

static char opt_disp_txt[16];
static char opt_dial_txt[16];
static char opt_power_txt[12];
static char opt_z80skip_txt[8];
static char opt_hud_txt[8];

static bool opt_disp_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)repeat;
    if (cps1_is_vertical()) {
        if (event == ODROID_DIALOG_PREV || event == ODROID_DIALOG_NEXT) {
            cps1_disp_mode = (cps1_disp_mode == CPS1_DISP_TATE_90)
                             ? CPS1_DISP_YOKO_FIT : CPS1_DISP_TATE_90;
        }
        strcpy(option->value, (cps1_disp_mode == CPS1_DISP_TATE_90) ? "TATE 90" : "YOKO");
    } else {
        if (event == ODROID_DIALOG_PREV || event == ODROID_DIALOG_NEXT) {
            cps1_disp_mode = (cps1_disp_mode == CPS1_DISP_FIT_6_5)
                             ? CPS1_DISP_CROP_1_1 : CPS1_DISP_FIT_6_5;
        }
        strcpy(option->value, (cps1_disp_mode == CPS1_DISP_FIT_6_5) ? "Fit 6:5" : "Crop 1:1");
    }
    return event == ODROID_DIALOG_ENTER;
}

static bool opt_dial_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)repeat;
    if (event == ODROID_DIALOG_NEXT || event == ODROID_DIALOG_PREV) {
        cps1_dial_mode ^= 1u;
    }
    strcpy(option->value, cps1_dial_mode ? "Auto-Aim" : "GAME/TIME");
    return event == ODROID_DIALOG_ENTER;
}

static bool opt_power_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    static const char *labels[3] = { "Auto Eco", "Max Batt", "Perf 280M" };
    (void)repeat;
    uint8_t p = odroid_settings_power_profile_get();
    if (event == ODROID_DIALOG_NEXT) {
        p = (p + 1) % 3;
        odroid_settings_power_profile_set(p);
    } else if (event == ODROID_DIALOG_PREV) {
        p = (p + 2) % 3;
        odroid_settings_power_profile_set(p);
    }
    strcpy(option->value, labels[p]);
    return event == ODROID_DIALOG_ENTER;
}

static bool opt_z80skip_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)repeat;
    uint8_t en = odroid_settings_cps1_z80_mute_skip_get();
    if (event == ODROID_DIALOG_NEXT || event == ODROID_DIALOG_PREV) {
        en ^= 1u;
        odroid_settings_cps1_z80_mute_skip_set(en);
        cps1_set_z80_mute_skip(en);
    }
    strcpy(option->value, en ? "On" : "Off");
    return event == ODROID_DIALOG_ENTER;
}

static bool opt_hud_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)repeat;
    if (event == ODROID_DIALOG_NEXT || event == ODROID_DIALOG_PREV) {
        cps1_perf_hud ^= 1u;
    }
    strcpy(option->value, cps1_perf_hud ? "On" : "Off");
    return event == ODROID_DIALOG_ENTER;
}

static bool opt_reset_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat)
{
    (void)option; (void)repeat;
    if (event == ODROID_DIALOG_ENTER) {
        cps1_reset();
        update_cheats_cps1();
        return true;
    }
    return false;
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

    /* Physical A/B (already turbo-pulsed by unified common_emu_input_loop_handle_turbo!) */
    if (js->values[ODROID_INPUT_A]) b |= CPS1_BTN_1;
    if (js->values[ODROID_INPUT_B]) b |= CPS1_BTN_2;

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
    odroid_overlay_draw_text(4, 0, (uint16_t)(strlen(hud) * 8u), hud, C_GW_YELLOW, C_BLACK);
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

    /* Default display mode based on game orientation */
    cps1_disp_mode  = cps1_is_vertical() ? CPS1_DISP_TATE_90 : CPS1_DISP_FIT_6_5;
    cps1_auto_angle = 0;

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
        odroid_dialog_choice_t options[] = {
            {301, "Display",       opt_disp_txt,    1, &opt_disp_cb},
            {304, "Dial",          opt_dial_txt,    cps1_is_dial() ? 1 : -1, &opt_dial_cb},
            {307, "Power Mode",    opt_power_txt,   1, &opt_power_cb},
            {308, "Mute Z80 Skip", opt_z80skip_txt, 1, &opt_z80skip_cb},
            {305, "Perf HUD",      opt_hud_txt,     1, &opt_hud_cb},
            {306, "Reset",         NULL,            1, &opt_reset_cb},
            ODROID_DIALOG_CHOICE_LAST
        };

        wdog_refresh();

        bool draw_frame = common_emu_frame_loop();

        odroid_input_read_gamepad(&joystick);
        common_emu_input_loop(&joystick, options, &cps1_repaint_menu_bg);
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
