#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * .snesx — 8 KB LZ4-HC Paged XIP Bundle Format for STM32H7B0 Game & Watch
 *
 * Layout:
 *   [0 .. 47]                 snesx_header_t (48 bytes)
 *   [48 .. 48+4*block_count)  uint32_t block_entries[block_count]
 *   [aligned to 4 bytes ...]  Block payloads (each aligned to 4 bytes):
 *     - If (entry & SNESX_BLK_FLAG_RAW):
 *         8192 bytes raw ROM data -> Map[] points directly into OSPI XIP Flash!
 *     - Else (LZ4 compressed):
 *         uint16_t comp_len (little-endian), followed by comp_len bytes of
 *         standard raw LZ4 block payload decompressing to exactly 8192 bytes.
 */

#define SNESX_MAGIC          0x58534E53u /* "SNSX" */
#define SNESX_VERSION        1u
#define SNESX_BLOCK_SIZE     8192u
#define SNESX_BLOCK_SHIFT    13u

#define SNESX_BLK_FLAG_RAW   0x40000000u
#define SNESX_BLK_OFF_MASK   0x3FFFFFFFu

#define SNES_MAP_LOROM       0u
#define SNES_MAP_HIROM       1u
#define SNES_MAP_EXHIROM     2u

#define SNESX_FLAG_FASTROM   (1u << 0)
#define SNESX_FLAG_PAL       (1u << 1)
#define SNESX_FLAG_HAS_SRAM  (1u << 2)

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t  map_type;
    uint8_t  flags;
    uint32_t rom_size;
    uint32_t sram_size;
    uint32_t block_count;
    uint32_t crc32;
    char     title[24];
} snesx_header_t;

/* Pure-C standard raw LZ4 block decoder (bounds-safe, zero heap).
 * Returns decompressed byte count on success, or -1 on error. */
static inline int snesx_lz4_decode(const uint8_t *src, uint32_t src_len,
                                   uint8_t *dst, uint32_t dst_cap)
{
    const uint8_t *ip = src;
    const uint8_t *iend = src + src_len;
    uint8_t *op = dst;
    uint8_t *oend = dst + dst_cap;

    while (ip < iend) {
        uint32_t token = *ip++;
        uint32_t lit_len = token >> 4;
        if (lit_len == 15u) {
            uint8_t s;
            do {
                if (ip >= iend) return -1;
                s = *ip++;
                lit_len += s;
            } while (s == 255u);
        }
        if ((uint32_t)(iend - ip) < lit_len || (uint32_t)(oend - op) < lit_len) {
            return -1;
        }
        for (uint32_t i = 0; i < lit_len; i++) {
            op[i] = ip[i];
        }
        ip += lit_len;
        op += lit_len;

        if (ip >= iend) {
            break;
        }

        if ((uint32_t)(iend - ip) < 2u) return -1;
        uint32_t offset = (uint32_t)ip[0] | ((uint32_t)ip[1] << 8);
        ip += 2;
        if (offset == 0u || offset > (uint32_t)(op - dst)) return -1;

        uint32_t match_len = (token & 0x0Fu) + 4u;
        if ((token & 0x0Fu) == 15u) {
            uint8_t s;
            do {
                if (ip >= iend) return -1;
                s = *ip++;
                match_len += s;
            } while (s == 255u);
        }
        if ((uint32_t)(oend - op) < match_len) return -1;

        const uint8_t *match = op - offset;
        for (uint32_t i = 0; i < match_len; i++) {
            op[i] = match[i];
        }
        op += match_len;
    }

    return (int)(op - dst);
}

#ifdef __cplusplus
}
#endif
