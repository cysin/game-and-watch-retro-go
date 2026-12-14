#ifndef GEN_H
#define GEN_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sega Genesis / Mega Drive 12-bit Joypad Mask (MXYZ SACB RLDU) */
#define GEN_BTN_UP     (1u << 0)
#define GEN_BTN_DOWN   (1u << 1)
#define GEN_BTN_LEFT   (1u << 2)
#define GEN_BTN_RIGHT  (1u << 3)
#define GEN_BTN_B      (1u << 4)
#define GEN_BTN_C      (1u << 5)
#define GEN_BTN_A      (1u << 6)
#define GEN_BTN_START  (1u << 7)
#define GEN_BTN_Z      (1u << 8)
#define GEN_BTN_Y      (1u << 9)
#define GEN_BTN_X      (1u << 10)
#define GEN_BTN_MODE   (1u << 11)

/* Display scaling mode (H40 320x224 is always 1:1 native; controls H32 256x224) */
#define GEN_SCALE_FULL 0u  /* H32 256 -> 320 bilinear; H40 320 -> 320 1:1 */
#define GEN_SCALE_1_1  1u  /* H32 256 centered (32 px borders); H40 320 -> 320 1:1 */

/* Controller type */
#define GEN_PAD_3BTN   0u
#define GEN_PAD_6BTN   1u

/* Region override */
#define GEN_REGION_AUTO    0u
#define GEN_REGION_NTSC_US 1u
#define GEN_REGION_NTSC_JP 2u
#define GEN_REGION_PAL     3u

/* Native YM2612 sample rates (exact 0.00% PLL2 error on STM32H7B0) */
#define GEN_AUDIO_FREQ_NTSC 53267u
#define GEN_AUDIO_FREQ_PAL  52781u

typedef struct {
    char     title[49];
    uint32_t rom_size;
    uint32_t sram_size;
    uint32_t crc32;
    uint8_t  is_pal;
    uint8_t  is_jp;
    uint8_t  is_mdx;
    uint8_t  has_eeprom;
    uint8_t  has_ssf2;
    uint8_t  has_jcart;
} gen_rom_info_t;

typedef struct {
    uint32_t frame_count;
    uint32_t cache_hits;
    uint32_t cache_misses;
    uint32_t dsp_clips;
} gen_stats_t;

/* Core lifecycle */
bool     gen_init(const uint8_t *rom_data, uint32_t rom_size);
void     gen_reset(bool hard);
void     gen_run_frame(uint16_t *fb, uint32_t fb_stride,
                       int16_t *audio_out, uint32_t audio_samples);
void     gen_repaint(uint16_t *fb, uint32_t fb_stride);

/* Configuration & Input */
void     gen_set_joypad(uint16_t p1_mask, uint16_t p2_mask);
void     gen_set_pad_type(uint8_t pad_type); /* GEN_PAD_3BTN / GEN_PAD_6BTN */
void     gen_set_region(uint8_t region);     /* GEN_REGION_* */
void     gen_set_scale_mode(uint8_t mode);   /* GEN_SCALE_FULL / GEN_SCALE_1_1 */
void     gen_set_mute(bool muted);
void     gen_set_volume_scale(uint16_t scale_0_255);

/* Introspection */
void     gen_get_rom_info(gen_rom_info_t *out);
void     gen_get_stats(gen_stats_t *out);
uint32_t gen_get_audio_rate(void);
bool     gen_is_pal(void);

/* Battery SRAM / EEPROM access */
uint8_t *gen_sram_data(void);
uint32_t gen_sram_size(void);
bool     gen_sram_is_dirty(void);
void     gen_sram_clear_dirty(void);

/* Streaming Zero-Heap LZSS4K+RLE SaveState */
#define GEN_STATE_MAGIC   0x5353444Du /* "MDSS" */
#define GEN_STATE_VERSION 1u

uint32_t gen_save_state(uint8_t *dst, uint32_t max_len);
uint32_t gen_save_state_scratch(const uint8_t **buf_out, uint32_t max_len);
void     gen_save_state_scratch_done(void);
bool     gen_load_state(const uint8_t *src, uint32_t len);
bool     gen_validate_state(const uint8_t *src, uint32_t len);

/* Live XIP-Safe Cheat Engine (MD Game Genie XXXX-XXXX & PAR XXXXXX:YYYY / :YY) */
void     gen_cheat_clear(void);
bool     gen_cheat_set(uint32_t index, const char *code, bool enabled);
void     gen_cheat_commit(void);

#ifdef __cplusplus
}
#endif

#endif /* GEN_H */
