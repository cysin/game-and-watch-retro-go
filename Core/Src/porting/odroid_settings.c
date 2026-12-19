#include <assert.h>
#include <stddef.h>
#include <string.h>

#include "odroid_system.h"
#include "odroid_settings.h"
#include "rom_manager.h"
#include "main.h"
#include "rg_i18n.h"
#include "appid.h"
#include "gui.h"

#ifndef MAX_CHEAT_CODES
#define MAX_CHEAT_CODES 32
#endif

#if (MAX_CHEAT_CODES > 32)
#error MAX_CHEAT_CODES must be <= 32 for 32-bit active_cheats bitmask
#endif

#define CONFIG_MAGIC      0xcafef00dU
#define CONFIG_VERSION_10 10U
#define CONFIG_VERSION_11 11U
#define CONFIG_VERSION_12 12U
#define CONFIG_VERSION_13 13U
#define CONFIG_VERSION    14U

#define LANG_CFG_TAG      0xA0u  /* tags persistent_config_t.language so legacy font values read as English */

#define CONFIG_ROM_SLOTS  ((ROM_COUNT) > 192 ? 192 : ((ROM_COUNT) > 0 ? (ROM_COUNT) : 1))

typedef struct app_config {
    uint8_t disp_scaling;
    uint8_t disp_filter;
} app_config_t;

/* Legacy v10 header prefix (for clean v10 -> v11 global preference migration) */
typedef struct {
    uint32_t magic;
    uint8_t  version;
    uint8_t  backlight;
    uint8_t  start_action;
    uint8_t  volume;
    uint8_t  font_size;
    uint8_t  theme;
    uint8_t  colors;
    uint8_t  turbo_buttons;
    uint8_t  turbo_interval;
    uint8_t  nes_gametime_mode;
    uint8_t  cps1_gametime_mode;
    uint8_t  power_profile;
    uint8_t  nes_audio_rate;
    uint8_t  cps1_z80_mute_skip;
    uint8_t  auto_dim_mode;
    uint8_t  ingame_sleep_mode;
    uint8_t  font;
} persistent_config_v10_prefix_t;

typedef struct persistent_config {
    uint32_t magic;
    uint8_t  version;

    uint8_t  backlight;
    uint8_t  volume;
    uint8_t  font_size;
    uint8_t  colors;
    uint8_t  language;            /* UI language: LANG_CFG_TAG | index (legacy font byte; untagged = English) */
    uint8_t  turbo_buttons;       /* Global default: 0=Off, 1=A, 2=B, 3=A+B */
    uint8_t  turbo_interval;      /* Global default: 0=24Hz, 1=20Hz, 2=15Hz, 3=10Hz, 4=6Hz */
    uint8_t  nes_gametime_mode;   /* Global default: 0=Start/Sel, 1=Turbo A/B Hold */
    uint8_t  cps1_gametime_mode;  /* Global default: 0=Auto+T-A, 1=AB+T-A, 2=B3+T-A, 3=Turbo A/B */
    uint8_t  power_profile;       /* Global default: 0=Auto Eco, 1=Max Batt, 2=Perf 280M */
    uint8_t  nes_audio_rate;      /* Global default: 0=24kHz Eco, 1=48kHz HQ */
    uint8_t  cps1_z80_mute_skip;  /* Global default: 0=Off, 1=On */
    uint8_t  auto_dim_mode;       /* 0=Off, 1=30s, 2=60s */
    uint8_t  ingame_sleep_mode;   /* 0=Off, 1=5m, 2=10m */
    bool     debug_clock_always_on;
    bool     multisync_debug;
    uint8_t  battery_hud_off;     /* Uses natural padding byte before startup_file: 0=On (default), 1=Off */
    uint8_t  console_region_jp;   /* Uses 2nd padding byte before startup_file: 0=NES/SNES/GEN, 1=FC/SFC/MD */

    void    *startup_file;

    uint16_t main_menu_timeout_s;
    uint16_t main_menu_selected_tab;
    uint16_t main_menu_cursor;
    uint16_t last_played_rom_id;  /* 0xFFFF = none */
    uint16_t recent_counter;

    app_config_t app[APPID_COUNT];
    rom_config_t rom[CONFIG_ROM_SLOTS];

    uint32_t crc32;
} persistent_config_t;

_Static_assert(sizeof(rom_config_t) == 20, "rom_config_t must remain 20 bytes");
_Static_assert(offsetof(persistent_config_t, startup_file) == 24, "battery_hud_off must preserve v11 layout");
_Static_assert(sizeof(persistent_config_t) <= 4096, "persistent_config_t exceeds 4KB CONFIGFLASH sector");

static const persistent_config_t persistent_config_default = {
    .magic                  = CONFIG_MAGIC,
    .version                = CONFIG_VERSION,
    .backlight              = ODROID_BACKLIGHT_LEVEL6,
    .volume                 = ODROID_AUDIO_VOLUME_MAX / 2,
    .font_size              = 8,
    .colors                 = 0,
    .language               = LANG_CFG_TAG | LANG_EN_US,
    .turbo_buttons          = 0,
    .turbo_interval         = 2,   /* 15Hz (2f on / 2f off) */
    .nes_gametime_mode      = 1,   /* GAME/TIME = dedicated Turbo A/B Hold */
    .cps1_gametime_mode     = 0,   /* GAME = Auto(B3/AB), TIME = Turbo A Hold */
    .power_profile          = 0,   /* Auto Eco DVFS */
    .nes_audio_rate         = 0,   /* 24 kHz Eco */
    .cps1_z80_mute_skip     = 1,   /* Skip CPS1 Z80 when muted */
    .auto_dim_mode          = 2,   /* 60s */
    .ingame_sleep_mode      = 1,   /* 5m */
    .debug_clock_always_on  = false,
    .multisync_debug        = false,
    .battery_hud_off        = 0,   /* In-game Battery HUD ON by default */
    .console_region_jp      = 0,   /* Western console names (NES/SNES/GEN) by default */
    .startup_file           = NULL,
    .main_menu_timeout_s    = 60 * 10,
    .main_menu_selected_tab = 0,
    .main_menu_cursor       = 0,
    .last_played_rom_id     = 0xFFFFu,
    .recent_counter         = 0,
    .app = {
        { 0, 0 },
        { ODROID_DISPLAY_SCALING_CUSTOM, ODROID_DISPLAY_FILTER_SHARP },
        { ODROID_DISPLAY_SCALING_FULL,   ODROID_DISPLAY_FILTER_SHARP },
        { ODROID_DISPLAY_SCALING_FULL,   ODROID_DISPLAY_FILTER_SHARP },
        { ODROID_DISPLAY_SCALING_FIT,    ODROID_DISPLAY_FILTER_SHARP },
        { ODROID_DISPLAY_SCALING_FULL,   ODROID_DISPLAY_FILTER_SHARP },
    },
    .rom = {{ 0 }},
};

__attribute__((section(".configflash"))) __attribute__((aligned(4096))) persistent_config_t persistent_config_flash;
persistent_config_t persistent_config_ram;

static inline rom_config_t *active_rom_cfg(void)
{
    if (!ACTIVE_FILE || ACTIVE_FILE->id >= CONFIG_ROM_SLOTS) return NULL;
    return &persistent_config_ram.rom[ACTIVE_FILE->id];
}

static bool odroid_settings_inited = false;

void odroid_settings_init(void)
{
    if (odroid_settings_inited) {
        return;
    }
    odroid_settings_inited = true;

    memcpy(&persistent_config_ram, &persistent_config_flash, sizeof(persistent_config_t));

    if (persistent_config_ram.magic != CONFIG_MAGIC) {
        odroid_settings_reset();
    } else if (persistent_config_ram.version == CONFIG_VERSION_10) {
        /* Smooth v10 -> v11 migration preserving user's global preferences */
        persistent_config_v10_prefix_t v10;
        memcpy(&v10, &persistent_config_flash, sizeof(v10));
        odroid_settings_reset();
        if (v10.backlight < ODROID_BACKLIGHT_LEVEL_COUNT) persistent_config_ram.backlight = v10.backlight;
        if (v10.volume <= ODROID_AUDIO_VOLUME_MAX)        persistent_config_ram.volume = v10.volume;
        if (v10.colors < gui_colors_count)                persistent_config_ram.colors = v10.colors;
        if (v10.turbo_buttons <= 3)                       persistent_config_ram.turbo_buttons = v10.turbo_buttons;
        if (v10.turbo_interval <= 4)                      persistent_config_ram.turbo_interval = v10.turbo_interval;
        if (v10.nes_gametime_mode <= 1)                   persistent_config_ram.nes_gametime_mode = v10.nes_gametime_mode;
        if (v10.cps1_gametime_mode <= 3)                  persistent_config_ram.cps1_gametime_mode = v10.cps1_gametime_mode;
        if (v10.power_profile <= 2)                       persistent_config_ram.power_profile = v10.power_profile;
        if (v10.nes_audio_rate <= 1)                      persistent_config_ram.nes_audio_rate = v10.nes_audio_rate;
        persistent_config_ram.cps1_z80_mute_skip = v10.cps1_z80_mute_skip ? 1u : 0u;
        if (v10.auto_dim_mode <= 2)                       persistent_config_ram.auto_dim_mode = v10.auto_dim_mode;
        if (v10.ingame_sleep_mode <= 2)                   persistent_config_ram.ingame_sleep_mode = v10.ingame_sleep_mode;
    } else if (persistent_config_ram.version == CONFIG_VERSION_11 ||
               persistent_config_ram.version == CONFIG_VERSION_12 ||
               persistent_config_ram.version == CONFIG_VERSION_13) {
        /* Clean v11/v12/v13 -> v14 migration: preserve all global preferences + app[] scaling,
         * while cleanly resetting rom[] so added/reordered ROM IDs never inherit stale/0xFF fields. */
        uint8_t old_ver = persistent_config_ram.version;
        persistent_config_t old_cfg;
        memcpy(&old_cfg, &persistent_config_flash, sizeof(old_cfg));
        odroid_settings_reset();
        if (old_cfg.backlight < ODROID_BACKLIGHT_LEVEL_COUNT) persistent_config_ram.backlight = old_cfg.backlight;
        if (old_cfg.volume <= ODROID_AUDIO_VOLUME_MAX)        persistent_config_ram.volume = old_cfg.volume;
        if (old_cfg.colors < gui_colors_count)                persistent_config_ram.colors = old_cfg.colors;
        persistent_config_ram.language = old_cfg.language;
        if (old_cfg.turbo_buttons <= 3)                       persistent_config_ram.turbo_buttons = old_cfg.turbo_buttons;
        if (old_cfg.turbo_interval <= 4)                      persistent_config_ram.turbo_interval = old_cfg.turbo_interval;
        if (old_cfg.nes_gametime_mode <= 1)                   persistent_config_ram.nes_gametime_mode = old_cfg.nes_gametime_mode;
        if (old_cfg.cps1_gametime_mode <= 3)                  persistent_config_ram.cps1_gametime_mode = old_cfg.cps1_gametime_mode;
        if (old_cfg.power_profile <= 2)                       persistent_config_ram.power_profile = old_cfg.power_profile;
        if (old_cfg.nes_audio_rate <= 1)                      persistent_config_ram.nes_audio_rate = old_cfg.nes_audio_rate;
        persistent_config_ram.cps1_z80_mute_skip = old_cfg.cps1_z80_mute_skip ? 1u : 0u;
        if (old_cfg.auto_dim_mode <= 2)                       persistent_config_ram.auto_dim_mode = old_cfg.auto_dim_mode;
        if (old_cfg.ingame_sleep_mode <= 2)                   persistent_config_ram.ingame_sleep_mode = old_cfg.ingame_sleep_mode;
        persistent_config_ram.battery_hud_off = old_cfg.battery_hud_off ? 1u : 0u;
        persistent_config_ram.debug_clock_always_on = old_cfg.debug_clock_always_on;
        persistent_config_ram.multisync_debug = old_cfg.multisync_debug;
        if (old_ver == CONFIG_VERSION_12) {
            const uint8_t *flash_bytes = (const uint8_t *)&persistent_config_flash;
            memcpy(persistent_config_ram.app, flash_bytes + offsetof(persistent_config_t, app), 5u * sizeof(app_config_t));
        } else if (old_ver == CONFIG_VERSION_13) {
            memcpy(persistent_config_ram.app, old_cfg.app, sizeof(persistent_config_ram.app));
        }
    } else if (persistent_config_ram.version != CONFIG_VERSION) {
        odroid_settings_reset();
    } else {
        uint32_t expected_crc = persistent_config_flash.crc32;
        persistent_config_ram.crc32 = 0;
        persistent_config_ram.crc32 = crc32_le(0, (unsigned char *)&persistent_config_ram, sizeof(persistent_config_t));
        if (persistent_config_ram.crc32 != expected_crc) {
            odroid_settings_reset();
        }
    }

    curr_colors = (colors_t *)(&gui_colors[odroid_settings_colors_get()]);
    i18n_set_language(odroid_settings_language_get());
}

void odroid_settings_commit(void)
{
    persistent_config_ram.crc32 = 0;
    persistent_config_ram.crc32 = crc32_le(0, (unsigned char *)&persistent_config_ram, sizeof(persistent_config_t));
    store_save((const uint8_t *)&persistent_config_flash,
               (const uint8_t *)&persistent_config_ram,
               sizeof(persistent_config_t));
}

void odroid_settings_reset(void)
{
    memcpy(&persistent_config_ram, &persistent_config_default, sizeof(persistent_config_t));
}

/* ---------------- Per-ROM configuration helpers ---------------- */

rom_config_t *odroid_settings_rom_get(uint32_t rom_id)
{
    if (rom_id >= CONFIG_ROM_SLOTS) return NULL;
    return &persistent_config_ram.rom[rom_id];
}

void odroid_settings_rom_ensure_init(uint32_t rom_id, bool is_cps1, uint8_t cps1_default_disp)
{
    rom_config_t *rc = odroid_settings_rom_get(rom_id);
    if (!rc || (rc->flags & ROM_FLAG_CONFIGURED)) return;

    rc->flags |= ROM_FLAG_CONFIGURED;
    uint8_t tb = persistent_config_ram.turbo_buttons & 3u;
    uint8_t sp = persistent_config_ram.turbo_interval <= 4u ? persistent_config_ram.turbo_interval : 2u;
    uint8_t gt = is_cps1 ? (persistent_config_ram.cps1_gametime_mode & 3u)
                         : (persistent_config_ram.nes_gametime_mode & 1u);
    rc->turbo_cfg = (uint8_t)(tb | (sp << 2) | (gt << 5));
    rc->power_override = 0u; /* Global */
    rc->nes_oc_mode = 0u;
    rc->turbo_ext = 0u;

    if (is_cps1) {
        rc->video_cfg = cps1_default_disp;
        if (!persistent_config_ram.cps1_z80_mute_skip) {
            rc->flags |= ROM_FLAG_AUDIO_ALT;
        }
    } else {
        uint8_t sc = persistent_config_ram.app[APPID_NES].disp_scaling & 3u;
        uint8_t fl = persistent_config_ram.app[APPID_NES].disp_filter & 3u;
        rc->video_cfg = (uint8_t)((fl << 6) | (sc << 4) | 0u); /* palette 0 */
        if (persistent_config_ram.nes_audio_rate) {
            rc->flags |= ROM_FLAG_AUDIO_ALT;
        }
    }
}

bool odroid_settings_rom_is_favorite(uint32_t rom_id)
{
    rom_config_t *rc = odroid_settings_rom_get(rom_id);
    return rc && ((rc->flags & ROM_FLAG_FAVORITE) != 0u);
}

void odroid_settings_rom_toggle_favorite(uint32_t rom_id)
{
    rom_config_t *rc = odroid_settings_rom_get(rom_id);
    if (!rc) return;
    rc->flags ^= ROM_FLAG_FAVORITE;
}

void odroid_settings_rom_note_played(uint32_t rom_id)
{
    rom_config_t *rc = odroid_settings_rom_get(rom_id);
    if (!rc) return;
    persistent_config_ram.last_played_rom_id = (uint16_t)rom_id;
    persistent_config_ram.recent_counter++;
    if (persistent_config_ram.recent_counter == 0u) {
        persistent_config_ram.recent_counter = 1u;
    }
    rc->recent_seq = persistent_config_ram.recent_counter;
}

uint16_t odroid_settings_last_played_rom_id_get(void)
{
    return persistent_config_ram.last_played_rom_id;
}

uint32_t odroid_settings_rom_save_time_get(uint32_t rom_id)
{
    rom_config_t *rc = odroid_settings_rom_get(rom_id);
    return rc ? rc->save_time_packed : 0u;
}

void odroid_settings_rom_save_time_set(uint32_t rom_id, uint32_t packed_rtc)
{
    rom_config_t *rc = odroid_settings_rom_get(rom_id);
    if (rc) rc->save_time_packed = packed_rtc;
}

uint8_t odroid_settings_rom_power_override_get(uint32_t rom_id)
{
    rom_config_t *rc = odroid_settings_rom_get(rom_id);
    if (!rc || rc->power_override > 3u) return 0u;
    return rc->power_override;
}

void odroid_settings_rom_power_override_set(uint32_t rom_id, uint8_t ov)
{
    rom_config_t *rc = odroid_settings_rom_get(rom_id);
    if (rc) rc->power_override = (ov > 3u) ? 0u : ov;
}

uint8_t odroid_settings_effective_power_profile_get(void)
{
    rom_config_t *rc = active_rom_cfg();
    if (rc && rc->power_override >= 1u && rc->power_override <= 3u) {
        return (uint8_t)(rc->power_override - 1u);
    }
    return odroid_settings_power_profile_get();
}

/* ---------------- Global UI & hardware getters/setters ---------------- */

int8_t odroid_settings_colors_get(void)
{
    if (persistent_config_ram.colors >= gui_colors_count)
        persistent_config_ram.colors = 0;
    return (int8_t)persistent_config_ram.colors;
}

void odroid_settings_colors_set(int8_t colors)
{
    if (colors < 0) colors = 0;
    else if (colors >= gui_colors_count) colors = (int8_t)(gui_colors_count - 1);
    persistent_config_ram.colors = (uint8_t)colors;
}

int8_t odroid_settings_language_get(void)
{
    uint8_t v = persistent_config_ram.language;
    /* Legacy configs stored a font index (0/1) here: anything untagged means English */
    if ((v & 0xF0u) != LANG_CFG_TAG)
        return LANG_EN_US;
    v &= 0x0Fu;
    return (v < (uint8_t)gui_lang_count) ? (int8_t)v : LANG_EN_US;
}

void odroid_settings_language_set(int8_t lang)
{
    if (lang < 0 || lang >= gui_lang_count) lang = LANG_EN_US;
    persistent_config_ram.language = (uint8_t)(LANG_CFG_TAG | (uint8_t)lang);
}

/* ---------------- Context-aware (per-ROM in-game / global in menu) ---------------- */

int8_t odroid_settings_turbo_buttons_get(void)
{
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        return (int8_t)(rc->turbo_cfg & 3u);
    }
    if (persistent_config_ram.turbo_buttons > 3u) persistent_config_ram.turbo_buttons = 0u;
    return (int8_t)persistent_config_ram.turbo_buttons;
}

void odroid_settings_turbo_buttons_set(int8_t turbo_buttons)
{
    uint8_t v = (turbo_buttons < 0) ? 0u : (turbo_buttons > 3 ? 3u : (uint8_t)turbo_buttons);
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        rc->turbo_cfg = (uint8_t)((rc->turbo_cfg & ~3u) | v);
    } else {
        persistent_config_ram.turbo_buttons = v;
    }
}

uint8_t odroid_settings_turbo_mask_get(void)
{
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        return (uint8_t)((rc->turbo_cfg & 3u) | ((rc->turbo_ext & 0x0Fu) << 2));
    }
    return (uint8_t)(odroid_settings_turbo_buttons_get() & 3u);
}

void odroid_settings_turbo_mask_set(uint8_t mask)
{
    mask &= 0x3Fu;
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        rc->turbo_cfg = (uint8_t)((rc->turbo_cfg & ~3u) | (mask & 3u));
        rc->turbo_ext = (uint8_t)((mask >> 2) & 0x0Fu);
    } else {
        persistent_config_ram.turbo_buttons = mask & 3u;
    }
}

uint8_t odroid_settings_turbo_interval_get(void)
{
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        uint8_t sp = (rc->turbo_cfg >> 2) & 7u;
        return (sp > 4u) ? 2u : sp;
    }
    if (persistent_config_ram.turbo_interval > 4u) persistent_config_ram.turbo_interval = 2u;
    return persistent_config_ram.turbo_interval;
}

void odroid_settings_turbo_interval_set(uint8_t interval)
{
    if (interval > 4u) interval = 4u;
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        rc->turbo_cfg = (uint8_t)((rc->turbo_cfg & ~(7u << 2)) | (interval << 2));
    } else {
        persistent_config_ram.turbo_interval = interval;
    }
}

uint8_t odroid_settings_nes_gametime_mode_get(void)
{
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        return (rc->turbo_cfg >> 5) & 1u;
    }
    return persistent_config_ram.nes_gametime_mode ? 1u : 0u;
}

void odroid_settings_nes_gametime_mode_set(uint8_t mode)
{
    uint8_t v = mode ? 1u : 0u;
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        rc->turbo_cfg = (uint8_t)((rc->turbo_cfg & ~(3u << 5)) | (v << 5));
    } else {
        persistent_config_ram.nes_gametime_mode = v;
    }
}

uint8_t odroid_settings_cps1_gametime_mode_get(void)
{
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        return (rc->turbo_cfg >> 5) & 3u;
    }
    return persistent_config_ram.cps1_gametime_mode & 3u;
}

void odroid_settings_cps1_gametime_mode_set(uint8_t mode)
{
    uint8_t v = mode > 3u ? 3u : mode;
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        rc->turbo_cfg = (uint8_t)((rc->turbo_cfg & ~(3u << 5)) | (v << 5));
    } else {
        persistent_config_ram.cps1_gametime_mode = v;
    }
}

uint8_t odroid_settings_power_profile_get(void)
{
    if (persistent_config_ram.power_profile > 2u) persistent_config_ram.power_profile = 0u;
    return persistent_config_ram.power_profile;
}

void odroid_settings_power_profile_set(uint8_t profile)
{
    persistent_config_ram.power_profile = (profile > 2u) ? 2u : profile;
}

uint8_t odroid_settings_nes_audio_rate_get(void)
{
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        return (rc->flags & ROM_FLAG_AUDIO_ALT) ? 1u : 0u;
    }
    return persistent_config_ram.nes_audio_rate ? 1u : 0u;
}

void odroid_settings_nes_audio_rate_set(uint8_t rate)
{
    uint8_t v = rate ? 1u : 0u;
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        if (v) rc->flags |= ROM_FLAG_AUDIO_ALT;
        else   rc->flags &= (uint16_t)~ROM_FLAG_AUDIO_ALT;
    } else {
        persistent_config_ram.nes_audio_rate = v;
    }
}

uint8_t odroid_settings_cps1_z80_mute_skip_get(void)
{
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        /* AUDIO_ALT set means mute-skip OFF; default (0) means mute-skip ON */
        return (rc->flags & ROM_FLAG_AUDIO_ALT) ? 0u : 1u;
    }
    return persistent_config_ram.cps1_z80_mute_skip ? 1u : 0u;
}

void odroid_settings_cps1_z80_mute_skip_set(uint8_t enable)
{
    uint8_t v = enable ? 1u : 0u;
    rom_config_t *rc = active_rom_cfg();
    if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
        if (v) rc->flags &= (uint16_t)~ROM_FLAG_AUDIO_ALT;
        else   rc->flags |= ROM_FLAG_AUDIO_ALT;
    } else {
        persistent_config_ram.cps1_z80_mute_skip = v;
    }
}

uint8_t odroid_settings_auto_dim_get(void)
{
    if (persistent_config_ram.auto_dim_mode > 2u) persistent_config_ram.auto_dim_mode = 2u;
    return persistent_config_ram.auto_dim_mode;
}

void odroid_settings_auto_dim_set(uint8_t mode)
{
    persistent_config_ram.auto_dim_mode = (mode > 2u) ? 2u : mode;
}

uint8_t odroid_settings_ingame_sleep_get(void)
{
    if (persistent_config_ram.ingame_sleep_mode > 2u) persistent_config_ram.ingame_sleep_mode = 1u;
    return persistent_config_ram.ingame_sleep_mode;
}

void odroid_settings_ingame_sleep_set(uint8_t mode)
{
    persistent_config_ram.ingame_sleep_mode = (mode > 2u) ? 2u : mode;
}

bool odroid_settings_battery_hud_get(void)
{
    return persistent_config_ram.battery_hud_off == 0u;
}

void odroid_settings_battery_hud_set(bool enable)
{
    persistent_config_ram.battery_hud_off = enable ? 0u : 1u;
}

bool odroid_settings_console_region_jp_get(void)
{
    return persistent_config_ram.console_region_jp != 0u;
}

void odroid_settings_console_region_jp_set(bool jp)
{
    persistent_config_ram.console_region_jp = jp ? 1u : 0u;
}

int32_t odroid_settings_FontSize_get(void) { return persistent_config_ram.font_size; }
void odroid_settings_FontSize_set(int32_t value) { persistent_config_ram.font_size = (uint8_t)value; }

int32_t odroid_settings_Volume_get(void) { return persistent_config_ram.volume; }
void odroid_settings_Volume_set(int32_t value) { persistent_config_ram.volume = (uint8_t)value; }

int32_t odroid_settings_Backlight_get(void) { return persistent_config_ram.backlight; }
void odroid_settings_Backlight_set(int32_t value) { persistent_config_ram.backlight = (uint8_t)value; }

void *odroid_settings_StartupFile_get(void) { return persistent_config_ram.startup_file; }
void odroid_settings_StartupFile_set(void *value) { persistent_config_ram.startup_file = value; }

uint16_t odroid_settings_MainMenuTimeoutS_get(void)
{
    return ((MIN(persistent_config_ram.main_menu_timeout_s, 3600u) + 59u) / 60u) * 60u;
}
void odroid_settings_MainMenuTimeoutS_set(uint16_t value) { persistent_config_ram.main_menu_timeout_s = value; }

uint16_t odroid_settings_MainMenuSelectedTab_get(void) { return persistent_config_ram.main_menu_selected_tab; }
void odroid_settings_MainMenuSelectedTab_set(uint16_t value) { persistent_config_ram.main_menu_selected_tab = value; }

uint16_t odroid_settings_MainMenuCursor_get(void) { return persistent_config_ram.main_menu_cursor; }
void odroid_settings_MainMenuCursor_set(uint16_t value) { persistent_config_ram.main_menu_cursor = value; }

int32_t odroid_settings_DisplayScaling_get(void)
{
    if (odroid_system_get_app()->id == APPID_NES) {
        rom_config_t *rc = active_rom_cfg();
        if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
            return (int32_t)((rc->video_cfg >> 4) & 3u);
        }
    }
    return persistent_config_ram.app[odroid_system_get_app()->id].disp_scaling;
}

void odroid_settings_DisplayScaling_set(int32_t value)
{
    uint8_t v = (uint8_t)value & 3u;
    if (odroid_system_get_app()->id == APPID_NES) {
        rom_config_t *rc = active_rom_cfg();
        if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
            rc->video_cfg = (uint8_t)((rc->video_cfg & ~(3u << 4)) | (v << 4));
            return;
        }
    }
    persistent_config_ram.app[odroid_system_get_app()->id].disp_scaling = v;
}

int32_t odroid_settings_DisplayFilter_get(void)
{
    if (odroid_system_get_app()->id == APPID_NES) {
        rom_config_t *rc = active_rom_cfg();
        if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
            uint8_t fl = (rc->video_cfg >> 6) & 3u;
            return (fl >= ODROID_DISPLAY_FILTER_COUNT) ? ODROID_DISPLAY_FILTER_SHARP : (int32_t)fl;
        }
    }
    return persistent_config_ram.app[odroid_system_get_app()->id].disp_filter;
}

void odroid_settings_DisplayFilter_set(int32_t value)
{
    uint8_t v = (uint8_t)value & 3u;
    if (odroid_system_get_app()->id == APPID_NES) {
        rom_config_t *rc = active_rom_cfg();
        if (rc && (rc->flags & ROM_FLAG_CONFIGURED)) {
            rc->video_cfg = (uint8_t)((rc->video_cfg & ~(3u << 6)) | (v << 6));
            return;
        }
    }
    persistent_config_ram.app[odroid_system_get_app()->id].disp_filter = v;
}

#if CHEAT_CODES == 1
bool odroid_settings_ActiveGameGenieCodes_is_enabled(uint32_t rom_id, int code_index)
{
    if (rom_id >= CONFIG_ROM_SLOTS || code_index < 0 || code_index >= MAX_CHEAT_CODES) {
        return false;
    }
    return ((persistent_config_ram.rom[rom_id].active_cheats >> code_index) & 1u) != 0u;
}

bool odroid_settings_ActiveGameGenieCodes_set(uint32_t rom_id, int code_index, bool enable)
{
    if (rom_id >= CONFIG_ROM_SLOTS || code_index < 0 || code_index >= MAX_CHEAT_CODES) {
        return false;
    }
    if (enable) {
        persistent_config_ram.rom[rom_id].active_cheats |= (1u << code_index);
    } else {
        persistent_config_ram.rom[rom_id].active_cheats &= ~(1u << code_index);
    }
    return true;
}
#endif

bool odroid_settings_DebugMenuDebugClockAlwaysOn_get(void) { return persistent_config_ram.debug_clock_always_on; }
void odroid_settings_DebugMenuDebugClockAlwaysOn_set(bool value) { persistent_config_ram.debug_clock_always_on = value; }

bool odroid_settings_DebugMenuMultisyncDebug_get(void) { return persistent_config_ram.multisync_debug; }
void odroid_settings_DebugMenuMultisyncDebug_set(bool value) { persistent_config_ram.multisync_debug = value; }
