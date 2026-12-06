#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CPS1X_MAGIC   0x31535043u  /* "CPS1" little-endian */
#define CPS1X_VERSION 1u

/* Hardware & capability flags */
#define CPS1X_FLAG_QSOUND        (1u << 0)  /* QSound board (12MHz 68K, 8MHz Z80, QSound DSP) */
#define CPS1X_FLAG_NO_OKI        (1u << 1)  /* YM2151 only, no OKI6295 (e.g. ghouls) */
#define CPS1X_FLAG_12MHZ         (1u << 2)  /* 12 MHz M68000 (varth, dino, wof, punisher) */
#define CPS1X_FLAG_VERTICAL      (1u << 3)  /* Vertical TATE screen (1941, varth, mercs) */
#define CPS1X_FLAG_HAS_STARS     (1u << 4)  /* Raw 64KB starfield table present (strider, forgottn) */
#define CPS1X_FLAG_KABUKI        (1u << 5)  /* Z80 has separate 32KB pre-decrypted opcode ROM */
#define CPS1X_FLAG_TIER2_RLE     (1u << 6)  /* GFX1 unique blocks may be Nibble-RLE compressed */
#define CPS1X_FLAG_OKI_6061HZ    (1u << 7)  /* OKI6295 @ 6061 Hz (forgottn), else 7576 Hz */
#define CPS1X_FLAG_EEPROM        (1u << 8)  /* 93C46 128-byte EEPROM (QSound / pang3) */
#define CPS1X_FLAG_INPUT_DIAL    (1u << 9)  /* Forgotten Worlds rotary dial */
#define CPS1X_FLAG_INPUT_3BTN    (1u << 10) /* 3 action buttons */
#define CPS1X_FLAG_INPUT_4P      (1u << 11) /* 3P/4P arcade cabinet (captcomm, dino, wof, mercs) */
#define CPS1X_FLAG_KLUDGE_GHOULS (1u << 12)
#define CPS1X_FLAG_KLUDGE_3WOND  (1u << 13)
#define CPS1X_FLAG_KLUDGE_MERCS  (1u << 14)
#define CPS1X_FLAG_KLUDGE_FORGOT (1u << 15)
#define CPS1X_FLAG_RASTER        (1u << 16) /* Per-scanline scroll2 / raster effects */
#define CPS1X_FLAG_TIER2_LZ      (1u << 17) /* GFX1 unique blocks use DP-LZ128 + 1/2/3bpp codec */
#define CPS1X_FLAG_QSOUND_4BIT   (1u << 18) /* QSound sound1 uses 17B/32-sample O(1) 4-bit block-float */
#define CPS1X_FLAG_NO_PENMASK    (1u << 19) /* gfx_penmask omitted from Flash (saves ~0.83 MB) */
#define CPS1X_FLAG_CPU2_LZSS     (1u << 20) /* cpu2 (& cpu2_op) LZSS4K-compressed; unpacked to AXI SRAM at boot */

/*
 * gfx_map[block_idx] encoding (uint32_t per logical 128-byte GFX1 block):
 *   Bits [31:30]: Block transparency attribute
 *       0 = CPS1_BLK_BLANK   (all 256 pixels transparent -> skip immediately!)
 *       1 = CPS1_BLK_OPAQUE  (zero transparent pixels -> fast branchless blit!)
 *       2 = CPS1_BLK_TRANS   (mixed transparent & opaque pixels)
 *       3 = CPS1_BLK_RAW     (reserved / starfield)
 *   Bit  [29]   : 1 = Nibble-RLE compressed in gfx_pool; 0 = raw 128-byte block in gfx_pool
 *   Bits [28:0] : Byte offset into gfx_pool (max 512 MB)
 */
#define CPS1_BLK_BLANK       0u
#define CPS1_BLK_OPAQUE      1u
#define CPS1_BLK_TRANS       2u
#define CPS1_BLK_RAW         3u

#define CPS1_MAP_ATTR(v)     (((v) >> 30) & 3u)
#define CPS1_MAP_IS_RLE(v)   (((v) >> 29) & 1u)
#define CPS1_MAP_OFFSET(v)   ((v) & 0x1FFFFFFFu)
#define CPS1_MAP_MAKE(attr, rle, off) \
    ((((uint32_t)(attr) & 3u) << 30) | (((uint32_t)(rle) & 1u) << 29) | ((uint32_t)(off) & 0x1FFFFFFFu))

/*
 * Fixed 256-byte little-endian header at offset 0 of every .cps1x bundle.
 * Placed directly in 64MB OSPI XIP Flash (0x90000000+); zero runtime parsing cost.
 */
typedef struct __attribute__((packed)) {
    uint32_t magic;                /* CPS1X_MAGIC ("CPS1") */
    uint32_t version;              /* CPS1X_VERSION */
    uint32_t flags;                /* CPS1X_FLAG_* bitmask */
    uint32_t total_file_size;      /* Total .cps1x size in bytes */

    char     short_name[16];       /* e.g. "dino", "ffight", "1941" (NUL-terminated) */

    /* CPS-B board register map (all byte offsets within 0x800100..0x8001FF) */
    uint16_t cpsb_addr;
    uint16_t cpsb_value;
    uint16_t mult_factor1;
    uint16_t mult_factor2;
    uint16_t mult_result_lo;
    uint16_t mult_result_hi;
    uint16_t layer_control;
    uint16_t priority[4];
    uint16_t layer_enable_mask[5];
    uint16_t palette_control;
    uint16_t unknown_reg;

    /* GFX1 scroll banks & tile index limits (matching NJEMU driver_t) */
    uint8_t  bank_scroll1;
    uint8_t  bank_scroll2;
    uint8_t  bank_scroll3;
    uint8_t  default_dips[3];      /* Default DIP A, B, C (active-low arcade style) */
    uint16_t reserved_pad0;

    uint32_t gfx_limit;            /* Raw GFX1 byte limit (0 = unlimited) */
    uint16_t scroll1_start, scroll1_end;
    uint16_t scroll2_start, scroll2_end;
    uint16_t scroll3_start, scroll3_end;

    /* Pre-decoded, 4-byte-aligned region offsets relative to file base */
    uint32_t cpu1_offset;          /* 68K ROM (16-bit byte-swapped for little-endian Cortex-M7, trimmed) */
    uint32_t cpu1_size;
    uint32_t cpu2_offset;          /* Z80 ROM (data + extended banks; Kabuki-decrypted data in [0..32KB]) */
    uint32_t cpu2_size;
    uint32_t cpu2_op_offset;       /* 32KB Kabuki-decrypted Z80 opcode ROM if FLAG_KABUKI, else 0 */
    uint32_t cpu2_op_size;
    uint32_t user1_offset;         /* 32KB raw pre-Kabuki Z80 ROM for 68K 0xF00000 check (QSound) */
    uint32_t user1_size;
    uint32_t sound1_offset;        /* OKI6295 ADPCM or QSound 8-bit PCM samples */
    uint32_t sound1_size;
    uint32_t stars_offset;         /* 64KB raw starfield data if FLAG_HAS_STARS, else 0 */
    uint32_t stars_size;

    uint32_t gfx_num_blocks;       /* Logical count of 128-byte blocks in original GFX1 */
    uint32_t gfx_map_offset;       /* uint32_t[gfx_num_blocks] */
    uint32_t gfx_penmask_offset;   /* uint16_t[gfx_num_blocks] (bitmask of original pens 0..14 present) */
    uint32_t gfx_pool_offset;      /* Unique deduplicated (and optionally RLE) block pool */
    uint32_t gfx_pool_size;

    uint8_t  reserved[96];         /* Pad struct to exact 256 bytes */
} cps1_xip_header_t;

_Static_assert(sizeof(cps1_xip_header_t) == 256, "cps1_xip_header_t must be exactly 256 bytes");

/*
 * Fast lossless byte-oriented transparent-run RLE decompressor for 128-byte 4bpp blocks.
 *   ctrl < 0x80  : write (ctrl + 1) zero bytes (2..256 transparent pixels)
 *   ctrl >= 0x80 : copy  (ctrl - 0x7F) literal bytes from stream
 */
static inline void cps1_rle_decode_block128(const uint8_t *src, uint8_t *dst)
{
    uint32_t out = 0;
    while (out < 128u) {
        uint8_t c = *src++;
        if (c < 0x80u) {
            uint32_t run = (uint32_t)c + 1u;
            if (out + run > 128u) run = 128u - out;
            while (run--) {
                dst[out++] = 0;
            }
        } else {
            uint32_t run = (uint32_t)(c - 0x7Fu);
            if (out + run > 128u) run = 128u - out;
            while (run--) {
                dst[out++] = *src++;
            }
        }
    }
}

/*
 * Ultra-fast lossless DP-LZ128 v2 + 1/2/3bpp tile decompressor (single 128-byte block):
 *   Tokens inside LZ stream (0x00..0xF7):
 *     0x00..0x3F: zero run of (tok + 1) bytes [1..64]
 *     0x40..0x7F: literal run of (tok - 0x3F) bytes [1..64]
 *     0x80..0x97: dist=1  repeat of (tok - 0x7E) bytes [2..25]
 *     0x98..0xAF: dist=8  (1 row)  copy of (tok - 0x96) bytes [2..25]
 *     0xB0..0xBF: dist=16 (2 rows) copy of (tok - 0xAE) bytes [2..17]
 *     0xC0..0xC7: dist=2  copy of (tok - 0xBE) bytes [2..9]
 *     0xC8..0xCF: dist=4  copy of (tok - 0xC6) bytes [2..9]
 *     0xD0..0xF7: general match len=(tok - 0xCD) [3..42], next byte = dist [1..127]
 *   Optional first-byte mode escapes (0xF8..0xFD):
 *     0xF8/0xF9: 1bpp (raw 32B / LZ32) + 1B palette (2 nibbles)
 *     0xFA/0xFB: 2bpp (raw 64B / LZ64) + 2B palette (4 nibbles)
 *     0xFC/0xFD: 3bpp (raw 96B / LZ96) + 4B palette (8 nibbles)
 */
static inline void cps1_lz_decode_n(const uint8_t *src, uint8_t *dst, uint32_t target_len)
{
    uint32_t out = 0;
    while (out < target_len) {
        uint8_t tok = *src++;
        if (tok < 0x40u) {
            uint32_t n = (uint32_t)tok + 1u;
            if (out + n > target_len) n = target_len - out;
            while (n--) dst[out++] = 0u;
        } else if (tok < 0x80u) {
            uint32_t n = (uint32_t)(tok - 0x3fu);
            if (out + n > target_len) n = target_len - out;
            while (n--) dst[out++] = *src++;
        } else {
            uint32_t n, d;
            if (tok < 0x98u)      { n = (uint32_t)(tok - 0x7eu); d = 1u; }
            else if (tok < 0xb0u) { n = (uint32_t)(tok - 0x96u); d = 8u; }
            else if (tok < 0xc0u) { n = (uint32_t)(tok - 0xaeu); d = 16u; }
            else if (tok < 0xc8u) { n = (uint32_t)(tok - 0xbeu); d = 2u; }
            else if (tok < 0xd0u) { n = (uint32_t)(tok - 0xc6u); d = 4u; }
            else                  { n = (uint32_t)(tok - 0xcdu); d = *src++; }
            if (out + n > target_len) n = target_len - out;
            if (d == 0u || d > out) {
                while (n--) dst[out++] = 0u;
            } else {
                while (n--) {
                    dst[out] = dst[out - d];
                    out++;
                }
            }
        }
    }
}

static inline void cps1_lz_decode_block128(const uint8_t *src, uint8_t *dst)
{
    uint8_t hdr = src[0];
    if (hdr < 0xf8u) {
        cps1_lz_decode_n(src, dst, 128u);
        return;
    }
    src++;
    uint8_t tmp[96];
    if (hdr <= 0xf9u) {
        uint8_t p0 = src[0] & 0x0fu;
        uint8_t p1 = src[0] >> 4;
        src++;
        const uint8_t *bm = src;
        if (hdr == 0xf9u) { cps1_lz_decode_n(src, tmp, 32u); bm = tmp; }
        for (uint32_t k = 0; k < 128u; k++) {
            uint8_t pair = (bm[k >> 2] >> ((k & 3u) << 1)) & 3u;
            dst[k] = (uint8_t)(((pair & 1u) ? p1 : p0) | (((pair & 2u) ? p1 : p0) << 4));
        }
    } else if (hdr <= 0xfbu) {
        uint8_t pal[4] = {
            (uint8_t)(src[0] & 0x0fu), (uint8_t)(src[0] >> 4),
            (uint8_t)(src[1] & 0x0fu), (uint8_t)(src[1] >> 4)
        };
        src += 2;
        const uint8_t *bm = src;
        if (hdr == 0xfbu) { cps1_lz_decode_n(src, tmp, 64u); bm = tmp; }
        for (uint32_t k = 0; k < 128u; k++) {
            uint8_t nib = (bm[k >> 1] >> ((k & 1u) << 2)) & 0x0fu;
            dst[k] = (uint8_t)(pal[nib & 3u] | (pal[nib >> 2] << 4));
        }
    } else {
        uint8_t pal[8] = {
            (uint8_t)(src[0] & 0x0fu), (uint8_t)(src[0] >> 4),
            (uint8_t)(src[1] & 0x0fu), (uint8_t)(src[1] >> 4),
            (uint8_t)(src[2] & 0x0fu), (uint8_t)(src[2] >> 4),
            (uint8_t)(src[3] & 0x0fu), (uint8_t)(src[3] >> 4)
        };
        src += 4;
        const uint8_t *bm = src;
        if (hdr == 0xfdu) { cps1_lz_decode_n(src, tmp, 96u); bm = tmp; }
        for (uint32_t g = 0; g < 32u; g++) {
            const uint8_t *bp = bm + g * 3u;
            uint32_t bits = (uint32_t)bp[0] | ((uint32_t)bp[1] << 8) | ((uint32_t)bp[2] << 16);
            uint8_t *dp = dst + (g << 2);
            dp[0] = (uint8_t)(pal[bits & 7u] | (pal[(bits >> 3) & 7u] << 4)); bits >>= 6;
            dp[1] = (uint8_t)(pal[bits & 7u] | (pal[(bits >> 3) & 7u] << 4)); bits >>= 6;
            dp[2] = (uint8_t)(pal[bits & 7u] | (pal[(bits >> 3) & 7u] << 4)); bits >>= 6;
            dp[3] = (uint8_t)(pal[bits & 7u] | (pal[(bits >> 3) & 7u] << 4));
        }
    }
}

/*
 * Fast 4KB-window LZSS decompressor (used for cpu2/cpu2_op boot unpack & SaveState v3):
 *   0x00..0x3F: literal run of (tok + 1) bytes [1..64]
 *   0x40..0x7F: 1-byte repeat of (tok - 0x40 + 3) bytes [3..66], next byte = val
 *   0x80..0xFF: back-ref match:
 *       len_code = (tok >> 4) & 7; dist = ((tok & 0x0F) << 8) | *src++;
 *       len = (len_code < 7) ? (len_code + 3) : (*src++ + 10);
 */
static inline void cps1_lzss4k_decode(const uint8_t *src, uint8_t *dst, uint32_t target_len)
{
    uint32_t out = 0;
    while (out < target_len) {
        uint8_t tok = *src++;
        if (tok < 0x40u) {
            uint32_t n = (uint32_t)tok + 1u;
            if (out + n > target_len) n = target_len - out;
            while (n--) dst[out++] = *src++;
        } else if (tok < 0x80u) {
            uint32_t n = (uint32_t)(tok - 0x40u) + 3u;
            uint8_t  v = *src++;
            if (out + n > target_len) n = target_len - out;
            while (n--) dst[out++] = v;
        } else {
            uint32_t lcode = (uint32_t)(tok >> 4) & 7u;
            uint32_t d     = (((uint32_t)tok & 0x0fu) << 8) | (uint32_t)(*src++);
            uint32_t n     = (lcode < 7u) ? (lcode + 3u) : ((uint32_t)(*src++) + 10u);
            if (out + n > target_len) n = target_len - out;
            if (d == 0u || d > out) {
                while (n--) dst[out++] = 0u;
            } else {
                while (n--) {
                    dst[out] = dst[out - d];
                    out++;
                }
            }
        }
    }
}

#ifdef __cplusplus
}
#endif
