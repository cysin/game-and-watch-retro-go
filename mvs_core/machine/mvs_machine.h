#pragma once

#include <stdint.h>
#include "../mvs_xip_format.h"
#include "mvs_video.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Active-high player 1 input bitmask passed from platform front-end */
#define MVS_BTN_UP      (1u << 0)
#define MVS_BTN_DOWN    (1u << 1)
#define MVS_BTN_LEFT    (1u << 2)
#define MVS_BTN_RIGHT   (1u << 3)
#define MVS_BTN_A       (1u << 4)
#define MVS_BTN_B       (1u << 5)
#define MVS_BTN_C       (1u << 6)
#define MVS_BTN_D       (1u << 7)
#define MVS_BTN_START   (1u << 8)
#define MVS_BTN_SELECT  (1u << 9)
#define MVS_BTN_COIN    (1u << 10)
#define MVS_BTN_SERVICE (1u << 11)
#define MVS_BTN_TEST    (1u << 12)

typedef struct {
    uint16_t buttons;
    uint16_t pad;
} mvs_input_t;

typedef struct {
    int  (*read)(void *ctx, void *buf, uint32_t len);
    int  (*write)(void *ctx, const void *buf, uint32_t len);
    void *ctx;
} mvs_stream_io_t;

typedef struct {
    uint32_t m68k_cycles;
    uint32_t z80_cycles;
    uint32_t tile_cache_hits;
    uint32_t tile_cache_misses;
    uint32_t frame_count;
    uint32_t irq2_count;
} mvs_stats_t;

/* Lifecycle */
int  mvs_init(const uint8_t *bios_xip, uint32_t bios_size,
              const uint8_t *rom_xip, uint32_t rom_size,
              uint8_t *free_ram, uint32_t free_ram_size,
              uint32_t rtc_year, uint32_t rtc_month, uint32_t rtc_day,
              uint32_t rtc_wday, uint32_t rtc_hour, uint32_t rtc_min, uint32_t rtc_sec);
void mvs_reset(void);
void mvs_shutdown(void);

/* Run 1 full frame (video optional for frameskip; audio_out=NULL engages Zero-Decode Mute!) */
void mvs_run_frame(uint16_t *lcd_fb, int render_video,
                   int16_t *audio_out, int audio_samples,
                   const mvs_input_t *inp, mvs_display_mode_t disp_mode);

/* Repaint current VRAM/Palette snapshot to LCD (used for Pause Menu frosted background) */
void mvs_video_render_snapshot(uint16_t *lcd_fb, mvs_display_mode_t disp_mode);

/* Fused output volume scaling (0..256, 256=unity) */
void mvs_set_volume_scale(uint16_t factor);

/* Hardware DIP switch (active-low; default 0xFF = normal MVS; bit 6=0 Freeplay, bit 7=0 Test) */
void    mvs_set_dip(uint8_t dip);
uint8_t mvs_get_dip(void);

/* Hardware queries */
int         mvs_audio_rate(void); /* 24000 Hz */
uint8_t     mvs_default_ctrl_preset(void);
const char *mvs_short_name(void);

/* Streaming LZSS4K+RLE SaveState ("MVSS", fits 128 KB flash slot) */
int  mvs_state_save(const mvs_stream_io_t *io);
int  mvs_state_load(const mvs_stream_io_t *io);

/* Live in-game 68K WRAM Cheat engine (0x100000..0x10FFFF, format "100377:03+1004C0:0A") */
#define MVS_MAX_ACTIVE_CHEATS 32
void mvs_cheat_clear(void);
int  mvs_cheat_add_string(const char *code_str);
int  mvs_cheat_count(void);

/* Diagnostics & test inspection */
void     mvs_get_stats(mvs_stats_t *out);
uint8_t  mvs_debug_read_wram8(uint32_t offset);
uint16_t mvs_debug_read_wram16(uint32_t offset);
uint8_t  mvs_debug_read_sram8(uint32_t offset);
uint32_t mvs_debug_get_68k_pc(void);
uint8_t  mvs_debug_get_z80_reply(void);

#ifdef __cplusplus
}
#endif
