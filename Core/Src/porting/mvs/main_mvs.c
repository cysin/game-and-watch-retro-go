#include "build/config.h"

#ifdef ENABLE_EMULATOR_MVS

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
#include "main_mvs.h"
#include "mvs_machine.h"

/* ============================================================================
 * 256-Byte Streaming OSPI Flash Adapter (via shared gw_flash_stream)
 * ========================================================================== */

static int mvs_flash_stream_write(void *ctx, const void *buf, uint32_t len)
{
    return gw_flash_stream_write((gw_flash_stream_t *)ctx, buf, len) ? 1 : 0;
}

static int mvs_flash_stream_read(void *ctx, void *buf, uint32_t len)
{
    return gw_flash_stream_read((gw_flash_stream_t *)ctx, buf, len) ? 1 : 0;
}

static bool mvs_save_to_flash(const uint8_t *flash_ptr, uint32_t flash_size)
{
    if (!flash_ptr || flash_size < 0x10000u) return false;
    gw_flash_stream_t fs;
    if (!gw_flash_stream_open_write(&fs, flash_ptr, flash_size)) return false;

    mvs_stream_io_t io = { NULL, mvs_flash_stream_write, &fs };
    int ok = mvs_state_save(&io);
    if (ok) ok = gw_flash_stream_flush(&fs) ? 1 : 0;
    return ok != 0;
}

static bool mvs_load_from_flash(const uint8_t *flash_ptr, uint32_t flash_size)
{
    if (!flash_ptr || flash_size < 0x10000u) return false;
    gw_flash_stream_t fs;
    gw_flash_stream_open_read(&fs, flash_ptr, flash_size);

    mvs_stream_io_t io = { mvs_flash_stream_read, NULL, &fs };
    return mvs_state_load(&io) != 0;
}

static bool SaveState(char *pathName)
{
    if (!ACTIVE_FILE || !ACTIVE_FILE->save_address) return false;
    bool ok = mvs_save_to_flash(ACTIVE_FILE->save_address, ACTIVE_FILE->save_size);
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
    return mvs_load_from_flash(ACTIVE_FILE->save_address, ACTIVE_FILE->save_size);
}

/* ============================================================================
 * Live In-Game Cheats (68K WRAM 0x100000..0x10FFFF)
 * ========================================================================== */

void update_cheats_mvs(void)
{
    mvs_cheat_clear();
#if CHEAT_CODES == 1
    if (ACTIVE_FILE != NULL) {
        for (int i = 0; i < MAX_CHEAT_CODES && i < ACTIVE_FILE->cheat_count; i++) {
            if (odroid_settings_ActiveGameGenieCodes_is_enabled(ACTIVE_FILE->id, i)) {
                mvs_cheat_add_string(ACTIVE_FILE->cheat_codes[i]);
            }
        }
    }
#endif
}

/* ============================================================================
 * Neo Geo MVS In-Game Options & Zelda Ergonomic Controls (B/A/SELECT/START)
 * ========================================================================== */

static mvs_display_mode_t mvs_disp_mode      = MVS_DISP_CROP_304;
static uint8_t            mvs_swap_ab        = 0;
static uint8_t            mvs_perf_hud       = 0;
static uint8_t            mvs_unibios_frames = 0; /* Pulses A+B+C+START to open UniBIOS in-game menu */
static uint8_t            mvs_test_frames    = 0; /* Pulses MVS Test switch for Cabinet Test menu */

static void mvs_sync_rom_cfg(void)
{
    if (!ACTIVE_FILE) return;
    rom_config_t *rc = odroid_settings_rom_get(ACTIVE_FILE->id);
    if (!rc) return;
    rc->video_cfg = (uint8_t)(mvs_disp_mode & 3u);
    if (mvs_perf_hud) rc->flags |= ROM_FLAG_PERF_HUD;
    else              rc->flags &= (uint16_t)~ROM_FLAG_PERF_HUD;
    if (mvs_swap_ab)  rc->flags |= ROM_FLAG_SWAP_AB;
    else              rc->flags &= (uint16_t)~ROM_FLAG_SWAP_AB;
}

uint8_t mvs_fe_get_disp_mode(void) { return (uint8_t)mvs_disp_mode; }
void mvs_fe_set_disp_mode(uint8_t mode) {
    mvs_disp_mode = (mode & 1u) ? MVS_DISP_FULL_320 : MVS_DISP_CROP_304;
    mvs_sync_rom_cfg();
}

bool mvs_fe_get_swap_ab(void) { return mvs_swap_ab != 0u; }
void mvs_fe_set_swap_ab(bool swap) {
    mvs_swap_ab = swap ? 1u : 0u;
    mvs_sync_rom_cfg();
}

bool mvs_fe_get_perf_hud(void) { return mvs_perf_hud != 0u; }
void mvs_fe_set_perf_hud(bool on) {
    mvs_perf_hud = on ? 1u : 0u;
    mvs_sync_rom_cfg();
}

void mvs_fe_trigger_unibios_menu(void) { mvs_unibios_frames = 14u; }
void mvs_fe_trigger_test_menu(void)    { mvs_test_frames    = 18u; }

void mvs_fe_reset_game(void)
{
    mvs_reset();
    update_cheats_mvs();
}

static void build_mvs_input(const odroid_gamepad_state_t *js, mvs_input_t *out)
{
    uint16_t b = 0;

    if (js->values[ODROID_INPUT_UP])    b |= MVS_BTN_UP;
    if (js->values[ODROID_INPUT_DOWN])  b |= MVS_BTN_DOWN;
    if (js->values[ODROID_INPUT_LEFT])  b |= MVS_BTN_LEFT;
    if (js->values[ODROID_INPUT_RIGHT]) b |= MVS_BTN_RIGHT;

    /*
     * Unified fixed Neo Geo MVS 4-button layout across ALL games:
     *   Bottom row: [B]=MVS A, [A]=MVS B (swappable via Swap B/A), [SELECT]=MVS C, [START]=MVS D
     *   Side rail : [GAME]=1P Start, [TIME]=Coin
     */
    bool phys_b   = js->values[ODROID_INPUT_B] != 0;
    bool phys_a   = js->values[ODROID_INPUT_A] != 0;
    bool phys_sel = js->values[ODROID_INPUT_Y] != 0;      /* Physical SELECT */
    bool phys_sta = js->values[ODROID_INPUT_X] != 0;      /* Physical START */
    bool phys_gm  = js->values[ODROID_INPUT_START] != 0;  /* Physical GAME */
    bool phys_tm  = js->values[ODROID_INPUT_SELECT] != 0; /* Physical TIME */

    bool primary   = mvs_swap_ab ? phys_a : phys_b;
    bool secondary = mvs_swap_ab ? phys_b : phys_a;

    if (primary)   b |= MVS_BTN_A;
    if (secondary) b |= MVS_BTN_B;
    if (phys_sel)  b |= MVS_BTN_C;
    if (phys_sta)  b |= MVS_BTN_D;
    if (phys_gm)   b |= MVS_BTN_START;
    if (phys_tm)   b |= MVS_BTN_COIN;

    if (mvs_unibios_frames > 0u) {
        mvs_unibios_frames--;
        b |= MVS_BTN_A | MVS_BTN_B | MVS_BTN_C | MVS_BTN_START;
    }
    if (mvs_test_frames > 0u) {
        mvs_test_frames--;
        b |= MVS_BTN_TEST;
    }

    out->buttons = b;
    out->pad     = 0;
}

static void draw_mvs_perf_hud(bool muted)
{
    if (!mvs_perf_hud) return;
    static char hud[40];
    static uint8_t hud_tick = 0;
    if ((hud_tick++ & 7u) == 0u || hud[0] == '\0') {
        snprintf(hud, sizeof(hud), "MVS %uM V%u C:%u%% W:%u%% %s",
                 (unsigned)power_get_sysclk_mhz(),
                 (unsigned)power_get_vos_level(),
                 (unsigned)common_emu_dvfs_get_busy_pct(),
                 (unsigned)common_cpumon_get_wfi_pct(),
                 muted ? "MUTE" : "18k");
    }
    odroid_overlay_draw_perf_hud(hud);
}

static void mvs_repaint_menu_bg(void)
{
    mvs_video_render_snapshot(lcd_get_active_buffer(), mvs_disp_mode);
}

/* ============================================================================
 * Main Retro-Go Application Entry for Neo Geo MVS
 * ========================================================================== */

int app_main_mvs(uint8_t load_state, uint8_t start_paused, uint8_t save_slot)
{
    odroid_gamepad_state_t joystick;
    mvs_input_t inp;

    lcd_clear_buffers();
    /* Enable 64 KB AHBSRAM2 (0x30010000..0x3001FFFF) for cold MVS Backup SRAM / Palette shadow */
    __HAL_RCC_AHBSRAM2_CLK_ENABLE();
    common_emu_frame_loop_reset();
    common_emu_state.pause_after_frames = start_paused ? 2 : 0;

    /* Locate shared Neo Geo MVS BIOS bundle (mvs_bios.bin) embedded once in ExtFlash */
    const rom_system_t *bios_sys = rom_manager_system(&rom_mgr, "Neo Geo BIOS");
    if (!bios_sys || bios_sys->roms_count == 0 || !bios_sys->roms[0].address) {
        odroid_overlay_alert("Missing Neo Geo BIOS (mvs_bios.bin)!");
        odroid_system_switch_app(0);
        return 0;
    }
    const uint8_t *bios_ptr  = bios_sys->roms[0].address;
    uint32_t       bios_size = bios_sys->roms[0].size;

    uint32_t free_ram_size = (uint32_t)(uintptr_t)&_MVS_FREE_RAM_SIZE;
    uint32_t rtc_wday      = (uint32_t)(GW_GetCurrentWeekday() % 7u);
    if (!mvs_init(bios_ptr, bios_size, ROM_DATA, ROM_DATA_LENGTH,
                  _MVS_FREE_RAM_START, free_ram_size,
                  (uint32_t)GW_GetCurrentYear(),
                  (uint32_t)GW_GetCurrentMonth(),
                  (uint32_t)GW_GetCurrentDay(),
                  rtc_wday,
                  (uint32_t)GW_GetCurrentHour(),
                  (uint32_t)GW_GetCurrentMinute(),
                  (uint32_t)GW_GetCurrentSecond())) {
        odroid_overlay_alert("Invalid .mvsx ROM or BIOS bundle!");
        odroid_system_switch_app(0);
        return 0;
    }

    /* Per-game persistent config initialization & load */
    odroid_settings_rom_ensure_init(ACTIVE_FILE->id, true, (uint8_t)MVS_DISP_CROP_304);

    rom_config_t *rc = odroid_settings_rom_get(ACTIVE_FILE->id);
    if (rc) {
        mvs_disp_mode = (rc->video_cfg & 1u) ? MVS_DISP_FULL_320 : MVS_DISP_CROP_304;
        mvs_perf_hud  = (rc->flags & ROM_FLAG_PERF_HUD) ? 1u : 0u;
        mvs_swap_ab   = (rc->flags & ROM_FLAG_SWAP_AB)  ? 1u : 0u;
    } else {
        mvs_disp_mode = MVS_DISP_CROP_304;
        mvs_perf_hud  = 0u;
        mvs_swap_ab   = 0u;
    }
    mvs_unibios_frames = 0u;
    mvs_test_frames    = 0u;

    uint32_t snd_rate          = (uint32_t)mvs_audio_rate(); /* 18000 Hz */
    uint32_t samples_per_frame = snd_rate / 60u;             /* 300 samples */

    odroid_system_init(APPID_MVS, (int)snd_rate);
    odroid_system_emu_init(&LoadState, &SaveState, NULL);

    lcd_set_refresh_rate(60);
    common_emu_state.frame_time_10us = (uint16_t)(100000 / 60 + 0.5f);

    audio_start_playing((uint16_t)samples_per_frame);

    if (load_state) {
#if OFF_SAVESTATE == 1
        if (save_slot == 1) {
            mvs_load_from_flash((const uint8_t *)&__OFFSAVEFLASH_START__, ACTIVE_FILE->save_size);
        } else
#endif
        {
            LoadState("");
        }
    }

    update_cheats_mvs();

    /* Start MVS at P4 280 MHz for smooth UniBIOS boot & heavy sprite scenes; Auto-DVFS scales dynamically */
    common_emu_dvfs_reset(POWER_TIER_P4_280M);

    while (1) {
        wdog_refresh();

        bool draw_frame = common_emu_frame_loop();

        odroid_input_read_gamepad(&joystick);
        common_emu_input_loop(&joystick, NULL, &mvs_repaint_menu_bg);
        common_emu_input_loop_handle_turbo(&joystick);

        common_emu_clear_dwt_cycles();

        build_mvs_input(&joystick, &inp);

        /* Safe Zero-Decode Mute when muted (passes audio_buf=NULL, audio_len=400 to maintain ADPCM EOS!) */
        bool muted = common_emu_sound_loop_is_muted();
        int16_t *audio_buf = muted ? NULL : audio_get_active_buffer();
        uint16_t audio_len = muted ? (uint16_t)samples_per_frame : audio_get_buffer_length();
        if (!muted) {
            mvs_set_volume_scale((uint16_t)common_emu_sound_get_volume());
        }

        uint16_t *fb = draw_frame ? lcd_get_active_buffer() : NULL;
        mvs_run_frame(fb, draw_frame ? 1 : 0, audio_buf, (int)audio_len, &inp, mvs_disp_mode);

        if (draw_frame) {
            common_ingame_overlay();
        }

        uint32_t busy_cycles = common_emu_get_dwt_cycles();

        if (draw_frame) {
            draw_mvs_perf_hud(muted);
            lcd_swap();
        }

        common_emu_sound_sync(false);

        common_emu_dvfs_update(busy_cycles, !draw_frame,
                               muted ? POWER_TIER_P1_84M : POWER_TIER_P2_144M,
                               POWER_TIER_P4_280M);
    }

    return 0;
}

#endif /* ENABLE_EMULATOR_MVS */
