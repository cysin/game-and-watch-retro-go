#include "common.h"
#include <odroid_system.h>
#include <odroid_overlay.h>

#include <string.h>
#include "main.h"
#include "bitmaps.h"
#include "gw_buttons.h"
#include "gw_lcd.h"
#include "gw_audio.h"
#include "gw_linker.h"
#include "odroid_audio.h"
#include "rg_i18n.h"
#include "rg_ui_njemu.h"
#include "gui.h"
#include "emu_interface.h"
#include "gw_input.h"
#include "rom_manager.h"
#include "gw_multisync.h"

#if ENABLE_SCREENSHOT
uint16_t framebuffer_capture[GW_LCD_WIDTH * GW_LCD_HEIGHT]  __attribute__((section (".fbflash"))) __attribute__((aligned(4096)));
#endif

static void set_ingame_overlay(ingame_overlay_t type);

cpumon_stats_t cpumon_stats = {0};

const uint8_t volume_tbl[ODROID_AUDIO_VOLUME_MAX + 1] = {
    (uint8_t)(UINT8_MAX * 0.00f),
    (uint8_t)(UINT8_MAX * 0.06f),
    (uint8_t)(UINT8_MAX * 0.125f),
    (uint8_t)(UINT8_MAX * 0.187f),
    (uint8_t)(UINT8_MAX * 0.25f),
    (uint8_t)(UINT8_MAX * 0.35f),
    (uint8_t)(UINT8_MAX * 0.42f),
    (uint8_t)(UINT8_MAX * 0.60f),
    (uint8_t)(UINT8_MAX * 0.80f),
    (uint8_t)(UINT8_MAX * 1.00f),
};

void odroid_audio_mute(bool mute)
{
    if (mute) {
        audio_clear_buffers();
    }

    audio_mute = mute;
}

common_emu_state_t common_emu_state = {
    .frame_time_10us = (uint16_t)(100000 / 60 + 0.5f),  // Reasonable default of 60FPS if not explicitly configured.
};

static int32_t frame_integrator = 0;
static uint32_t sync_last_dma_counter = 0;
static uint32_t sync_last_lcd_counter = 0;
static uint16_t dvfs_busy_ema_x8 = 0;
static uint8_t  dvfs_last_pct = 0;
static uint8_t  dvfs_high_streak = 0;
static uint8_t  dvfs_low_streak = 0;
static uint16_t cpumon_wfi_ema_x8 = 0;
static uint32_t power_last_activity_s = 0;
static bool     power_activity_inited = false;

void common_emu_frame_loop_reset(void){
    common_emu_state.last_sync_time = 0;
    common_emu_state.skipped_frames =0;
    common_emu_state.skip_frames =0;
    common_emu_state.pause_frames=0;
    common_emu_state.pause_after_frames=0;
    common_emu_state.startup_frames=0;
    frame_integrator = 0;
    sync_last_dma_counter = 0;
    sync_last_lcd_counter = 0;
    cpumon_wfi_ema_x8 = 0;
    cpumon_stats.last_busy = 0;
    cpumon_stats.busy_ms = 0;
    cpumon_stats.sleep_ms = 0;
    power_last_activity_s = uptime_get();
}

void common_emu_frame_loop_reset_integrator(void){
    frame_integrator = 0;
    common_emu_state.skip_frames = 0;
    common_emu_state.pause_frames = 0;
}

bool common_emu_frame_loop(void){
    int16_t frame_time_10us = common_emu_state.frame_time_10us;
    int16_t elapsed_10us = 100 * get_elapsed_time_since(common_emu_state.last_sync_time);
    bool draw_frame = common_emu_state.skip_frames < 2;

    if( !cpumon_stats.busy_ms ) cpumon_busy();
    {
        uint32_t tot_ms = cpumon_stats.busy_ms + cpumon_stats.sleep_ms;
        if (tot_ms > 0u) {
            uint32_t wfi_pct = (cpumon_stats.sleep_ms * 100u) / tot_ms;
            if (wfi_pct > 100u) wfi_pct = 100u;
            cpumon_wfi_ema_x8 = (uint16_t)(cpumon_wfi_ema_x8 - (cpumon_wfi_ema_x8 >> 3) + wfi_pct);
        }
    }
    odroid_system_tick(!draw_frame, 0, cpumon_stats.busy_ms);
    cpumon_reset();

    common_emu_state.pause_frames = 0;
    common_emu_state.skip_frames = 0;

    common_emu_state.last_sync_time = get_elapsed_time();

    if(common_emu_state.startup_frames < 3) {
        frame_integrator = 0;
        common_emu_state.startup_frames++;
        return true;
    }

    frame_integrator += (elapsed_10us - frame_time_10us);
    if (frame_integrator < 0) frame_integrator = 0;
    if (frame_integrator > (frame_time_10us << 2)) frame_integrator = frame_time_10us << 2;
    if(frame_integrator > frame_time_10us << 1) common_emu_state.skip_frames = 2;
    else if(frame_integrator > frame_time_10us) common_emu_state.skip_frames = 1;
    common_emu_state.skipped_frames += common_emu_state.skip_frames;

    return draw_frame;
}

static bool ingame_overlay_loop() {
    if(get_elapsed_time_since(common_emu_state.last_overlay_time) > 850) {
        if (common_emu_state.overlay != INGAME_OVERLAY_NONE) {
            set_ingame_overlay(INGAME_OVERLAY_NONE);
            return true;
        }
    }
    return false;
}

/**
 * Common input/macro/menuing features inside all emu loops. This is to be called
 * after inputs are read into `joystick`, but before the actual emulation tick
 * is called.
 *
 * Note: No pending LCD swaps are allowed when calling this function.
 *       This is to ensure a stutter free handling of the in-game overlays.
 */
static bool pause_hint_active = false;
static void_callback_t active_menu_repaint_cb = NULL;
static int8_t   s_in_last_key = -1;
static bool     s_in_pause_pressed = false;
static bool     s_in_macro_activated = false;
static uint32_t s_in_pause_down_ms = 0;
static uint8_t  s_in_clear_frames = 0;
static bool     s_in_dim_swallow = false;
static bool     s_in_launch_armed = false;
static uint16_t s_in_launch_swallow_mask = 0;
static uint16_t s_in_launch_prev_raw = 0;

static void common_menu_repaint_wrapper(void) {
    ingame_overlay_loop();
    if (active_menu_repaint_cb) active_menu_repaint_cb();
}

void common_emu_input_reset_for_launch(void) {
    odroid_gamepad_state_t js;
    odroid_input_read_gamepad(&js);
    s_in_last_key = -1;
    s_in_pause_pressed = false;
    s_in_macro_activated = false;
    s_in_pause_down_ms = 0;
    s_in_clear_frames = 0;
    s_in_dim_swallow = false;
    pause_hint_active = false;
    s_in_launch_swallow_mask = js.bitmask;
    s_in_launch_prev_raw = js.bitmask;
    s_in_launch_armed = true;
}

void common_emu_input_loop(odroid_gamepad_state_t *joystick, odroid_dialog_choice_t *game_options, void_callback_t repaint) {
    (void)game_options;

    /* Swallow any physical button held across launcher -> game transition (e.g. A/START/GAME
     * from Continue Playing, Game List, or Drawer) until released cleanly for 2 consecutive
     * frames (~33 ms), preventing accidental jump/shoot/confirm on resume without boot delay! */
    if (s_in_launch_armed) {
        s_in_launch_swallow_mask |= joystick->bitmask;
        s_in_launch_armed = false;
    }
    if (s_in_launch_swallow_mask != 0u) {
        uint16_t raw_mask = joystick->bitmask;
        s_in_launch_swallow_mask &= (uint16_t)(raw_mask | s_in_launch_prev_raw);
        s_in_launch_prev_raw = raw_mask;
        if (s_in_launch_swallow_mask != 0u) {
            for (int k = 0; k < ODROID_INPUT_MAX; k++) {
                if (s_in_launch_swallow_mask & (1u << k)) {
                    joystick->values[k] = 0;
                }
            }
            joystick->bitmask &= (uint16_t)~s_in_launch_swallow_mask;
        }
    }

    if (common_power_check_idle(joystick->bitmask != 0, true)) {
        s_in_dim_swallow = true;
    }
    if (s_in_dim_swallow) {
        if (joystick->bitmask == 0) {
            s_in_dim_swallow = false;
        }
        memset(joystick, 0, sizeof(odroid_gamepad_state_t));
        return;
    }

    if (joystick->values[GW_BTN_PAUSE]) {
        if (!s_in_pause_pressed) {
            s_in_pause_pressed = true;
            s_in_pause_down_ms = get_elapsed_time();
        }
        /* Show floating shortcut legend pill after holding PAUSE/SET for 220 ms */
        pause_hint_active = (get_elapsed_time_since(s_in_pause_down_ms) >= 220u);

        if (s_in_last_key < 0) {
            if (joystick->values[GW_BTN_POWER]) {
                /* Sleep without saving state (clears StartupFile so wake returns cleanly to Browser) */
                s_in_last_key = GW_BTN_POWER;
                pause_hint_active = false;
                audio_stop_playing();
                odroid_system_sleep_no_resume();
            }
            else if (joystick->values[GW_BTN_GAME]) {
#if ENABLE_SCREENSHOT
                odroid_audio_mute(true);
                lcd_sleep_while_swap_pending();
                store_save((uint8_t *)framebuffer_capture, lcd_get_inactive_buffer(), sizeof(framebuffer_capture));
                set_ingame_overlay(INGAME_OVERLAY_SC);
                odroid_audio_mute(false);
                common_emu_state.startup_frames = 0;
#endif
                s_in_last_key = GW_BTN_GAME;
            }
            else if (joystick->values[GW_BTN_LEFT]) {
                s_in_last_key = GW_BTN_LEFT;
                int8_t level = odroid_audio_volume_get();
                if (level > ODROID_AUDIO_VOLUME_MIN) odroid_audio_volume_set(--level);
                set_ingame_overlay(INGAME_OVERLAY_VOLUME);
            }
            else if (joystick->values[GW_BTN_RIGHT]) {
                s_in_last_key = GW_BTN_RIGHT;
                int8_t level = odroid_audio_volume_get();
                if (level < ODROID_AUDIO_VOLUME_MAX) odroid_audio_volume_set(++level);
                set_ingame_overlay(INGAME_OVERLAY_VOLUME);
            }
            else if (joystick->values[GW_BTN_UP]) {
                s_in_last_key = GW_BTN_UP;
                int8_t level = odroid_display_get_backlight();
                if (level < ODROID_BACKLIGHT_LEVEL_COUNT - 1) odroid_display_set_backlight(++level);
                set_ingame_overlay(INGAME_OVERLAY_BRIGHTNESS);
            }
            else if (joystick->values[GW_BTN_DOWN]) {
                s_in_last_key = GW_BTN_DOWN;
                int8_t level = odroid_display_get_backlight();
                if (level > 0) odroid_display_set_backlight(--level);
                set_ingame_overlay(INGAME_OVERLAY_BRIGHTNESS);
            }
            else if (joystick->values[GW_BTN_A]) {
                /* Save & Continue shortcut */
                s_in_last_key = GW_BTN_A;
                odroid_audio_mute(true);
                power_tier_t prev_tier = power_get_tier();
                power_set_tier(POWER_TIER_P4_280M);
                odroid_system_emu_save_state(0);
                power_set_tier(prev_tier);
                set_ingame_overlay(INGAME_OVERLAY_SAVE);
                odroid_audio_mute(false);
                common_emu_state.startup_frames = 0;
            }
            else if (joystick->values[GW_BTN_B]) {
                /* Load State shortcut (guarded against empty slot) */
                s_in_last_key = GW_BTN_B;
                if (emu_file_has_save(ACTIVE_FILE)) {
                    odroid_audio_mute(true);
                    power_tier_t prev_tier = power_get_tier();
                    power_set_tier(POWER_TIER_P4_280M);
                    odroid_system_emu_load_state(0);
                    power_set_tier(prev_tier);
                    odroid_audio_mute(false);
                    common_emu_state.startup_frames = 0;
                    set_ingame_overlay(INGAME_OVERLAY_LOAD);
                } else {
                    set_ingame_overlay(INGAME_OVERLAY_NO_STATE);
                }
            }
            else if (joystick->values[GW_BTN_START]) {
                s_in_last_key = GW_BTN_START;
                odroid_audio_mute(true);
                uint8_t turbo_key = (uint8_t)odroid_settings_turbo_buttons_get();
                turbo_key ^= 1u;
                odroid_settings_turbo_buttons_set((int8_t)turbo_key);
                set_ingame_overlay(INGAME_OVERLAY_BUTTON_A);
                odroid_audio_mute(false);
                common_emu_state.startup_frames = 0;
            }
            else if (joystick->values[GW_BTN_SELECT]) {
                s_in_last_key = GW_BTN_SELECT;
                odroid_audio_mute(true);
                uint8_t turbo_key = (uint8_t)odroid_settings_turbo_buttons_get();
                turbo_key ^= 2u;
                odroid_settings_turbo_buttons_set((int8_t)turbo_key);
                set_ingame_overlay(INGAME_OVERLAY_BUTTON_B);
                odroid_audio_mute(false);
                common_emu_state.startup_frames = 0;
            }
        }

        if (s_in_last_key >= 0) {
            s_in_macro_activated = true;
            if (!joystick->values[s_in_last_key]) {
                s_in_last_key = -1;
            }
        }

        /* Immediate input isolation: never leak buttons to gameplay while PAUSE/SET is held */
        memset(joystick, 0, sizeof(odroid_gamepad_state_t));
        common_emu_state.last_overlay_time = get_elapsed_time();
    }
    else if (s_in_pause_pressed && !joystick->values[GW_BTN_PAUSE] && !s_in_macro_activated) {
        /* Short tap of PAUSE/SET -> launch NJEMU flat multi-tab pause menu */
        s_in_pause_pressed = false;
        pause_hint_active = false;
        active_menu_repaint_cb = repaint;
        njemu_pause_menu(common_menu_repaint_wrapper);
        memset(joystick, 0, sizeof(odroid_gamepad_state_t));
        s_in_clear_frames = 2;

        common_emu_state.startup_frames = 0;
        common_emu_frame_loop_reset_integrator();
        common_emu_state.last_sync_time = get_elapsed_time();
        sync_last_dma_counter = 0;
        sync_last_lcd_counter = 0;
        cpumon_stats.last_busy = 0;
        common_power_note_activity();
    }
    else if (!joystick->values[GW_BTN_PAUSE]) {
        if (pause_hint_active) {
            pause_hint_active = false;
            s_in_clear_frames = 2;
        }
        s_in_pause_pressed = false;
        s_in_macro_activated = false;
        s_in_last_key = -1;
    }

    if (ingame_overlay_loop()) {
        s_in_clear_frames = 2;
    }

    if (s_in_clear_frames) {
        s_in_clear_frames--;
        lcd_sleep_while_swap_pending();

        // Clear the active screen buffer, caller must repaint it
        lcd_clear_active_buffer();
    }

    if (joystick->values[ODROID_INPUT_POWER]) {
        /* Direct POWER = Save & Sleep (single CONFIGFLASH commit via deferred save) */
        audio_stop_playing();
        power_set_tier(POWER_TIER_P4_280M);
        odroid_system_emu_save_state_deferred(0);
        odroid_system_sleep();
    }

    if (common_emu_state.pause_after_frames > 0) {
        (common_emu_state.pause_after_frames)--;
        if (common_emu_state.pause_after_frames == 0) {
            s_in_pause_pressed = true;
        }
    }
}

static uint32_t common_turbo_frame = 0;
static bool     common_turbo_pulse = false;
static bool     common_turbo_prev_held = false;

bool common_turbo_is_active(void) {
    return common_turbo_pulse;
}

void common_emu_input_loop_handle_turbo(odroid_gamepad_state_t *joystick) {
    /*
     * NJEMU-style frame-accurate autofire pulse generator (at 60 Hz).
     * Every mode starts with >=2 consecutive ON frames and avoids period-2 lockstep,
     * so 30 FPS games (e.g. Double Dragon II & III) NEVER drop A/B presses!
     *   0 = 24Hz (Fast: 1,1,0,1,0 — 24 Hz on 60fps, 12 Hz on 30fps)
     *   1 = 20Hz (2f on / 1f off)
     *   2 = 15Hz (2f on / 2f off, default — 15 Hz on BOTH 60fps & 30fps)
     *   3 = 10Hz (3f on / 3f off)
     *   4 =  6Hz (5f on / 5f off)
     */
    static const uint8_t  period_tbl[5] = { 5, 3, 4, 6, 10 };
    static const uint16_t mask_tbl[5]   = { 0x0Bu, 0x03u, 0x03u, 0x07u, 0x1Fu };
    uint8_t idx = odroid_settings_turbo_interval_get();
    if (idx > 4) idx = 2;

    uint8_t turbo_mask = odroid_settings_turbo_mask_get();
    bool any_turbo_held =
        (joystick->values[ODROID_INPUT_A]      && (turbo_mask & TURBO_PHYS_A))      ||
        (joystick->values[ODROID_INPUT_B]      && (turbo_mask & TURBO_PHYS_B))      ||
        (joystick->values[ODROID_INPUT_Y]      && (turbo_mask & TURBO_PHYS_SELECT)) ||
        (joystick->values[ODROID_INPUT_X]      && (turbo_mask & TURBO_PHYS_START))  ||
        (joystick->values[ODROID_INPUT_START]  && (turbo_mask & TURBO_PHYS_GAME))   ||
        (joystick->values[ODROID_INPUT_SELECT] && (turbo_mask & TURBO_PHYS_TIME))   ||
        joystick->values[ODROID_INPUT_START] ||
        joystick->values[ODROID_INPUT_SELECT];

    /* Reset phase on fresh press so taps & combos fire immediately for >=2 frames */
    if (any_turbo_held && !common_turbo_prev_held) {
        common_turbo_frame = 0;
    }
    common_turbo_prev_held = any_turbo_held;

    uint32_t phase = common_turbo_frame % period_tbl[idx];
    common_turbo_pulse = ((mask_tbl[idx] >> phase) & 1u) != 0;
    common_turbo_frame++;

    if (!common_turbo_pulse && turbo_mask != 0u) {
        if (turbo_mask & TURBO_PHYS_A)      joystick->values[ODROID_INPUT_A]      = 0;
        if (turbo_mask & TURBO_PHYS_B)      joystick->values[ODROID_INPUT_B]      = 0;
        if (turbo_mask & TURBO_PHYS_SELECT) joystick->values[ODROID_INPUT_Y]      = 0;
        if (turbo_mask & TURBO_PHYS_START)  joystick->values[ODROID_INPUT_X]      = 0;
        if (turbo_mask & TURBO_PHYS_GAME)   joystick->values[ODROID_INPUT_START]  = 0;
        if (turbo_mask & TURBO_PHYS_TIME)   joystick->values[ODROID_INPUT_SELECT] = 0;
    }
}

__attribute__((optimize("unroll-loops"))) static void draw_multisync_status() {
    uint16_t color = multisync_is_synchronized() ? 0b0000011111100000 : 0b1111100000000000; // Green & red
    // The inactive buffer is actually the active buffer since swap is normally already called at this point.
    // And if not then a direct inactive buffer write is also what we need (in case of a skipped frame)
    pixel_t *fb = lcd_get_inactive_buffer();
    for (uint16_t x = 0; x < GW_LCD_WIDTH; x++) {
        fb[x + GW_LCD_WIDTH * 0] = color;
        fb[x + GW_LCD_WIDTH * (GW_LCD_HEIGHT - 1)] = color;
    }
    for (uint16_t y = 0; y < GW_LCD_HEIGHT; y++) {
        fb[0 + GW_LCD_WIDTH * y] = color;
        fb[(GW_LCD_WIDTH - 1) + GW_LCD_WIDTH * y] = color;
    }
}

void common_emu_sound_sync_mark_dma(void) {
    if (odroid_settings_DebugMenuMultisyncDebug_get()) {
        draw_multisync_status();
    }
    sync_last_dma_counter = dma_counter;
    sync_last_lcd_counter = lcd_get_frame_counter();
}

void common_emu_sound_sync(bool use_nops) {
    if (odroid_settings_DebugMenuMultisyncDebug_get()) {
        draw_multisync_status();
    }

    if (!common_emu_state.skip_frames) {
        if (audio_is_hw_active()) {
            if (sync_last_dma_counter == 0) {
                sync_last_dma_counter = dma_counter;
            }
            for (uint8_t p = 0; p < common_emu_state.pause_frames + 1; p++) {
                while (dma_counter == sync_last_dma_counter && audio_is_hw_active()) {
                    if (use_nops) {
                        __NOP();
                    } else {
                        cpumon_sleep();
                    }
                }
                sync_last_dma_counter = dma_counter;
            }
            sync_last_lcd_counter = lcd_get_frame_counter();
        } else {
            /* Audio HW powered off (muted): pace strictly to LTDC VBlank via __WFI() */
            if (sync_last_lcd_counter == 0) {
                sync_last_lcd_counter = lcd_get_frame_counter();
            }
            for (uint8_t p = 0; p < common_emu_state.pause_frames + 1; p++) {
                while (lcd_get_frame_counter() == sync_last_lcd_counter) {
                    if (use_nops) {
                        __NOP();
                    } else {
                        cpumon_sleep();
                    }
                }
                sync_last_lcd_counter = lcd_get_frame_counter();
            }
            sync_last_dma_counter = dma_counter;
        }
    }
}

bool common_emu_sound_loop_is_muted() {
    if (audio_mute || odroid_audio_volume_get() == ODROID_AUDIO_VOLUME_MIN || !audio_is_hw_active()) {
        if (audio_is_hw_active()) {
            audio_clear_active_buffer();
        }
        return true;
    }
    return false;
}

uint8_t common_emu_sound_get_volume() {
    return volume_tbl[odroid_audio_volume_get()];
}

static const uint16_t dvfs_tier_mhz[POWER_TIER_COUNT] = { 64, 88, 160, 224, 280 };

void common_emu_dvfs_reset(power_tier_t initial_tier) {
    dvfs_busy_ema_x8 = 50u << 3;
    dvfs_last_pct = 50;
    dvfs_high_streak = 0;
    dvfs_low_streak = 0;
    if (odroid_settings_effective_power_profile_get() == 2) {
        power_set_tier(POWER_TIER_P4_280M);
    } else {
        power_set_tier(initial_tier);
    }
    common_emu_enable_dwt_cycles();
}

uint8_t common_emu_dvfs_get_busy_pct(void) {
    uint32_t v = (dvfs_busy_ema_x8 + 4u) >> 3;
    return (uint8_t)(v > 100u ? 100u : v);
}

uint8_t common_emu_dvfs_get_raw_pct(void) {
    return dvfs_last_pct;
}

uint8_t common_cpumon_get_wfi_pct(void) {
    uint32_t v = (cpumon_wfi_ema_x8 + 4u) >> 3;
    return (uint8_t)(v > 100u ? 100u : v);
}

void common_emu_dvfs_update(uint32_t busy_cycles, bool frame_skipped,
                            power_tier_t min_tier, power_tier_t max_tier) {
    uint8_t profile = odroid_settings_effective_power_profile_get();
    power_tier_t cur = power_get_tier();

    uint32_t fps = (common_emu_state.frame_time_10us >= 1900) ? 50u : 60u;
    uint32_t cur_mhz = power_get_sysclk_mhz();
    uint32_t budget = cur_mhz * (1000000u / fps);
    uint32_t pct = budget ? ((busy_cycles * 100u) / budget) : 100u;
    if (pct > 200u) pct = 200u;
    dvfs_last_pct = (uint8_t)pct;
    uint32_t ema_in = (pct > 100u) ? 100u : pct;
    dvfs_busy_ema_x8 = (uint16_t)(dvfs_busy_ema_x8 - (dvfs_busy_ema_x8 >> 3) + ema_in);

    /* Performance profile -> lock to P4 280 MHz */
    if (profile == 2) {
        if (cur != POWER_TIER_P4_280M) {
            power_set_tier(POWER_TIER_P4_280M);
        }
        dvfs_high_streak = 0;
        dvfs_low_streak = 0;
        return;
    }

    if (cur < min_tier) {
        power_set_tier(min_tier);
        dvfs_high_streak = 0;
        dvfs_low_streak = 0;
        return;
    }
    if (cur > max_tier) {
        power_set_tier(max_tier);
        dvfs_high_streak = 0;
        dvfs_low_streak = 0;
        return;
    }

    const uint32_t up_thresh   = (profile == 1) ? 96u : 94u;
    const uint32_t down_pred   = (profile == 1) ? 88u : 85u;
    const uint8_t  down_frames = (profile == 1) ? 20u : 30u;

    /* Fast ramp-up: never drop 60 FPS */
    if (frame_skipped || pct >= 97u) {
        if (cur < max_tier) {
            power_tier_t next = (cur + 2 <= max_tier) ? (power_tier_t)(cur + 2) : max_tier;
            power_set_tier(next);
        }
        dvfs_high_streak = 0;
        dvfs_low_streak = 0;
        return;
    }

    if (pct > up_thresh) {
        dvfs_low_streak = 0;
        if (++dvfs_high_streak >= 2u) {
            if (cur < max_tier) {
                power_set_tier((power_tier_t)(cur + 1));
            }
            dvfs_high_streak = 0;
        }
        return;
    }

    dvfs_high_streak = 0;

    /* Hysteresis ramp-down using predicted load on (cur - 1) with clean 10-12% deadband */
    if (cur > min_tier) {
        uint32_t next_mhz = dvfs_tier_mhz[cur - 1];
        uint32_t pred_pct = (pct * cur_mhz) / next_mhz;
        if (pred_pct < down_pred) {
            if (++dvfs_low_streak >= down_frames) {
                power_set_tier((power_tier_t)(cur - 1));
                dvfs_low_streak = 0;
            }
            return;
        }
    }
    dvfs_low_streak = 0;
}

void common_power_note_activity(void) {
    power_last_activity_s = uptime_get();
    power_activity_inited = true;
    if (odroid_display_is_dimmed()) {
        odroid_display_set_dimmed(false);
    }
}

bool common_power_check_idle(bool has_input, bool allow_ingame_sleep) {
    if (has_input) {
        bool was_dimmed = odroid_display_is_dimmed();
        common_power_note_activity();
        return was_dimmed;
    }

    uint32_t now = uptime_get();
    if (!power_activity_inited) {
        power_last_activity_s = now;
        power_activity_inited = true;
        return false;
    }
    uint32_t idle_s = now - power_last_activity_s;

    static const uint16_t dim_tbl[3]   = { 0, 30, 60 };
    static const uint16_t sleep_tbl[3] = { 0, 300, 600 };

    uint16_t dim_s = dim_tbl[odroid_settings_auto_dim_get()];
    if (dim_s > 0 && idle_s >= dim_s) {
        odroid_display_set_dimmed(true);
    }

    if (allow_ingame_sleep) {
        uint16_t sleep_s = sleep_tbl[odroid_settings_ingame_sleep_get()];
        if (sleep_s > 0 && idle_s >= sleep_s) {
            audio_stop_playing();
            odroid_display_set_dimmed(false);
            power_set_tier(POWER_TIER_P4_280M);
            odroid_system_emu_save_state_deferred(0);
            odroid_system_sleep();
        }
    }
    return false;
}

bool common_emu_power_profile_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat) {
    (void)repeat;
    if (ACTIVE_FILE != NULL) {
        const char * const ov_labels[4] = { TR(TXT_PWR_GLOBAL), TR(TXT_PWR_AUTO_ECO), TR(TXT_PWR_MAX_BATT), TR(TXT_PWR_PERF) };
        uint8_t ov = odroid_settings_rom_power_override_get(ACTIVE_FILE->id);
        if (event == ODROID_DIALOG_NEXT)      ov = (uint8_t)((ov + 1u) % 4u);
        else if (event == ODROID_DIALOG_PREV) ov = (uint8_t)((ov + 3u) % 4u);
        odroid_settings_rom_power_override_set(ACTIVE_FILE->id, ov);
        strcpy(option->value, ov_labels[ov]);
    } else {
        const char * const labels[3] = { TR(TXT_PWR_AUTO_ECO), TR(TXT_PWR_MAX_BATT), TR(TXT_PWR_PERF) };
        uint8_t p = odroid_settings_power_profile_get();
        if (event == ODROID_DIALOG_NEXT)      p = (uint8_t)((p + 1u) % 3u);
        else if (event == ODROID_DIALOG_PREV) p = (uint8_t)((p + 2u) % 3u);
        odroid_settings_power_profile_set(p);
        strcpy(option->value, labels[p]);
    }
    return event == ODROID_DIALOG_ENTER;
}

/* DWT counter used to measure time execution */
volatile unsigned int *DWT_CONTROL = (unsigned int *)0xE0001000;
volatile unsigned int *DWT_CYCCNT = (unsigned int *)0xE0001004;
volatile unsigned int *DEMCR = (unsigned int *)0xE000EDFC;
volatile unsigned int *LAR = (unsigned int *)0xE0001FB0; // <-- lock access register

void common_emu_enable_dwt_cycles()
{
    /* Use DWT cycle counter to get precision time elapsed during loop.
       The DWT cycle counter is cleared on every loop.
       It may crash if the DWT is used during trace profiling */

    *DEMCR = *DEMCR | 0x01000000;    // enable trace
    *LAR = 0xC5ACCE55;               // <-- added unlock access to DWT (ITM, etc.)registers
    *DWT_CYCCNT = 0;                 // clear DWT cycle counter
    *DWT_CONTROL = *DWT_CONTROL | 1; // enable DWT cycle counter
}

inline __attribute__((always_inline))
unsigned int common_emu_get_dwt_cycles() {
    return *DWT_CYCCNT;
}

inline __attribute__((always_inline))
void common_emu_clear_dwt_cycles() {
    *DWT_CYCCNT = 0;
}

static void cpumon_common(bool sleep){
    uint t0 = get_elapsed_time();
    if(cpumon_stats.last_busy){
        cpumon_stats.busy_ms += t0 - cpumon_stats.last_busy;
    }
    else{
        cpumon_stats.busy_ms = 0;
    }
    if(sleep) __WFI();
    uint t1 = get_elapsed_time();
    cpumon_stats.last_busy = t1;
    cpumon_stats.sleep_ms += t1 - t0;
}


void cpumon_busy(void){
    cpumon_common(false);
}

void cpumon_sleep(void){
    cpumon_common(true);
}

void cpumon_reset(void){
    cpumon_stats.busy_ms = 0;
    cpumon_stats.sleep_ms = 0;
}

/* ============================================================================
 * ChronoDeck Bottom-Center Floating Capsule Toast (Zero HUD Collision)
 * ========================================================================== */

static void draw_ingame_toast_capsule(const char *label, const char *val,
                                      int bar_val, int bar_max, uint16_t accent_c)
{
    uint16_t bg_c      = curr_colors->bg_c;
    uint16_t surface_c = curr_colors->surface_c;
    uint16_t text_c    = curr_colors->sel_fg_c;

    int lw = (label && label[0]) ? i18n_get_text_width(label, curr_lang) : 0;
    int vw = (val && val[0]) ? i18n_get_text_width(val, curr_lang) : 0;
    const int bar_w = 72;

    int w = 14 + lw;
    if (bar_val >= 0 && bar_max > 0) w += 8 + bar_w;
    if (vw > 0) w += 8 + vw;
    w += 8;
    if (w < 104) w = 104;
    if (w > 280) w = 280;

    int x = (GW_LCD_WIDTH - w) / 2;
    const int y = 216;
    const int h = 18;

    njemu_ui_draw_card(x, y, w, h, surface_c, accent_c, true);
    njemu_ui_fill_rect(x + 1, y + 1, 3, h - 2, accent_c);

    int cx = x + 10;
    if (lw > 0) {
        i18n_draw_text_line((uint16_t)cx, (uint16_t)(y + 3), (uint16_t)(lw + 2),
                            label, text_c, surface_c, 1, curr_lang);
        cx += lw + 8;
    }
    if (bar_val >= 0 && bar_max > 0) {
        njemu_ui_draw_bar(cx, y + 5, bar_w, 8, bar_val, bar_max, accent_c, bg_c, curr_colors->border_c);
        cx += bar_w + 8;
    }
    if (vw > 0) {
        njemu_ui_draw_text_r(x + w - 8, y + 3, val, accent_c, surface_c, true);
    }
}

void common_ingame_overlay(void) {
    int8_t level;
    uint8_t turbo_key;
    char vbuf[16];

    /* Top-right Battery HUD stays permanently visible & flicker-free (toasts live at bottom-center) */
    if (odroid_settings_battery_hud_get()) {
        odroid_overlay_draw_battery_hud();
    } else {
        uint16_t percentage = odroid_input_read_battery().percentage;
        if (percentage <= 15) {
            if ((get_elapsed_time() % 1000) < 300)
                odroid_overlay_draw_battery(150, 90);
        }
    }

    if (pause_hint_active && common_emu_state.overlay == INGAME_OVERLAY_NONE) {
        njemu_ui_draw_card(6, 216, 308, 18, curr_colors->surface_c, curr_colors->sel_c, true);
        njemu_ui_fill_rect(7, 217, 3, 16, curr_colors->sel_c);
        i18n_draw_text_line(14, 219, 294,
                            TR(TXT_PAUSE_LEGEND),
                            curr_colors->sel_fg_c, curr_colors->surface_c, 1, curr_lang);
    }

    switch(common_emu_state.overlay)
    {
        case INGAME_OVERLAY_NONE:
            break;
        case INGAME_OVERLAY_VOLUME:
            level = odroid_audio_volume_get();
            if (level == 0) {
                draw_ingame_toast_capsule(TR(TXT_TOAST_VOL), TR(TXT_MUTE), 0, ODROID_AUDIO_VOLUME_MAX, C_ORANGE);
            } else {
                snprintf(vbuf, sizeof(vbuf), "%d/%d", level, ODROID_AUDIO_VOLUME_MAX);
                draw_ingame_toast_capsule(TR(TXT_TOAST_VOL), vbuf, level, ODROID_AUDIO_VOLUME_MAX, curr_colors->sel_c);
            }
            break;
        case INGAME_OVERLAY_BRIGHTNESS:
            level = odroid_display_get_backlight();
            snprintf(vbuf, sizeof(vbuf), "%d/%d", level + 1, ODROID_BACKLIGHT_LEVEL_COUNT);
            draw_ingame_toast_capsule(TR(TXT_TOAST_BRI), vbuf, level, ODROID_BACKLIGHT_LEVEL_COUNT - 1, curr_colors->sel_c);
            break;
        case INGAME_OVERLAY_LOAD:
            draw_ingame_toast_capsule(TR(TXT_STATE_LOADED), NULL, -1, 0, curr_colors->sel_c);
            break;
        case INGAME_OVERLAY_SAVE:
            draw_ingame_toast_capsule(TR(TXT_STATE_SAVED), NULL, -1, 0, curr_colors->badge_s_c);
            break;
        case INGAME_OVERLAY_SC:
            draw_ingame_toast_capsule(TR(TXT_SCREENSHOT_SAVED), NULL, -1, 0, curr_colors->sel_c);
            break;
        case INGAME_OVERLAY_BUTTON_A:
            turbo_key = odroid_settings_turbo_buttons_get();
            draw_ingame_toast_capsule(TR(TXT_TURBO_A), (turbo_key & 1) ? TR(TXT_ON_UP) : TR(TXT_OFF_UP), -1, 0,
                                      (turbo_key & 1) ? curr_colors->badge_s_c : curr_colors->dis_c);
            break;
        case INGAME_OVERLAY_BUTTON_B:
            turbo_key = odroid_settings_turbo_buttons_get();
            draw_ingame_toast_capsule(TR(TXT_TURBO_B), (turbo_key & 2) ? TR(TXT_ON_UP) : TR(TXT_OFF_UP), -1, 0,
                                      (turbo_key & 2) ? curr_colors->badge_s_c : curr_colors->dis_c);
            break;
        case INGAME_OVERLAY_NO_STATE:
            draw_ingame_toast_capsule(TR(TXT_NO_SAVED_STATE), NULL, -1, 0, C_ORANGE);
            break;
    }
}

static void set_ingame_overlay(ingame_overlay_t type){
    common_emu_state.overlay = type;
    common_emu_state.last_overlay_time = get_elapsed_time();
}

void common_set_ingame_overlay(ingame_overlay_t type){
    set_ingame_overlay(type);
}
