#pragma once

#include <odroid_system.h>

#include "main.h"
#include "gw_lcd.h"
#include "gw_audio.h"

#define WIDTH  320
#define HEIGHT 240
#define BPP      4

extern const uint8_t volume_tbl[ODROID_AUDIO_VOLUME_MAX + 1];

void common_emu_frame_loop_reset(void);
void common_emu_frame_loop_reset_integrator(void);
bool common_emu_frame_loop(void);
void common_emu_input_reset_for_launch(void);
void common_emu_input_loop(odroid_gamepad_state_t *joystick, odroid_dialog_choice_t *game_options, void_callback_t repaint);
void common_emu_input_loop_handle_turbo(odroid_gamepad_state_t *joystick);
bool common_turbo_is_active(void);
void common_emu_sound_sync(bool use_nops);
void common_emu_sound_sync_mark_dma(void);
bool common_emu_sound_loop_is_muted();
uint8_t common_emu_sound_get_volume();

/* VBlank Auto-DVFS governor & idle backlight/auto-sleep helpers */
void common_emu_dvfs_reset(power_tier_t initial_tier);
void common_emu_dvfs_update(uint32_t busy_cycles, bool frame_skipped,
                            power_tier_t min_tier, power_tier_t max_tier);
uint8_t common_emu_dvfs_get_busy_pct(void);
uint8_t common_emu_dvfs_get_raw_pct(void);
uint8_t common_cpumon_get_wfi_pct(void);
void common_power_note_activity(void);
bool common_power_check_idle(bool has_input, bool allow_ingame_sleep);
bool common_emu_power_profile_cb(odroid_dialog_choice_t *option, odroid_dialog_event_t event, uint32_t repeat);

typedef struct {
    uint last_busy;
    uint busy_ms;
    uint sleep_ms;
} cpumon_stats_t;
extern cpumon_stats_t cpumon_stats;

/**
 * Just calls `__WFI()` and measures time spent sleeping.
 */
void cpumon_sleep(void);
void cpumon_busy(void);
void cpumon_reset(void);


enum {
    INGAME_OVERLAY_NONE,
    INGAME_OVERLAY_VOLUME,
    INGAME_OVERLAY_BRIGHTNESS,
    INGAME_OVERLAY_SAVE,
    INGAME_OVERLAY_LOAD,
    INGAME_OVERLAY_SC,
    INGAME_OVERLAY_BUTTON_A,
    INGAME_OVERLAY_BUTTON_B,
    INGAME_OVERLAY_NO_STATE,
};
typedef uint8_t ingame_overlay_t;
void common_set_ingame_overlay(ingame_overlay_t type);

/**
 * Holds common higher-level emu options that need to be used at not-neat
 * locations in each emulator.
 *
 * There should only be one of these objects instantiated.
 */
typedef struct {
    uint32_t last_sync_time;
    uint32_t last_overlay_time;
    uint16_t skipped_frames;
    int16_t frame_time_10us;
    uint8_t skip_frames:2;
    uint8_t pause_frames:1;
    uint8_t pause_after_frames:3;
    uint8_t startup_frames:2;
    uint8_t overlay:4;
} common_emu_state_t;

extern common_emu_state_t common_emu_state;

// DWT start
void common_emu_enable_dwt_cycles(void);
unsigned int common_emu_get_dwt_cycles(void);
void common_emu_clear_dwt_cycles(void);
// DWT end

/**
 * Drawable stuff over current emulation.
 */
void common_ingame_overlay(void);
