#ifndef CPS1_MACHINE_H
#define CPS1_MACHINE_H

#include <stdint.h>
#include "../cps1_xip_format.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Active-high player 1 input bitmask passed from platform front-end */
#define CPS1_BTN_RIGHT  (1u << 0)
#define CPS1_BTN_LEFT   (1u << 1)
#define CPS1_BTN_DOWN   (1u << 2)
#define CPS1_BTN_UP     (1u << 3)
#define CPS1_BTN_1      (1u << 4)
#define CPS1_BTN_2      (1u << 5)
#define CPS1_BTN_3      (1u << 6)
#define CPS1_BTN_START  (1u << 7)
#define CPS1_BTN_COIN   (1u << 8)
#define CPS1_BTN_SERV   (1u << 9)

typedef struct {
    uint16_t buttons;
    int16_t  dial_delta; /* For Forgotten Worlds rotary dial */
} cps1_input_t;

typedef enum {
    CPS1_DISP_FIT_6_5  = 0, /* 384x224 -> 320x224 integer 6:5 blended (default horizontal) */
    CPS1_DISP_CROP_1_1 = 1, /* 1:1 sharp center 320x224 crop */
    CPS1_DISP_YOKO_FIT = 2, /* Vertical games: rotated 90 deg upright on horizontal G&W (default) */
    CPS1_DISP_TATE_90  = 3  /* Vertical games: hold G&W vertically (full 224x320 screen) */
} cps1_display_mode_t;

typedef struct {
    int  (*read)(void *ctx, void *buf, uint32_t len);
    int  (*write)(void *ctx, const void *buf, uint32_t len);
    void *ctx;
} cps1_stream_io_t;

typedef struct {
    uint32_t m68k_cycles;
    uint32_t z80_cycles;
    uint32_t tile_cache_hits;
    uint32_t tile_cache_misses;
    uint32_t frame_count;
} cps1_stats_t;

/* Lifecycle */
int  cps1_init(const uint8_t *xip_rom, uint32_t rom_size,
               uint8_t *free_ram, uint32_t free_ram_size);
void cps1_reset(void);
void cps1_shutdown(void);

/* Run 1 full 60Hz frame (video optional for frameskip; audio optional when muted!) */
void cps1_run_frame(uint16_t *lcd_fb, int render_video,
                    int16_t *audio_out, int audio_samples,
                    const cps1_input_t *inp, cps1_display_mode_t disp_mode);
void cps1_set_z80_mute_skip(int enable);
void cps1_set_volume_scale(uint16_t factor);
void    cps1_set_dip(int bank, uint8_t val);
uint8_t cps1_get_dip(int bank);
void    cps1_get_default_dips(uint8_t out[3]);

/* Hardware queries (read from active .cps1x header) */
int         cps1_audio_rate(void);      /* 24000 (QSound) or 22050 (YM2151+OKI) */
int         cps1_is_vertical(void);
int         cps1_is_qsound(void);
int         cps1_is_dial(void);
int         cps1_has_3btn(void);
int         cps1_has_eeprom(void);
const char *cps1_short_name(void);

/* Streaming SaveState (256-byte chunk friendly) & 128-byte EEPROM persistence */
int  cps1_state_save(const cps1_stream_io_t *io);
int  cps1_state_load(const cps1_stream_io_t *io);
void cps1_eeprom_get(uint8_t out_data[128]);
void cps1_eeprom_set(const uint8_t in_data[128]);

/* Live in-game Cheat engine (FBNeo / Retro-Go ADDR:VAL format, e.g. "FF8000:63+FF8002:09") */
#define CPS1_MAX_ACTIVE_CHEATS 32
void cps1_cheat_clear(void);
int  cps1_cheat_add_string(const char *code_str);
int  cps1_cheat_count(void);

/* Diagnostics & test inspection */
void     cps1_get_stats(cps1_stats_t *out);
uint8_t  cps1_debug_read_wram8(uint32_t offset);
uint16_t cps1_debug_read_wram16(uint32_t offset);

/* ---- Internal machine <-> video/eeprom linkage ---- */
extern uint8_t                  cps1_ram[0x10000];
extern uint16_t                 cps1_gfxram[0x18000];
extern uint16_t                 cps1_output[0x80];
extern const cps1_xip_header_t *cps1_hdr;
extern const uint8_t           *cps1_xip_base;

/* EEPROM internal API */
void    cps1_eeprom_init(void);
uint8_t cps1_eeprom_read_bit(void);
void    cps1_eeprom_write_port(uint8_t data);
int     cps1_eeprom_save_state(const cps1_stream_io_t *io);
int     cps1_eeprom_load_state(const cps1_stream_io_t *io);

/* Video internal API */
void cps1_video_init(uint8_t *tile_cache_mem, uint32_t tile_cache_bytes);
void cps1_video_reset(void);
void cps1_video_objram_latch(void);
void cps1_video_render_frame(uint16_t *lcd_fb, cps1_display_mode_t disp_mode, uint32_t frame_num);
void cps1_video_get_cache_stats(uint32_t *hits, uint32_t *misses);
int  cps1_video_save_state(const cps1_stream_io_t *io);
int  cps1_video_load_state(const cps1_stream_io_t *io);

#ifdef __cplusplus
}
#endif

#endif /* CPS1_MACHINE_H */
