#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Per-ROM persistent flags in rom_config_t.flags */
#define ROM_FLAG_CONFIGURED      (1u << 0)  /* Per-ROM video/input overrides initialized */
#define ROM_FLAG_FAVORITE        (1u << 1)  /* Bookmarked in Favorites ★ */
#define ROM_FLAG_PERF_HUD        (1u << 2)  /* Perf HUD enabled for this ROM */
#define ROM_FLAG_OVERSCAN_V      (1u << 3)  /* NES: vertical overscan crop */
#define ROM_FLAG_OVERSCAN_H      (1u << 4)  /* NES: horizontal overscan crop */
#define ROM_FLAG_SPRITE_LIMIT    (1u << 5)  /* NES: disable 8-sprite/scanline limit */
#define ROM_FLAG_AUDIO_ALT       (1u << 6)  /* NES: 48kHz HQ; CPS1: Z80 mute skip OFF */
#define ROM_FLAG_DIAL_AUTO       (1u << 7)  /* CPS1: Forgotten Worlds Auto-Aim */
#define ROM_FLAG_DIP_CUSTOM      (1u << 8)  /* CPS1: custom DIP A/B/C override active */
#define ROM_FLAG_SWAP_AB         (1u << 9)  /* Per-ROM alternate A/B button layout */

/* Unified 6-bit physical Game & Watch button Turbo mask */
#define TURBO_PHYS_A             (1u << 0)  /* Physical A      (ODROID_INPUT_A)      */
#define TURBO_PHYS_B             (1u << 1)  /* Physical B      (ODROID_INPUT_B)      */
#define TURBO_PHYS_SELECT        (1u << 2)  /* Physical SELECT (ODROID_INPUT_Y)      */
#define TURBO_PHYS_START         (1u << 3)  /* Physical START  (ODROID_INPUT_X)      */
#define TURBO_PHYS_GAME          (1u << 4)  /* Physical GAME   (ODROID_INPUT_START)  */
#define TURBO_PHYS_TIME          (1u << 5)  /* Physical TIME   (ODROID_INPUT_SELECT) */

typedef struct __attribute__((packed)) {
    uint32_t active_cheats;     /* 32-bit live cheat bitmask */
    uint32_t save_time_packed;  /* Packed RTC timestamp when saved (0 = none) */
    uint16_t flags;             /* ROM_FLAG_* bitmask */
    uint16_t recent_seq;        /* Monotonic play order (0 = never played) */
    uint8_t  dip[3];            /* CPS1 DIP A/B/C (valid when ROM_FLAG_DIP_CUSTOM set) */
    uint8_t  video_cfg;         /* NES: [3:0]=pal,[5:4]=sc,[7:6]=fl; CPS1/MVS: [1:0]=disp; SNES: [1:0]=sc,[3:2]=preset */
    uint8_t  turbo_cfg;         /* [1:0]=turbo_A/B(0..3), [4:2]=turbo_speed(0..4), [6:5]=gt_mode(0..3) */
    uint8_t  power_override;    /* 0=Global, 1=Auto Eco, 2=Max Batt, 3=Perf 280M */
    uint8_t  nes_oc_mode;       /* NES: 0=Off, 1=2x-Postrender, 2=2x-VBlank */
    uint8_t  turbo_ext;         /* [3:0]=extra physical button turbo: bit0=SEL, bit1=STA, bit2=GAME, bit3=TIME */
} rom_config_t;

void odroid_settings_init(void);
void odroid_settings_reset(void);
void odroid_settings_commit(void);

/* Global UI & hardware settings */
int32_t  odroid_settings_FontSize_get(void);
void     odroid_settings_FontSize_set(int32_t value);
int32_t  odroid_settings_Volume_get(void);
void     odroid_settings_Volume_set(int32_t value);
int32_t  odroid_settings_Backlight_get(void);
void     odroid_settings_Backlight_set(int32_t value);
void    *odroid_settings_StartupFile_get(void);
void     odroid_settings_StartupFile_set(void *value);

uint16_t odroid_settings_MainMenuTimeoutS_get(void);
void     odroid_settings_MainMenuTimeoutS_set(uint16_t value);
uint16_t odroid_settings_MainMenuSelectedTab_get(void);
void     odroid_settings_MainMenuSelectedTab_set(uint16_t value);
uint16_t odroid_settings_MainMenuCursor_get(void);
void     odroid_settings_MainMenuCursor_set(uint16_t value);

int8_t   odroid_settings_colors_get(void);
void     odroid_settings_colors_set(int8_t colors);
int8_t   odroid_settings_language_get(void);
void     odroid_settings_language_set(int8_t lang);

/* Context-aware (per-ROM when ACTIVE_FILE != NULL, global in browser) */
int8_t   odroid_settings_turbo_buttons_get(void);
void     odroid_settings_turbo_buttons_set(int8_t turbo_buttons);
uint8_t  odroid_settings_turbo_mask_get(void);
void     odroid_settings_turbo_mask_set(uint8_t mask);
uint8_t  odroid_settings_turbo_interval_get(void);
void     odroid_settings_turbo_interval_set(uint8_t interval);
uint8_t  odroid_settings_nes_gametime_mode_get(void);
void     odroid_settings_nes_gametime_mode_set(uint8_t mode);
uint8_t  odroid_settings_cps1_gametime_mode_get(void);
void     odroid_settings_cps1_gametime_mode_set(uint8_t mode);
uint8_t  odroid_settings_nes_audio_rate_get(void);
void     odroid_settings_nes_audio_rate_set(uint8_t rate);
uint8_t  odroid_settings_cps1_z80_mute_skip_get(void);
void     odroid_settings_cps1_z80_mute_skip_set(uint8_t enable);
int32_t  odroid_settings_DisplayScaling_get(void);
void     odroid_settings_DisplayScaling_set(int32_t value);
int32_t  odroid_settings_DisplayFilter_get(void);
void     odroid_settings_DisplayFilter_set(int32_t value);

/* Power & idle policy */
uint8_t  odroid_settings_power_profile_get(void);
void     odroid_settings_power_profile_set(uint8_t profile);
uint8_t  odroid_settings_effective_power_profile_get(void);
uint8_t  odroid_settings_auto_dim_get(void);
void     odroid_settings_auto_dim_set(uint8_t mode);
uint8_t  odroid_settings_ingame_sleep_get(void);
void     odroid_settings_ingame_sleep_set(uint8_t mode);
bool     odroid_settings_battery_hud_get(void);
void     odroid_settings_battery_hud_set(bool enable);
bool     odroid_settings_console_region_jp_get(void);
void     odroid_settings_console_region_jp_set(bool jp);

/* Per-ROM configuration (v11 CONFIGFLASH) */
rom_config_t *odroid_settings_rom_get(uint32_t rom_id);
void          odroid_settings_rom_ensure_init(uint32_t rom_id, bool is_cps1, uint8_t cps1_default_disp);
bool          odroid_settings_rom_is_favorite(uint32_t rom_id);
void          odroid_settings_rom_toggle_favorite(uint32_t rom_id);
void          odroid_settings_rom_note_played(uint32_t rom_id);
uint16_t      odroid_settings_last_played_rom_id_get(void);
uint32_t      odroid_settings_rom_save_time_get(uint32_t rom_id);
void          odroid_settings_rom_save_time_set(uint32_t rom_id, uint32_t packed_rtc);
uint8_t       odroid_settings_rom_power_override_get(uint32_t rom_id);
void          odroid_settings_rom_power_override_set(uint32_t rom_id, uint8_t ov);

#if CHEAT_CODES == 1
bool odroid_settings_ActiveGameGenieCodes_is_enabled(uint32_t rom_id, int code_index);
bool odroid_settings_ActiveGameGenieCodes_set(uint32_t rom_id, int code_index, bool enable);
#endif

bool odroid_settings_DebugMenuDebugClockAlwaysOn_get(void);
void odroid_settings_DebugMenuDebugClockAlwaysOn_set(bool value);
bool odroid_settings_DebugMenuMultisyncDebug_get(void);
void odroid_settings_DebugMenuMultisyncDebug_set(bool value);
