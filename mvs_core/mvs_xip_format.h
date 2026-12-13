#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Shared Neo Geo MVS BIOS XIP Bundle ("MVSB", stored ONCE in ExtFlash ~0.29 MB)
 * ========================================================================== */

#define MVSB_MAGIC   0x4253564Du  /* "MVSB" little-endian */
#define MVSB_VERSION 1u

typedef struct __attribute__((packed)) {
    uint32_t magic;            /* MVSB_MAGIC */
    uint32_t version;          /* MVSB_VERSION */
    uint32_t total_size;       /* Total mvs_bios.bin size in bytes */

    uint32_t bios68k_offset;   /* 128 KB 68K BIOS (uni-bios_3_2.rom, 16-bit byte-swapped) */
    uint32_t bios68k_size;
    uint32_t lo_offset;        /* 64 KB 000-lo.lo vertical zoom LUT (1st half) */
    uint32_t lo_size;
    uint32_t sm1_offset;       /* 64 KB sm1.sm1 Z80 BIOS (1st half) */
    uint32_t sm1_size;

    uint32_t sfix_num_tiles;   /* 4096 (8x8 fix tiles) */
    uint32_t sfix_map_offset;  /* uint32_t[sfix_num_tiles] */
    uint32_t sfix_pool_offset; /* Deduplicated 32-byte linear 4bpp 8x8 tiles */
    uint32_t sfix_pool_size;

    uint8_t  reserved[12];     /* Pad to exact 64 bytes */
} mvs_bios_header_t;

_Static_assert(sizeof(mvs_bios_header_t) == 64, "mvs_bios_header_t must be 64 bytes");

/* ============================================================================
 * Per-Game Neo Geo MVS XIP Bundle ("MVSX", 256-byte header, zero runtime parse)
 * ========================================================================== */

#define MVSX_MAGIC   0x5853564Du  /* "MVSX" little-endian */
#define MVSX_VERSION 1u

/* Capability & default mapping flags */
#define MVSX_FLAG_TIER2_LZ       (1u << 0) /* C-ROM blocks use DP-LZ128 + 1/2/3bpp codec */
#define MVSX_FLAG_RASTER_IRQ2    (1u << 1) /* Game uses LSPC2 IRQ2 mid-frame raster splits */
#define MVSX_FLAG_VROM_SPLIT_B   (1u << 2) /* Separate ADPCM-B V-ROM (else shared with ADPCM-A) */
#define MVSX_FLAG_M1_LZSS        (1u << 3) /* M1 Z80 ROM LZSS4K-compressed (unpacked at boot) */

/* Default button layout presets for Game & Watch Zelda (B, A, SELECT, START) */
#define MVS_CTRL_3BTN_ACTION     0u        /* mslug: B=A(Shoot), A=B(Jump), SEL=C(Grenade), STA=1P */
#define MVS_CTRL_4BTN_ACTION     1u        /* sengoku2: B=A(Slash), A=C(Jump), SEL=B(Heavy), STA=D(Morph) */
#define MVS_CTRL_4BTN_FIGHTER    2u        /* B=A, A=B, SEL=C, STA=D */

/*
 * Tile map entry encoding (used by BOTH 128-byte C-ROM sprites & 32-byte S-ROM/SFIX tiles):
 *   Bits [31:30]: Tile transparency attribute (pen 0 == transparent on Neo Geo!)
 *       0 = MVS_TILE_BLANK   (all pixels == 0 -> skip immediately!)
 *       1 = MVS_TILE_OPAQUE  (zero transparent pixels -> fast branchless blit!)
 *       2 = MVS_TILE_TRANS   (mixed transparent & opaque pixels)
 *   Bit  [29]   : 1 = DP-LZ128/1-3bpp compressed in pool; 0 = raw linear 4bpp in pool
 *   Bits [28:0] : Byte offset into pool (max 512 MB)
 */
#define MVS_TILE_BLANK       0u
#define MVS_TILE_OPAQUE      1u
#define MVS_TILE_TRANS       2u

#define MVS_MAP_ATTR(v)      (((v) >> 30) & 3u)
#define MVS_MAP_IS_COMP(v)   (((v) >> 29) & 1u)
#define MVS_MAP_OFFSET(v)    ((v) & 0x1FFFFFFFu)
#define MVS_MAP_MAKE(attr, comp, off) \
    ((((uint32_t)(attr) & 3u) << 30) | (((uint32_t)(comp) & 1u) << 29) | ((uint32_t)(off) & 0x1FFFFFFFu))

typedef struct __attribute__((packed)) {
    uint32_t magic;                /* MVSX_MAGIC ("MVSX") */
    uint32_t version;              /* MVSX_VERSION */
    uint32_t flags;                /* MVSX_FLAG_* */
    uint32_t total_file_size;      /* Total .mvsx size in bytes */

    char     short_name[16];       /* e.g. "mslug", "sengoku2" */

    /* 68K P-ROM (SWAPP applied offline, 16-bit byte-swapped for LE Cortex-M7, trailing trimmed) */
    uint32_t prom_offset;
    uint32_t prom_size;            /* Stored trimmed size (4-byte aligned) */
    uint32_t prom_logical_size;    /* Logical ROM size before trailing trim */

    /* Z80 M1 ROM (128 KB typical; optional LZSS4K unpack to AXI SRAM at boot) */
    uint32_t m1_offset;
    uint32_t m1_size;              /* Uncompressed logical size */
    uint32_t m1_stored_size;       /* Stored size in .mvsx */

    /* YM2610 ADPCM V-ROM (trailing trimmed) */
    uint32_t vrom_offset;
    uint32_t vrom_size;            /* Stored trimmed size */
    uint32_t vrom_logical_size;    /* Logical size before trailing trim */
    uint32_t vromb_offset;         /* Separate ADPCM-B V-ROM offset (0 if shared) */
    uint32_t vromb_size;

    /* Cartridge Fix Layer S-ROM (8x8 linear 4bpp, 32 B/tile, deduplicated, 4-byte aligned) */
    uint32_t srom_num_tiles;
    uint32_t srom_map_offset;      /* uint32_t[srom_num_tiles] */
    uint32_t srom_pool_offset;
    uint32_t srom_pool_size;

    /* Sprite C-ROM (SWAPC applied offline, 16x16 linear 4bpp, 128 B/tile, dedup + Tier-2 DP-LZ128) */
    uint32_t crom_num_tiles;
    uint32_t crom_map_offset;      /* uint32_t[crom_num_tiles] */
    uint32_t crom_pool_offset;
    uint32_t crom_pool_size;

    uint8_t  prom_pad_byte;        /* Byte trimmed from P-ROM tail (0x00 or 0xFF) */
    uint8_t  vrom_pad_byte;        /* Byte trimmed from V-ROM tail (0x00 or 0xFF) */
    uint8_t  default_ctrl_preset;  /* MVS_CTRL_* */
    uint8_t  reserved0;

    uint8_t  reserved[144];        /* Pad to exact 256 bytes */
} mvs_xip_header_t;

_Static_assert(sizeof(mvs_xip_header_t) == 256, "mvs_xip_header_t must be 256 bytes");

/* ============================================================================
 * Lossless Tier-2 DP-LZ128 + 1/2/3bpp Tile Decompressor & LZSS4K Unpacker
 * (Bit-exact match with CPS1 Tier-2 codec for shared maintenance & proven speed)
 * ========================================================================== */

static inline void mvs_lz_decode_n(const uint8_t *src, uint8_t *dst, uint32_t target_len)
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

static inline void mvs_lz_decode_block128(const uint8_t *src, uint8_t *dst)
{
    uint8_t hdr = src[0];
    if (hdr < 0xf8u) {
        mvs_lz_decode_n(src, dst, 128u);
        return;
    }
    src++;
    uint8_t tmp[96];
    if (hdr <= 0xf9u) {
        uint8_t p0 = src[0] & 0x0fu;
        uint8_t p1 = src[0] >> 4;
        src++;
        const uint8_t *bm = src;
        if (hdr == 0xf9u) { mvs_lz_decode_n(src, tmp, 32u); bm = tmp; }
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
        if (hdr == 0xfbu) { mvs_lz_decode_n(src, tmp, 64u); bm = tmp; }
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
        if (hdr == 0xfdu) { mvs_lz_decode_n(src, tmp, 96u); bm = tmp; }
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

static inline void mvs_lzss4k_decode(const uint8_t *src, uint8_t *dst, uint32_t target_len)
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
