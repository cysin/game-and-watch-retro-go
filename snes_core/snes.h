#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* SNES 12-button Joypad bitmask (standard SNES $4218/$4219 shift order) */
#define SNES_BTN_B       (1u << 15)
#define SNES_BTN_Y       (1u << 14)
#define SNES_BTN_SELECT  (1u << 13)
#define SNES_BTN_START   (1u << 12)
#define SNES_BTN_UP      (1u << 11)
#define SNES_BTN_DOWN    (1u << 10)
#define SNES_BTN_LEFT    (1u << 9)
#define SNES_BTN_RIGHT   (1u << 8)
#define SNES_BTN_A       (1u << 7)
#define SNES_BTN_X       (1u << 6)
#define SNES_BTN_L       (1u << 5)
#define SNES_BTN_R       (1u << 4)

/* Horizontal display scaling modes onto 320x240 Game & Watch LCD */
#define SNES_SCALE_4_3   0u  /* 300x224 smooth 4:3 aspect fit (centered X=10) */
#define SNES_SCALE_1_1   1u  /* 256x224 pixel-perfect 1:1 (centered X=32) */
#define SNES_SCALE_FULL  2u  /* 320x224 full width 5:4 stretch (X=0) */

/* Audio output modes */
#define SNES_AUDIO_32K   0u  /* 32,000 Hz native S-DSP (533 NTSC / 640 PAL samples/frame) */
#define SNES_AUDIO_16K   1u  /* 16,000 Hz Eco S-DSP (267 NTSC / 320 PAL samples/frame) */

#define SNES_MAX_CHEATS  32u

typedef struct {
    char     title[24];
    uint8_t  map_type;      /* 0=LoROM, 1=HiROM, 2=ExHiROM */
    bool     is_pal;
    bool     is_fastrom;
    bool     is_compressed; /* true if loaded from .snesx */
    uint32_t rom_size;
    uint32_t sram_size;
    uint32_t crc32;
} snes_rom_info_t;

typedef struct {
    uint32_t cache_hits;
    uint32_t cache_misses;
    uint32_t dsp_clips;
    uint32_t frame_count;
} snes_stats_t;

/* Lifecycle */
bool snes_init(const uint8_t *rom_data, uint32_t rom_size);
void snes_reset(void);
void snes_get_rom_info(snes_rom_info_t *out);
void snes_get_stats(snes_stats_t *out);

/* Configuration */
void snes_set_scale_mode(uint8_t scale_mode);
void snes_set_audio_mode(uint8_t audio_mode); /* SNES_AUDIO_32K or SNES_AUDIO_16K */
void snes_set_mute(bool muted);               /* Zero-Decode Mute (keeps SPC700 live!) */
void snes_set_volume_scale(uint16_t vol_0_255);

/* Input */
void snes_set_joypad(uint16_t p1_mask, uint16_t p2_mask);

/* Run one complete frame.
 * - fb: 320x240 RGB565 framebuffer (or NULL when skipping video)
 * - fb_stride: pixels per row (320 on G&W; 256 allowed for raw 1:1 host capture)
 * - audio_out: mono int16_t buffer (or NULL when muted)
 * - audio_samples: number of mono samples to produce (e.g. 533 for 32kHz NTSC, 267 for 16kHz NTSC)
 */
void snes_run_frame(uint16_t *fb, uint32_t fb_stride,
                    int16_t *audio_out, uint32_t audio_samples);

/* Re-render current PPU state directly to fb (used behind Pause Menu for live scaling preview) */
void snes_repaint(uint16_t *fb, uint32_t fb_stride);

/* Cheat API (XIP-Safe: Game Genie XXXX-XXXX, PAR AAAAAA:VV / AAAAAAVV, AAAAAA=CC?DD, '+' multi-codes) */
void snes_cheat_clear(void);
bool snes_cheat_set(uint32_t index, const char *code_str, bool enabled);
void snes_cheat_enable(uint32_t index, bool enabled);
void snes_cheat_commit(void); /* Rebuilds 4KB XIP RAM shadow pages after toggling cheats */

/* Cart SRAM access (battery-backed SRAM in SRAM4) */
uint8_t *snes_sram_data(void);
uint32_t snes_sram_size(void);
bool     snes_sram_is_dirty(void);
void     snes_sram_clear_dirty(void);

/* Streaming LZSS4K+RLE SaveState ("SNSS" magic, 0 heap allocation) */
#define SNES_STATE_MAGIC 0x53534E53u /* "SNSS" */
uint32_t snes_save_state(uint8_t *dst, uint32_t max_len);
uint32_t snes_save_state_scratch(const uint8_t **buf_out, uint32_t max_len);
void     snes_save_state_scratch_done(void);
bool     snes_load_state(const uint8_t *src, uint32_t len);
bool     snes_validate_state(const uint8_t *src, uint32_t len);

#ifdef __cplusplus
}
#endif
