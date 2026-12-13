#pragma once

#include <stdint.h>
#include "../mvs_xip_format.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MVS_DISP_CROP_304 = 0, /* Clean 304x224 arcade safe area centered on 320x240 (8px L/R black border) */
    MVS_DISP_FULL_320 = 1  /* Full 320x224 native 1:1 (centered vertically Y=8..231 on 320x240 LCD) */
} mvs_display_mode_t;

typedef struct {
    uint16_t vram_offset;
    uint16_t vram_modulo;
    uint16_t vram_read_buf;
    uint8_t  pal_bank;
    uint8_t  dark_mode;
    uint8_t  fix_use_bios;
    uint8_t  pad[3];
} mvs_video_regs_t;

void     mvs_video_init(const mvs_bios_header_t *bios_hdr, const uint8_t *bios_base,
                        const mvs_xip_header_t *rom_hdr, const uint8_t *rom_base,
                        uint8_t *tile_cache_mem, uint32_t tile_cache_bytes);
void     mvs_video_reset(void);

/* LSPC2 VRAM port access ($3C0000..$3C0005) */
void     mvs_vram_set_offset(uint16_t off);
uint16_t mvs_vram_read_data(void);
void     mvs_vram_write_data(uint16_t val);
void     mvs_vram_set_modulo(uint16_t mod);
uint16_t mvs_vram_get_modulo(void);

/* Palette RAM ($400000..$401FFF) & System Control latches ($3A00xx) */
uint16_t mvs_pal_read16(uint32_t word_off);
void     mvs_pal_write16(uint32_t word_off, uint16_t val);
void     mvs_pal_write8(uint32_t byte_off, uint8_t val);
void     mvs_video_set_pal_bank(uint8_t bank);
void     mvs_video_set_dark_mode(uint8_t dark);
void     mvs_video_set_fix_bios(uint8_t use_bios);

/* Scanline renderer (supports both full-frame y=16..239 and mid-frame IRQ2 raster splits!) */
void     mvs_video_clear_letterbox(uint16_t *lcd_fb);
void     mvs_video_render_lines(uint16_t *lcd_fb, int y_start, int y_end,
                                mvs_display_mode_t disp_mode,
                                uint8_t auto_anim_cnt, uint8_t auto_anim_disabled);

/* Cache stats & SaveState accessors */
void     mvs_video_get_cache_stats(uint32_t *hits, uint32_t *misses);
void     mvs_video_get_regs(mvs_video_regs_t *out);
void     mvs_video_set_regs(const mvs_video_regs_t *in);
void     mvs_video_rebuild_palette(void);

/* Exposed Split VRAM & Palette buffers for streaming LZSS4K SaveState */
extern uint16_t mvs_vram_lo[0x8000];
extern uint16_t mvs_vram_hi[0x0800];
extern uint16_t mvs_pal_ram[2][0x1000];

#ifdef __cplusplus
}
#endif
