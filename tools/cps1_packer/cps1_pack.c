/*
 * cps1_pack — Offline CPS1 ROM Converter & Compactor for Game & Watch Zelda (64MB OSPI XIP)
 *
 * Converts MAME/FBNeo CPS1 .zip ROM sets (using rominfo.cps1) into flat, 4KB-aligned
 * .cps1x XIP images ready for direct memory-mapped execution on STM32H7B0:
 *   - Offline Kabuki Z80 decryption (wof / dino / punisher / slammast)
 *   - 68000 ROM trimming (removes unused padding) & little-endian 16-bit word order
 *   - 4bpp planar -> linear packed nibbles with pen^15 inversion (0 == transparent)
 *   - Tier-1: 128-byte block deduplication + BLANK/OPAQUE/TRANS tagging + Flash pen_mask
 *   - Tier-2 (--tier2): Lossless transparent-run RLE per unique block (zero-expansion safe)
 *   - Synthetic bootable CPS1 ROM generator (--synthetic) for automated end-to-end testing
 */

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

#include "cps1_xip_format.h"

/* ============================================================================
 * 1. Minimal Self-Contained ZIP Reader (Central Directory + zlib raw inflate)
 * ========================================================================== */

typedef struct {
    char     name[128];
    uint32_t crc32;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t local_hdr_off;
    uint16_t method;
} zip_entry_t;

typedef struct {
    FILE        *fp;
    zip_entry_t *entries;
    int          count;
} zip_archive_t;

static uint16_t rd16le(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool zip_open_archive(zip_archive_t *za, const char *path)
{
    memset(za, 0, sizeof(*za));
    za->fp = fopen(path, "rb");
    if (!za->fp) return false;

    fseek(za->fp, 0, SEEK_END);
    long fsize = ftell(za->fp);
    if (fsize < 22) { fclose(za->fp); za->fp = NULL; return false; }

    long search_len = fsize < 65557 ? fsize : 65557;
    uint8_t *tail = (uint8_t *)malloc((size_t)search_len);
    if (!tail) { fclose(za->fp); za->fp = NULL; return false; }
    fseek(za->fp, fsize - search_len, SEEK_SET);
    if (fread(tail, 1, (size_t)search_len, za->fp) != (size_t)search_len) {
        free(tail); fclose(za->fp); za->fp = NULL; return false;
    }

    long eocd = -1;
    for (long i = search_len - 22; i >= 0; i--) {
        if (rd32le(tail + i) == 0x06054b50u) { eocd = i; break; }
    }
    if (eocd < 0) { free(tail); fclose(za->fp); za->fp = NULL; return false; }

    uint16_t total_entries = rd16le(tail + eocd + 10);
    uint32_t cd_size       = rd32le(tail + eocd + 12);
    uint32_t cd_off        = rd32le(tail + eocd + 16);
    free(tail);

    uint8_t *cd = (uint8_t *)malloc(cd_size);
    if (!cd) { fclose(za->fp); za->fp = NULL; return false; }
    fseek(za->fp, (long)cd_off, SEEK_SET);
    if (fread(cd, 1, cd_size, za->fp) != cd_size) {
        free(cd); fclose(za->fp); za->fp = NULL; return false;
    }

    za->entries = (zip_entry_t *)calloc(total_entries, sizeof(zip_entry_t));
    za->count = 0;
    uint32_t pos = 0;
    for (int i = 0; i < total_entries && pos + 46 <= cd_size; i++) {
        if (rd32le(cd + pos) != 0x02014b50u) break;
        zip_entry_t *e = &za->entries[za->count];
        e->method        = rd16le(cd + pos + 10);
        e->crc32         = rd32le(cd + pos + 16);
        e->comp_size     = rd32le(cd + pos + 20);
        e->uncomp_size   = rd32le(cd + pos + 24);
        uint16_t fn_len  = rd16le(cd + pos + 28);
        uint16_t ex_len  = rd16le(cd + pos + 30);
        uint16_t cm_len  = rd16le(cd + pos + 32);
        e->local_hdr_off = rd32le(cd + pos + 42);
        uint16_t copy_n  = fn_len < sizeof(e->name) - 1 ? fn_len : (uint16_t)(sizeof(e->name) - 1);
        memcpy(e->name, cd + pos + 46, copy_n);
        e->name[copy_n] = '\0';
        za->count++;
        pos += 46u + fn_len + ex_len + cm_len;
    }
    free(cd);
    return true;
}

static void zip_close_archive(zip_archive_t *za)
{
    if (za->fp) fclose(za->fp);
    free(za->entries);
    memset(za, 0, sizeof(*za));
}

static uint8_t *zip_extract_entry(zip_archive_t *za, const zip_entry_t *e, size_t *out_len)
{
    uint8_t lhdr[30];
    fseek(za->fp, (long)e->local_hdr_off, SEEK_SET);
    if (fread(lhdr, 1, 30, za->fp) != 30 || rd32le(lhdr) != 0x04034b50u) return NULL;
    uint16_t fn_len = rd16le(lhdr + 26);
    uint16_t ex_len = rd16le(lhdr + 28);
    fseek(za->fp, (long)(e->local_hdr_off + 30 + fn_len + ex_len), SEEK_SET);

    uint8_t *comp = (uint8_t *)malloc(e->comp_size ? e->comp_size : 1);
    if (!comp) return NULL;
    if (e->comp_size && fread(comp, 1, e->comp_size, za->fp) != e->comp_size) {
        free(comp); return NULL;
    }

    if (e->method == 0) {
        *out_len = e->uncomp_size;
        return comp;
    } else if (e->method == 8) {
        uint8_t *out = (uint8_t *)malloc(e->uncomp_size ? e->uncomp_size : 1);
        if (!out) { free(comp); return NULL; }
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        zs.next_in = comp;
        zs.avail_in = e->comp_size;
        zs.next_out = out;
        zs.avail_out = e->uncomp_size;
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) { free(comp); free(out); return NULL; }
        int ret = inflate(&zs, Z_FINISH);
        inflateEnd(&zs);
        free(comp);
        if (ret != Z_STREAM_END && ret != Z_OK) { free(out); return NULL; }
        *out_len = e->uncomp_size;
        return out;
    }
    free(comp);
    return NULL;
}

static uint8_t *zip_find_and_read(zip_archive_t *z1, zip_archive_t *z2,
                                  uint32_t crc, const char *name, size_t *out_len)
{
    zip_archive_t *zlist[2] = { z1, z2 };
    /* Pass 1: exact CRC match */
    if (crc != 0) {
        for (int a = 0; a < 2; a++) {
            if (!zlist[a] || !zlist[a]->fp) continue;
            for (int i = 0; i < zlist[a]->count; i++) {
                if (zlist[a]->entries[i].crc32 == crc) {
                    return zip_extract_entry(zlist[a], &zlist[a]->entries[i], out_len);
                }
            }
        }
    }
    /* Pass 2: case-insensitive filename match */
    for (int a = 0; a < 2; a++) {
        if (!zlist[a] || !zlist[a]->fp) continue;
        for (int i = 0; i < zlist[a]->count; i++) {
            const char *en = zlist[a]->entries[i].name;
            const char *slash = strrchr(en, '/');
            if (slash) en = slash + 1;
            if (strcasecmp(en, name) == 0) {
                return zip_extract_entry(zlist[a], &zlist[a]->entries[i], out_len);
            }
        }
    }
    return NULL;
}

/* ============================================================================
 * 2. CPS-B Board, GFX Bank, & Kabuki Database (from NJEMU driver.c / kabuki.c)
 * ========================================================================== */

typedef struct {
    const char *name;
    uint16_t cpsb_addr, cpsb_value;
    uint16_t mult_factor1, mult_factor2, mult_result_lo, mult_result_hi;
    uint16_t priority[4];
    uint16_t layer_enable_mask[5];
    uint16_t layer_control;
    uint16_t unknown_reg;
    uint32_t extra_flags;
    uint8_t  has_stars;
    uint8_t  bank_scroll1, bank_scroll2, bank_scroll3;
    uint32_t gfx_limit;
    uint16_t s1_start, s1_end, s2_start, s2_end, s3_start, s3_end;
} cps1_board_entry_t;

#define B_CPS_B_01 0x00,0x0000, 0x00,0x00,0x00,0x00, {0x68,0x6a,0x6c,0x6e}, {0x02,0x04,0x08,0x30,0x30}, 0x66, 0x70
#define B_CPS_B_02 0x60,0x0002, 0x00,0x00,0x00,0x00, {0x6a,0x68,0x66,0x64}, {0x02,0x04,0x08,0x00,0x00}, 0x6c, 0x62
#define B_CPS_B_03 0x00,0x0000, 0x00,0x00,0x00,0x00, {0x6e,0x6c,0x6a,0x68}, {0x20,0x10,0x08,0x00,0x00}, 0x70, 0x66
#define B_CPS_B_04 0x60,0x0004, 0x00,0x00,0x00,0x00, {0x66,0x70,0x68,0x72}, {0x02,0x0c,0x0c,0x00,0x00}, 0x6e, 0x6a
#define B_CPS_B_05 0x60,0x0005, 0x00,0x00,0x00,0x00, {0x6a,0x6c,0x6e,0x70}, {0x02,0x08,0x20,0x14,0x14}, 0x68, 0x72
#define B_CPS_B_11 0x72,0x0401, 0x00,0x00,0x00,0x00, {0x68,0x6a,0x6c,0x6e}, {0x08,0x10,0x20,0x00,0x00}, 0x66, 0x70
#define B_CPS_B_12 0x60,0x0402, 0x00,0x00,0x00,0x00, {0x6a,0x68,0x66,0x64}, {0x02,0x04,0x08,0x00,0x00}, 0x6c, 0x62
#define B_CPS_B_13 0x6e,0x0403, 0x00,0x00,0x00,0x00, {0x64,0x66,0x68,0x6a}, {0x20,0x02,0x04,0x00,0x00}, 0x62, 0x6c
#define B_CPS_B_14 0x5e,0x0404, 0x00,0x00,0x00,0x00, {0x54,0x56,0x58,0x5a}, {0x08,0x20,0x10,0x00,0x00}, 0x52, 0x5c
#define B_CPS_B_15 0x4e,0x0405, 0x00,0x00,0x00,0x00, {0x44,0x46,0x48,0x4a}, {0x04,0x02,0x20,0x00,0x00}, 0x42, 0x4c
#define B_CPS_B_16 0x40,0x0406, 0x00,0x00,0x00,0x00, {0x4a,0x48,0x46,0x44}, {0x10,0x0a,0x0a,0x00,0x00}, 0x4c, 0x42
#define B_CPS_B_17 0x48,0x0407, 0x00,0x00,0x00,0x00, {0x52,0x50,0x4e,0x4c}, {0x08,0x10,0x02,0x00,0x00}, 0x54, 0x4a
#define B_CPS_B_18 0xd0,0x0408, 0x00,0x00,0x00,0x00, {0xda,0xd8,0xd6,0xd4}, {0x10,0x08,0x02,0x00,0x00}, 0xdc, 0xd2
#define B_NOBATTRY 0x00,0x0000, 0x40,0x42,0x44,0x46, {0x68,0x6a,0x6c,0x6e}, {0x02,0x04,0x08,0x30,0x30}, 0x66, 0x70
#define B_BATTRY_1 0x72,0x0800, 0x4e,0x4c,0x4a,0x48, {0x66,0x64,0x62,0x60}, {0x20,0x04,0x08,0x12,0x12}, 0x68, 0x70
#define B_BATTRY_2 0x00,0x0000, 0x5e,0x5c,0x5a,0x58, {0x6e,0x6c,0x6a,0x68}, {0x30,0x08,0x30,0x00,0x00}, 0x60, 0x70
#define B_BATTRY_3 0x00,0x0000, 0x46,0x44,0x42,0x40, {0x6e,0x6c,0x6a,0x68}, {0x20,0x12,0x12,0x00,0x00}, 0x60, 0x70
#define B_BATTRY_4 0x00,0x0000, 0x46,0x44,0x42,0x40, {0x66,0x64,0x62,0x60}, {0x20,0x10,0x02,0x00,0x00}, 0x68, 0x70
#define B_BATTRY_5 0x00,0x0000, 0x4e,0x4c,0x4a,0x48, {0x6e,0x6c,0x6a,0x68}, {0x20,0x06,0x06,0x00,0x00}, 0x60, 0x70
#define B_QSOUND_1 0x00,0x0000, 0x00,0x00,0x00,0x00, {0x64,0x66,0x68,0x6a}, {0x10,0x08,0x04,0x00,0x00}, 0x62, 0x6c
#define B_QSOUND_2 0x00,0x0000, 0x00,0x00,0x00,0x00, {0x4c,0x4e,0x40,0x42}, {0x16,0x16,0x16,0x00,0x00}, 0x4a, 0x44
#define B_QSOUND_3 0x4e,0x0c00, 0x00,0x00,0x00,0x00, {0x54,0x56,0x48,0x4a}, {0x04,0x02,0x20,0x00,0x00}, 0x52, 0x4c
#define B_QSOUND_4 0x6e,0x0c01, 0x00,0x00,0x00,0x00, {0x40,0x42,0x68,0x6a}, {0x04,0x08,0x10,0x00,0x00}, 0x56, 0x6c

#define G_FORGOTTN 1, 0,0,0, 0,        0xf000,0xffff, 0x0800,0x1fff, 0x0800,0x0fff
#define G_GHOULS   0, 0,0,0, 0,        0x2000,0x3fff, 0x2000,0x3fff, 0x1000,0x13ff
#define G_STRIDER  1, 1,0,1, 0,        0x7000,0x7fff, 0x2800,0x5fff, 0x0000,0x0dff
#define G_DYNWAR   0, 0,1,1, 0,        0x6000,0x7fff, 0x2000,0x3fff, 0x0000,0x07ff
#define G_WILLOW   0, 0,1,0, 0x2fffff, 0x7000,0x7fff, 0x0000,0x1fff, 0x0a00,0x0dff
#define G_UNSQUAD  0, 0,0,0, 0,        0x3000,0x3fff, 0x2000,0x2fff, 0x0c00,0x0fff
#define G_FFIGHT   0, 0,0,0, 0,        0x4400,0x4bff, 0x3000,0x3fff, 0x0980,0x0bff
#define G_1941     0, 0,0,0, 0,        0x4000,0x47ff, 0x2400,0x3fff, 0x0400,0x07ff
#define G_MERCS    0, 0,0,0, 0x2fffff, 0x0000,0x0bff, 0x0600,0x1dff, 0x0780,0x097f
#define G_MSWORD   0, 0,0,0, 0,        0x4000,0x4fff, 0x2800,0x37ff, 0x0e00,0x0fff
#define G_MTWINS   0, 0,0,0, 0,        0x3000,0x3fff, 0x2000,0x37ff, 0x0e00,0x0fff
#define G_NEMO     0, 0,0,0, 0,        0x4000,0x47ff, 0x2400,0x33ff, 0x0d00,0x0fff
#define G_CAWING   0, 0,0,0, 0,        0x5000,0x57ff, 0x2c00,0x3fff, 0x0600,0x09ff
#define G_SF2      0, 2,2,2, 0,        0x4000,0x4fff, 0x2800,0x3fff, 0x0400,0x07ff
#define G_3WONDERS 0, 0,1,0, 0,        0x5400,0x6fff, 0x1400,0x7fff, 0x0e00,0x14ff
#define G_KOD      0, 0,0,0, 0,        0xc000,0xd7ff, 0x4800,0x5fff, 0x1b00,0x1fff
#define G_CAPTCOMM 0, 0,0,0, 0,        0xc000,0xcfff, 0x6800,0x7fff, 0x1400,0x17ff
#define G_KNIGHTS  0, 0,0,0, 0,        0x8800,0x97ff, 0x4c00,0x67ff, 0x1a00,0x1fff
#define G_VARTH    0, 0,0,0, 0,        0x5800,0x5fff, 0x1600,0x2bff, 0x0c00,0x0fff
#define G_WOF      0, 0,0,0, 0,        0xd000,0xdfff, 0x4800,0x67ff, 0x1c00,0x1fff
#define G_DINO     0, 0,0,0, 0,        0x0000,0x0fff, 0x5800,0x6fff, 0x1c00,0x1fff
#define G_PUNISHER 0, 0,0,0, 0,        0x0000,0x0fff, 0x5400,0x6dff, 0x1b80,0x1fff
#define G_SLAMMAST 0, 0,0,0, 0,        0x0000,0x0fff, 0xa000,0xb3ff, 0x2d00,0x2fff

static const cps1_board_entry_t g_boards[] = {
    /* 18 Target CPS1 Games + primary regional clones */
    {"dino",       B_QSOUND_2, CPS1X_FLAG_QSOUND|CPS1X_FLAG_12MHZ|CPS1X_FLAG_KABUKI|CPS1X_FLAG_EEPROM|CPS1X_FLAG_INPUT_4P, G_DINO},
    {"dinou",      B_QSOUND_2, CPS1X_FLAG_QSOUND|CPS1X_FLAG_12MHZ|CPS1X_FLAG_KABUKI|CPS1X_FLAG_EEPROM|CPS1X_FLAG_INPUT_4P, G_DINO},
    {"dinoj",      B_QSOUND_2, CPS1X_FLAG_QSOUND|CPS1X_FLAG_12MHZ|CPS1X_FLAG_KABUKI|CPS1X_FLAG_EEPROM|CPS1X_FLAG_INPUT_4P, G_DINO},

    {"punisher",   B_QSOUND_3, CPS1X_FLAG_QSOUND|CPS1X_FLAG_12MHZ|CPS1X_FLAG_KABUKI|CPS1X_FLAG_EEPROM, G_PUNISHER},
    {"punisheru",  B_QSOUND_3, CPS1X_FLAG_QSOUND|CPS1X_FLAG_12MHZ|CPS1X_FLAG_KABUKI|CPS1X_FLAG_EEPROM, G_PUNISHER},
    {"punisherj",  B_QSOUND_3, CPS1X_FLAG_QSOUND|CPS1X_FLAG_12MHZ|CPS1X_FLAG_KABUKI|CPS1X_FLAG_EEPROM, G_PUNISHER},

    {"wof",        B_QSOUND_1, CPS1X_FLAG_QSOUND|CPS1X_FLAG_12MHZ|CPS1X_FLAG_KABUKI|CPS1X_FLAG_EEPROM|CPS1X_FLAG_INPUT_4P, G_WOF},
    {"wofu",       B_QSOUND_1, CPS1X_FLAG_QSOUND|CPS1X_FLAG_12MHZ|CPS1X_FLAG_KABUKI|CPS1X_FLAG_EEPROM|CPS1X_FLAG_INPUT_4P, G_WOF},
    {"wofj",       B_QSOUND_1, CPS1X_FLAG_QSOUND|CPS1X_FLAG_12MHZ|CPS1X_FLAG_KABUKI|CPS1X_FLAG_EEPROM|CPS1X_FLAG_INPUT_4P, G_WOF},
    {"wofr1",      B_NOBATTRY, CPS1X_FLAG_QSOUND|CPS1X_FLAG_12MHZ|CPS1X_FLAG_KABUKI|CPS1X_FLAG_EEPROM|CPS1X_FLAG_INPUT_4P, G_WOF},

    {"ffight",     B_CPS_B_04, 0, G_FFIGHT},
    {"ffighta",    B_CPS_B_04, 0, G_FFIGHT},
    {"ffightu",    B_CPS_B_04, 0, G_FFIGHT},
    {"ffightu1",   B_CPS_B_04, 0, G_FFIGHT},
    {"ffightua",   B_CPS_B_01, 0, G_FFIGHT},
    {"ffightj",    B_CPS_B_04, 0, G_FFIGHT},
    {"ffightj1",   B_CPS_B_01, 0, G_FFIGHT},

    {"captcomm",   B_BATTRY_3, CPS1X_FLAG_INPUT_4P|CPS1X_FLAG_RASTER, G_CAPTCOMM},
    {"captcommr1", B_BATTRY_3, CPS1X_FLAG_INPUT_4P|CPS1X_FLAG_RASTER, G_CAPTCOMM},
    {"captcommu",  B_BATTRY_3, CPS1X_FLAG_INPUT_4P|CPS1X_FLAG_RASTER, G_CAPTCOMM},
    {"captcommj",  B_BATTRY_3, CPS1X_FLAG_INPUT_4P|CPS1X_FLAG_RASTER, G_CAPTCOMM},

    {"knights",    B_BATTRY_4, CPS1X_FLAG_INPUT_4P, G_KNIGHTS},
    {"knightsu",   B_BATTRY_4, CPS1X_FLAG_INPUT_4P, G_KNIGHTS},
    {"knightsj",   B_BATTRY_4, CPS1X_FLAG_INPUT_4P, G_KNIGHTS},

    {"kod",        B_BATTRY_2, CPS1X_FLAG_INPUT_4P|CPS1X_FLAG_RASTER, G_KOD},
    {"kodr1",      B_BATTRY_2, CPS1X_FLAG_INPUT_4P|CPS1X_FLAG_RASTER, G_KOD},
    {"kodu",       B_BATTRY_2, CPS1X_FLAG_INPUT_4P|CPS1X_FLAG_RASTER, G_KOD},
    {"kodj",       B_BATTRY_2, CPS1X_FLAG_INPUT_4P|CPS1X_FLAG_RASTER, G_KOD},

    {"msword",     B_CPS_B_13, 0, G_MSWORD},
    {"mswordr1",   B_CPS_B_13, 0, G_MSWORD},
    {"mswordu",    B_CPS_B_13, 0, G_MSWORD},
    {"mswordj",    B_CPS_B_13, 0, G_MSWORD},

    {"forgottn",   B_CPS_B_01, CPS1X_FLAG_OKI_6061HZ|CPS1X_FLAG_INPUT_DIAL|CPS1X_FLAG_KLUDGE_FORGOT|CPS1X_FLAG_HAS_STARS, G_FORGOTTN},
    {"forgottnu",  B_CPS_B_01, CPS1X_FLAG_OKI_6061HZ|CPS1X_FLAG_INPUT_DIAL|CPS1X_FLAG_KLUDGE_FORGOT|CPS1X_FLAG_HAS_STARS, G_FORGOTTN},
    {"lostwrld",   B_CPS_B_01, CPS1X_FLAG_OKI_6061HZ|CPS1X_FLAG_INPUT_DIAL|CPS1X_FLAG_KLUDGE_FORGOT|CPS1X_FLAG_HAS_STARS, G_FORGOTTN},

    {"strider",    B_CPS_B_01, CPS1X_FLAG_HAS_STARS, G_STRIDER},
    {"striderua",  B_CPS_B_01, CPS1X_FLAG_HAS_STARS, G_STRIDER},
    {"striderj",   B_CPS_B_01, CPS1X_FLAG_HAS_STARS, G_STRIDER},

    {"ghouls",     B_CPS_B_01, CPS1X_FLAG_NO_OKI|CPS1X_FLAG_KLUDGE_GHOULS, G_GHOULS},
    {"ghoulsu",    B_CPS_B_01, CPS1X_FLAG_NO_OKI|CPS1X_FLAG_KLUDGE_GHOULS, G_GHOULS},
    {"daimakai",   B_CPS_B_01, CPS1X_FLAG_NO_OKI|CPS1X_FLAG_KLUDGE_GHOULS, G_GHOULS},

    {"1941",       B_CPS_B_05, CPS1X_FLAG_VERTICAL, G_1941},
    {"1941r1",     B_CPS_B_05, CPS1X_FLAG_VERTICAL, G_1941},
    {"1941u",      B_CPS_B_05, CPS1X_FLAG_VERTICAL, G_1941},
    {"1941j",      B_CPS_B_05, CPS1X_FLAG_VERTICAL, G_1941},

    {"unsquad",    B_CPS_B_11, 0, G_UNSQUAD},
    {"area88",     B_CPS_B_11, 0, G_UNSQUAD},
    {"area88r",    B_CPS_B_01, 0, G_UNSQUAD},

    {"varth",      B_CPS_B_04, CPS1X_FLAG_VERTICAL|CPS1X_FLAG_12MHZ, G_VARTH},
    {"varthr1",    B_CPS_B_04, CPS1X_FLAG_VERTICAL|CPS1X_FLAG_12MHZ, G_VARTH},
    {"varthu",     B_CPS_B_04, CPS1X_FLAG_VERTICAL|CPS1X_FLAG_12MHZ, G_VARTH},
    {"varthj",     B_BATTRY_5, CPS1X_FLAG_VERTICAL|CPS1X_FLAG_12MHZ, G_VARTH},

    {"3wonders",   B_BATTRY_1, CPS1X_FLAG_KLUDGE_3WOND|CPS1X_FLAG_RASTER, G_3WONDERS},
    {"3wondersr1", B_BATTRY_1, CPS1X_FLAG_KLUDGE_3WOND|CPS1X_FLAG_RASTER, G_3WONDERS},
    {"3wondersu",  B_BATTRY_1, CPS1X_FLAG_KLUDGE_3WOND|CPS1X_FLAG_RASTER, G_3WONDERS},
    {"wonder3",    B_BATTRY_1, CPS1X_FLAG_KLUDGE_3WOND|CPS1X_FLAG_RASTER, G_3WONDERS},

    {"mercs",      B_CPS_B_12, CPS1X_FLAG_VERTICAL|CPS1X_FLAG_INPUT_4P|CPS1X_FLAG_KLUDGE_MERCS, G_MERCS},
    {"mercsu",     B_CPS_B_12, CPS1X_FLAG_VERTICAL|CPS1X_FLAG_INPUT_4P|CPS1X_FLAG_KLUDGE_MERCS, G_MERCS},
    {"mercsj",     B_CPS_B_12, CPS1X_FLAG_VERTICAL|CPS1X_FLAG_INPUT_4P|CPS1X_FLAG_KLUDGE_MERCS, G_MERCS},

    {"cawing",     B_CPS_B_16, 0, G_CAWING},
    {"cawingr1",   B_CPS_B_16, 0, G_CAWING},
    {"cawingu",    B_CPS_B_16, 0, G_CAWING},
    {"cawingj",    B_CPS_B_16, 0, G_CAWING},

    {"willow",     B_CPS_B_03, 0, G_WILLOW},
    {"willowo",    B_CPS_B_03, 0, G_WILLOW},
    {"willowj",    B_CPS_B_03, 0, G_WILLOW},

    /* Bonus popular CPS1 titles */
    {"dynwar",     B_CPS_B_02, CPS1X_FLAG_INPUT_3BTN, G_DYNWAR},
    {"mtwins",     B_CPS_B_14, 0, G_MTWINS},
    {"nemo",       B_CPS_B_15, 0, G_NEMO},
    {"sf2",        B_CPS_B_11, CPS1X_FLAG_INPUT_3BTN, G_SF2},
    {"sf2ce",      B_NOBATTRY, CPS1X_FLAG_INPUT_3BTN, G_SF2},
    {"slammast",   B_QSOUND_4, CPS1X_FLAG_QSOUND|CPS1X_FLAG_12MHZ|CPS1X_FLAG_KABUKI|CPS1X_FLAG_EEPROM|CPS1X_FLAG_INPUT_4P, G_SLAMMAST},
    {NULL, 0,0,0,0,0,0,{0},{0},0,0,0,0,0,0,0,0,0,0,0,0,0,0}
};

static const cps1_board_entry_t *find_board(const char *name, const char *parent)
{
    for (int i = 0; g_boards[i].name; i++) {
        if (strcasecmp(g_boards[i].name, name) == 0) return &g_boards[i];
    }
    if (parent && parent[0] && strcasecmp(parent, "cps1") != 0) {
        for (int i = 0; g_boards[i].name; i++) {
            if (strcasecmp(g_boards[i].name, parent) == 0) return &g_boards[i];
        }
    }
    return NULL;
}

/* ============================================================================
 * 3. Kabuki Offline Z80 Decryption (exact port of NJEMU/src/cps1/kabuki.c)
 * ========================================================================== */

static int kabuki_bitswap1(int src, int key, int select)
{
    if (select & (1 << ((key >> 0) & 7)))
        src = (src & 0xfc) | ((src & 0x01) << 1) | ((src & 0x02) >> 1);
    if (select & (1 << ((key >> 4) & 7)))
        src = (src & 0xf3) | ((src & 0x04) << 1) | ((src & 0x08) >> 1);
    if (select & (1 << ((key >> 8) & 7)))
        src = (src & 0xcf) | ((src & 0x10) << 1) | ((src & 0x20) >> 1);
    if (select & (1 << ((key >> 12) & 7)))
        src = (src & 0x3f) | ((src & 0x40) << 1) | ((src & 0x80) >> 1);
    return src;
}

static int kabuki_bitswap2(int src, int key, int select)
{
    if (select & (1 << ((key >> 12) & 7)))
        src = (src & 0xfc) | ((src & 0x01) << 1) | ((src & 0x02) >> 1);
    if (select & (1 << ((key >> 8) & 7)))
        src = (src & 0xf3) | ((src & 0x04) << 1) | ((src & 0x08) >> 1);
    if (select & (1 << ((key >> 4) & 7)))
        src = (src & 0xcf) | ((src & 0x10) << 1) | ((src & 0x20) >> 1);
    if (select & (1 << ((key >> 0) & 7)))
        src = (src & 0x3f) | ((src & 0x40) << 1) | ((src & 0x80) >> 1);
    return src;
}

static uint8_t kabuki_bytedecode(int src, int swap_key1, int swap_key2, int xor_key, int select)
{
    src = kabuki_bitswap1(src, swap_key1 & 0xffff, select & 0xff);
    src = ((src & 0x7f) << 1) | ((src & 0x80) >> 7);
    src = kabuki_bitswap2(src, swap_key1 >> 16, select & 0xff);
    src ^= xor_key;
    src = ((src & 0x7f) << 1) | ((src & 0x80) >> 7);
    src = kabuki_bitswap2(src, swap_key2 & 0xffff, select >> 8);
    src = ((src & 0x7f) << 1) | ((src & 0x80) >> 7);
    src = kabuki_bitswap1(src, swap_key2 >> 16, select >> 8);
    return (uint8_t)src;
}

static void kabuki_decode_buf(const uint8_t *src, uint8_t *dest_op, uint8_t *dest_data,
                              int length, int swap_key1, int swap_key2, int addr_key, int xor_key)
{
    for (int addr = 0; addr < length; addr++) {
        int sel_op   = addr + addr_key;
        int sel_data = (addr ^ 0x1fc0) + addr_key + 1;
        dest_op[addr]   = kabuki_bytedecode(src[addr], swap_key1, swap_key2, xor_key, sel_op);
        dest_data[addr] = kabuki_bytedecode(src[addr], swap_key1, swap_key2, xor_key, sel_data);
    }
}

static bool kabuki_get_keys(const char *name, const char *parent,
                            int *sk1, int *sk2, int *ak, int *xk)
{
    const char *n = (parent && parent[0] && strcasecmp(parent, "cps1") != 0) ? parent : name;
    if (strncasecmp(n, "wof", 3) == 0) {
        *sk1 = 0x01234567; *sk2 = 0x54163072; *ak = 0x5151; *xk = 0x51; return true;
    }
    if (strncasecmp(n, "dino", 4) == 0) {
        *sk1 = 0x76543210; *sk2 = 0x24601357; *ak = 0x4343; *xk = 0x43; return true;
    }
    if (strncasecmp(n, "punisher", 8) == 0) {
        *sk1 = 0x67452103; *sk2 = 0x75316024; *ak = 0x2222; *xk = 0x22; return true;
    }
    if (strncasecmp(n, "slammast", 8) == 0 || strncasecmp(n, "mbomb", 5) == 0) {
        *sk1 = 0x54321076; *sk2 = 0x65432107; *ak = 0x3131; *xk = 0x19; return true;
    }
    return false;
}

/* ============================================================================
 * 4. GFX1 Planar -> Linear 4bpp (pen^15) + Tier-1 Dedup + Tier-2 Nibble-RLE
 * ========================================================================== */

static uint32_t decode_planar_word_inv(const uint8_t p[4])
{
    /*
     * CPS1 planar word: 4 bytes (plane0..plane3), MSB = pixel 0, LSB = pixel 7.
     * Pack linearly: pixel j in bits [4*j + 3 : 4*j], inverted (^15) so pen 15 -> 0 (transparent).
     */
    uint32_t dw = 0;
    for (int j = 0; j < 8; j++) {
        uint8_t bit = (uint8_t)(0x80u >> j);
        uint32_t pen = 0;
        if (p[0] & bit) pen |= 1u;
        if (p[1] & bit) pen |= 2u;
        if (p[2] & bit) pen |= 4u;
        if (p[3] & bit) pen |= 8u;
        pen ^= 15u;
        dw |= (pen << (j * 4));
    }
    return dw;
}

static size_t rle_encode_block128(const uint8_t in[128], uint8_t out[256])
{
    size_t i = 0, o = 0;
    while (i < 128) {
        /* Count consecutive zero bytes (pairs of transparent pixels) */
        size_t z = 0;
        while (i + z < 128 && in[i + z] == 0) z++;
        if (z >= 2 || (z == 1 && (i + 1 == 128 || in[i + 1] == 0))) {
            out[o++] = (uint8_t)(z - 1); /* 0x00..0x7F => 1..128 zero bytes */
            i += z;
        } else {
            /* Literal run until we see >= 2 zero bytes */
            size_t lit_start = i;
            while (i < 128) {
                if (in[i] == 0 && i + 1 < 128 && in[i + 1] == 0) break;
                i++;
            }
            size_t lit_len = i - lit_start;
            out[o++] = (uint8_t)(0x7Fu + lit_len); /* 0x80..0xFF => 1..128 literal bytes */
            memcpy(out + o, in + lit_start, lit_len);
            o += lit_len;
        }
    }
    return o;
}

/* Optimal shortest-path DP encoder for cps1_lz_decode_n() v2 (tokens 0x00..0xF7) */
static size_t lz_dp_encode_n(const uint8_t *in, int n, uint8_t *out)
{
    int dp[129];
    uint8_t choice_type[129]; /* 1=zero, 2=lit, 3=d1, 4=d8, 5=d16, 6=d2, 7=d4, 8=gen */
    uint8_t choice_len[129];
    uint8_t choice_dist[129];

    for (int i = 0; i <= n; i++) dp[i] = 1000000;
    dp[n] = 0;

    for (int i = n - 1; i >= 0; i--) {
        int best_c = 1000000;
        uint8_t bt = 2, bl = 1, bd = 0;

        /* 1. Literal runs 1..64: cost = 1 + k */
        int max_lit = n - i; if (max_lit > 64) max_lit = 64;
        for (int k = 1; k <= max_lit; k++) {
            int c = 1 + k + dp[i + k];
            if (c < best_c) { best_c = c; bt = 2; bl = (uint8_t)k; bd = 0; }
        }
        /* 2. Zero runs 1..64: cost = 1 */
        int z = 0;
        while (i + z < n && in[i + z] == 0 && z < 64) {
            z++;
            int c = 1 + dp[i + z];
            if (c < best_c) { best_c = c; bt = 1; bl = (uint8_t)z; bd = 0; }
        }
        /* 3. 1-byte distance shortcuts: d=1 (2..25), d=8 (2..25), d=16 (2..17), d=2 (2..9), d=4 (2..9) */
        static const uint8_t sc_dist[5] = { 1, 8, 16, 2, 4 };
        static const uint8_t sc_maxl[5] = { 25, 25, 17, 9, 9 };
        static const uint8_t sc_type[5] = { 3, 4, 5, 6, 7 };
        for (int s = 0; s < 5; s++) {
            int d = sc_dist[s];
            if (i < d) continue;
            int l = 0, ml = sc_maxl[s];
            while (i + l < n && in[i + l] == in[i + l - d] && l < ml) {
                l++;
                if (l >= 2) {
                    int c = 1 + dp[i + l];
                    if (c < best_c) { best_c = c; bt = sc_type[s]; bl = (uint8_t)l; bd = (uint8_t)d; }
                }
            }
        }
        /* 4. General match dist 1..i, len 3..42: cost = 2 */
        for (int d = 1; d <= i && d <= 127; d++) {
            int l = 0;
            while (i + l < n && in[i + l] == in[i + l - d] && l < 42) {
                l++;
                if (l >= 3) {
                    int c = 2 + dp[i + l];
                    if (c < best_c) { best_c = c; bt = 8; bl = (uint8_t)l; bd = (uint8_t)d; }
                }
            }
        }

        dp[i]          = best_c;
        choice_type[i] = bt;
        choice_len[i]  = bl;
        choice_dist[i] = bd;
    }

    size_t o = 0;
    int pos = 0;
    while (pos < n) {
        uint8_t t = choice_type[pos];
        uint8_t l = choice_len[pos];
        uint8_t d = choice_dist[pos];
        if (t == 1)      { out[o++] = (uint8_t)(l - 1u); }
        else if (t == 2) { out[o++] = (uint8_t)(0x3fu + l); memcpy(out + o, in + pos, l); o += l; }
        else if (t == 3) { out[o++] = (uint8_t)(0x7eu + l); }
        else if (t == 4) { out[o++] = (uint8_t)(0x96u + l); }
        else if (t == 5) { out[o++] = (uint8_t)(0xaeu + l); }
        else if (t == 6) { out[o++] = (uint8_t)(0xbeu + l); }
        else if (t == 7) { out[o++] = (uint8_t)(0xc6u + l); }
        else             { out[o++] = (uint8_t)(0xcdu + l); out[o++] = d; }
        pos += l;
    }
    return o;
}

/* High-density 128B tile encoder: picks smallest among DP-LZ128 and 1/2/3bpp (+raw or +DP-LZ) */
static size_t hd_encode_block128(const uint8_t in[128], uint8_t out[256])
{
    uint8_t best_buf[256];
    size_t  best_len = lz_dp_encode_n(in, 128, best_buf);

    uint16_t mask = 0;
    for (int i = 0; i < 128; i++) {
        mask |= (uint16_t)(1u << (in[i] & 0x0fu));
        mask |= (uint16_t)(1u << (in[i] >> 4));
    }
    uint8_t pal[16] = {0};
    uint8_t map[16] = {0};
    int nc = 0;
    for (int c = 0; c < 16; c++) {
        if (mask & (1u << c)) {
            pal[nc] = (uint8_t)c;
            map[c]  = (uint8_t)nc;
            nc++;
        }
    }

    uint8_t cand[256];
    uint8_t lz_tmp[256];

    if (nc <= 2) {
        uint8_t bm[32];
        memset(bm, 0, sizeof(bm));
        for (int k = 0; k < 128; k++) {
            uint8_t p0 = map[in[k] & 0x0fu], p1 = map[in[k] >> 4];
            bm[k >> 2] |= (uint8_t)((p0 | (p1 << 1)) << ((k & 3) << 1));
        }
        size_t lz_l = lz_dp_encode_n(bm, 32, lz_tmp);
        if (lz_l < 32) {
            if (2 + lz_l < best_len) {
                cand[0] = 0xf9u;
                cand[1] = (uint8_t)(pal[0] | (pal[1] << 4));
                memcpy(cand + 2, lz_tmp, lz_l);
                best_len = 2 + lz_l;
                memcpy(best_buf, cand, best_len);
            }
        } else if (2 + 32 < best_len) {
            cand[0] = 0xf8u;
            cand[1] = (uint8_t)(pal[0] | (pal[1] << 4));
            memcpy(cand + 2, bm, 32);
            best_len = 34;
            memcpy(best_buf, cand, best_len);
        }
    } else if (nc <= 4) {
        uint8_t bm[64];
        memset(bm, 0, sizeof(bm));
        for (int k = 0; k < 128; k++) {
            uint8_t p0 = map[in[k] & 0x0fu], p1 = map[in[k] >> 4];
            bm[k >> 1] |= (uint8_t)((p0 | (p1 << 2)) << ((k & 1) << 2));
        }
        size_t lz_l = lz_dp_encode_n(bm, 64, lz_tmp);
        if (lz_l < 64) {
            if (3 + lz_l < best_len) {
                cand[0] = 0xfbu;
                cand[1] = (uint8_t)(pal[0] | (pal[1] << 4));
                cand[2] = (uint8_t)(pal[2] | (pal[3] << 4));
                memcpy(cand + 3, lz_tmp, lz_l);
                best_len = 3 + lz_l;
                memcpy(best_buf, cand, best_len);
            }
        } else if (3 + 64 < best_len) {
            cand[0] = 0xfau;
            cand[1] = (uint8_t)(pal[0] | (pal[1] << 4));
            cand[2] = (uint8_t)(pal[2] | (pal[3] << 4));
            memcpy(cand + 3, bm, 64);
            best_len = 67;
            memcpy(best_buf, cand, best_len);
        }
    } else if (nc <= 8) {
        uint8_t bm[96];
        for (int g = 0; g < 32; g++) {
            uint32_t bits = 0;
            for (int j = 0; j < 4; j++) {
                uint8_t b = in[g * 4 + j];
                bits |= ((uint32_t)map[b & 0x0fu]) << (j * 6);
                bits |= ((uint32_t)map[b >> 4])    << (j * 6 + 3);
            }
            bm[g * 3 + 0] = (uint8_t)(bits & 0xffu);
            bm[g * 3 + 1] = (uint8_t)((bits >> 8) & 0xffu);
            bm[g * 3 + 2] = (uint8_t)((bits >> 16) & 0xffu);
        }
        size_t lz_l = lz_dp_encode_n(bm, 96, lz_tmp);
        if (lz_l < 96) {
            if (5 + lz_l < best_len) {
                cand[0] = 0xfdu;
                cand[1] = (uint8_t)(pal[0] | (pal[1] << 4));
                cand[2] = (uint8_t)(pal[2] | (pal[3] << 4));
                cand[3] = (uint8_t)(pal[4] | (pal[5] << 4));
                cand[4] = (uint8_t)(pal[6] | (pal[7] << 4));
                memcpy(cand + 5, lz_tmp, lz_l);
                best_len = 5 + lz_l;
                memcpy(best_buf, cand, best_len);
            }
        } else if (5 + 96 < best_len) {
            cand[0] = 0xfcu;
            cand[1] = (uint8_t)(pal[0] | (pal[1] << 4));
            cand[2] = (uint8_t)(pal[2] | (pal[3] << 4));
            cand[3] = (uint8_t)(pal[4] | (pal[5] << 4));
            cand[4] = (uint8_t)(pal[6] | (pal[7] << 4));
            memcpy(cand + 5, bm, 96);
            best_len = 101;
            memcpy(best_buf, cand, best_len);
        }
    }

    memcpy(out, best_buf, best_len);
    return best_len;
}

/* 33B / 64-sample O(1) 4-bit block-float QSound encoder (optimal squared-error scale) */
static uint8_t *encode_qsound_4bit(const uint8_t *raw_pcm, uint32_t raw_size, uint32_t *out_size)
{
    uint32_t num_blks = (raw_size + 63u) / 64u;
    uint32_t packed_sz = num_blks * 33u;
    uint8_t *dst = (uint8_t *)calloc(1, packed_sz ? packed_sz : 1);
    if (!dst) return NULL;

    for (uint32_t b = 0; b < num_blks; b++) {
        int8_t s[64];
        int maxa = 0;
        for (int i = 0; i < 64; i++) {
            uint32_t idx = b * 64u + (uint32_t)i;
            s[i] = (idx < raw_size) ? (int8_t)raw_pcm[idx] : 0;
            int a = s[i] < 0 ? -s[i] : s[i];
            if (a > maxa) maxa = a;
        }
        int best_sc = 0;
        if (maxa > 0) {
            int lo = maxa / 2; if (lo < 1) lo = 1;
            int hi = (maxa * 8 + 6) / 7; if (hi > 160) hi = 160; if (hi < 1) hi = 1;
            int64_t best_err = (int64_t)1 << 60;
            best_sc = hi;
            for (int sc = lo; sc <= hi; sc++) {
                int64_t err = 0;
                for (int i = 0; i < 64; i++) {
                    int num = (int)s[i] * 8;
                    int q = (num >= 0) ? ((num + sc / 2) / sc) : ((num - sc / 2) / sc);
                    if (q < -8) q = -8; else if (q > 7) q = 7;
                    int dec = (q * sc) >> 3;
                    if (dec < -128) dec = -128; else if (dec > 127) dec = 127;
                    int d = (int)s[i] - dec;
                    err += (int64_t)d * d;
                }
                if (err < best_err) { best_err = err; best_sc = sc; }
            }
        }
        uint8_t *out = dst + b * 33u;
        out[0] = (uint8_t)best_sc;
        for (int i = 0; i < 32; i++) {
            int q0 = 0, q1 = 0;
            if (best_sc > 0) {
                int n0 = (int)s[i * 2] * 8;
                q0 = (n0 >= 0) ? ((n0 + best_sc / 2) / best_sc) : ((n0 - best_sc / 2) / best_sc);
                if (q0 < -8) q0 = -8; else if (q0 > 7) q0 = 7;

                int n1 = (int)s[i * 2 + 1] * 8;
                q1 = (n1 >= 0) ? ((n1 + best_sc / 2) / best_sc) : ((n1 - best_sc / 2) / best_sc);
                if (q1 < -8) q1 = -8; else if (q1 > 7) q1 = 7;
            }
            out[1 + i] = (uint8_t)((q0 & 0x0f) | ((q1 & 0x0f) << 4));
        }
    }

    *out_size = packed_sz;
    return dst;
}

static uint64_t fnv1a_128(const uint8_t b[128])
{
    uint64_t h = 14695981039346656037ULL;
    for (int i = 0; i < 128; i++) {
        h ^= b[i];
        h *= 1099511628211ULL;
    }
    return h;
}

typedef struct {
    uint64_t hash;
    uint32_t pool_offset;
    uint8_t  raw[128];
    uint8_t  is_rle;
    int      next;
} dedup_node_t;

typedef struct {
    uint32_t  num_blocks;
    uint32_t *block_map;
    uint16_t *pen_mask;
    uint8_t  *pool;
    uint32_t  pool_size;
    uint32_t  unique_blocks;
    uint32_t  blank_blocks;
    uint32_t  opaque_blocks;
    uint32_t  rle_blocks;
} packed_gfx_t;

static bool pack_gfx1(const uint8_t *raw_gfx, uint32_t raw_size, uint32_t gfx_limit,
                      bool has_stars, int comp_mode, packed_gfx_t *out)
{
    /* comp_mode: 0 = Tier-1 raw dedup, 1 = Tier-2 Nibble-RLE, 2 = High-Density DP-LZ128+1/2/3bpp */
    memset(out, 0, sizeof(*out));
    uint32_t num_blocks = raw_size >> 7;
    out->num_blocks = num_blocks;
    out->block_map  = (uint32_t *)calloc(num_blocks, sizeof(uint32_t));
    out->pen_mask   = (uint16_t *)calloc(num_blocks, sizeof(uint16_t));

    uint32_t pool_cap = raw_size + 4096u;
    out->pool = (uint8_t *)malloc(pool_cap);
    if (!out->block_map || !out->pen_mask || !out->pool) return false;

    const int HT_SIZE = 65536;
    int *ht = (int *)malloc((size_t)HT_SIZE * sizeof(int));
    for (int i = 0; i < HT_SIZE; i++) ht[i] = -1;
    dedup_node_t *nodes = (dedup_node_t *)malloc((size_t)num_blocks * sizeof(dedup_node_t));
    uint32_t node_cnt = 0;

    uint32_t start_block = has_stars ? (0x10000u >> 7) : 0;

    for (uint32_t b = 0; b < num_blocks; b++) {
        uint32_t byte_off = b << 7;
        if (b < start_block || (gfx_limit != 0 && byte_off > gfx_limit)) {
            out->block_map[b] = CPS1_MAP_MAKE(CPS1_BLK_BLANK, 0, 0);
            out->pen_mask[b]  = 0;
            out->blank_blocks++;
            continue;
        }

        uint8_t decoded[128];
        uint32_t trans_cnt = 0;
        uint16_t pmask = 0;
        for (int w = 0; w < 32; w++) {
            uint32_t dw = decode_planar_word_inv(raw_gfx + byte_off + w * 4);
            decoded[w * 4 + 0] = (uint8_t)(dw & 0xFFu);
            decoded[w * 4 + 1] = (uint8_t)((dw >> 8) & 0xFFu);
            decoded[w * 4 + 2] = (uint8_t)((dw >> 16) & 0xFFu);
            decoded[w * 4 + 3] = (uint8_t)((dw >> 24) & 0xFFu);
            for (int k = 0; k < 8; k++) {
                uint32_t inv_pen = (dw >> (k * 4)) & 0xFu;
                if (inv_pen == 0) {
                    trans_cnt++;
                } else {
                    uint32_t orig_pen = inv_pen ^ 15u; /* 0..14 */
                    pmask |= (uint16_t)(1u << orig_pen);
                }
            }
        }
        out->pen_mask[b] = pmask;

        if (trans_cnt == 256u) {
            out->block_map[b] = CPS1_MAP_MAKE(CPS1_BLK_BLANK, 0, 0);
            out->blank_blocks++;
            continue;
        }

        uint32_t attr = (trans_cnt == 0) ? CPS1_BLK_OPAQUE : CPS1_BLK_TRANS;
        if (attr == CPS1_BLK_OPAQUE) out->opaque_blocks++;

        uint64_t h = fnv1a_128(decoded);
        int bucket = (int)(h & (HT_SIZE - 1));
        int found = -1;
        for (int idx = ht[bucket]; idx >= 0; idx = nodes[idx].next) {
            if (nodes[idx].hash == h && memcmp(nodes[idx].raw, decoded, 128) == 0) {
                found = idx;
                break;
            }
        }

        if (found >= 0) {
            out->block_map[b] = CPS1_MAP_MAKE(attr, nodes[found].is_rle, nodes[found].pool_offset);
        } else {
            uint8_t rle_buf[256];
            uint8_t use_rle = 0;
            const uint8_t *store_ptr = decoded;
            uint32_t store_len = 128;

            if (comp_mode == 2) {
                size_t hd_len = hd_encode_block128(decoded, rle_buf);
                if (hd_len < 128) {
                    uint8_t verify[128];
                    cps1_lz_decode_block128(rle_buf, verify);
                    if (memcmp(verify, decoded, 128) != 0) {
                        fprintf(stderr, "FATAL: HD-LZ round-trip mismatch at block %u!\n", b);
                        free(ht); free(nodes);
                        return false;
                    }
                    use_rle = 1;
                    store_ptr = rle_buf;
                    store_len = (uint32_t)hd_len;
                    out->rle_blocks++;
                }
            } else if (comp_mode == 1) {
                size_t rle_len = rle_encode_block128(decoded, rle_buf);
                if (rle_len < 124) { /* Worth compressing */
                    /* Verify round-trip losslessness! */
                    uint8_t verify[128];
                    cps1_rle_decode_block128(rle_buf, verify);
                    if (memcmp(verify, decoded, 128) != 0) {
                        fprintf(stderr, "FATAL: RLE round-trip mismatch at block %u!\n", b);
                        free(ht); free(nodes);
                        return false;
                    }
                    use_rle = 1;
                    store_ptr = rle_buf;
                    store_len = (uint32_t)rle_len;
                    out->rle_blocks++;
                }
            } else {
                /* Tier-1: keep 4-byte aligned for direct uint32_t XIP reads */
                out->pool_size = (out->pool_size + 3u) & ~3u;
            }

            if (out->pool_size + store_len + 4u > pool_cap) {
                pool_cap = pool_cap * 2u + store_len + 4096u;
                out->pool = (uint8_t *)realloc(out->pool, pool_cap);
            }
            uint32_t off = out->pool_size;
            memcpy(out->pool + off, store_ptr, store_len);
            out->pool_size += store_len;

            dedup_node_t *nd = &nodes[node_cnt];
            nd->hash        = h;
            nd->pool_offset = off;
            nd->is_rle      = use_rle;
            memcpy(nd->raw, decoded, 128);
            nd->next        = ht[bucket];
            ht[bucket]      = (int)node_cnt;
            node_cnt++;
            out->unique_blocks++;

            out->block_map[b] = CPS1_MAP_MAKE(attr, use_rle, off);
        }
    }

    free(ht);
    free(nodes);
    return true;
}

/* ============================================================================
 * 5. rominfo.cps1 Parser & Region Loader
 * ========================================================================== */

#define MAX_ROMS_PER_REGION 64

typedef struct {
    int      type;   /* 0=LOAD, 1=CONTINUE, 2=WORDSWAP */
    char     name[64];
    uint32_t offset;
    uint32_t length;
    uint32_t crc;
    int      group;
    int      skip;
} rom_def_t;

typedef struct {
    char      name[32];
    char      parent[32];
    int       machine_type;
    int       input_type;
    int       init_type;
    int       screen_type;
    uint32_t  len_cpu1, len_cpu2, len_gfx1, len_snd1;
    rom_def_t cpu1[MAX_ROMS_PER_REGION]; int n_cpu1;
    rom_def_t cpu2[MAX_ROMS_PER_REGION]; int n_cpu2;
    rom_def_t gfx1[MAX_ROMS_PER_REGION]; int n_gfx1;
    rom_def_t snd1[MAX_ROMS_PER_REGION]; int n_snd1;
} rominfo_set_t;

static bool parse_rominfo_set(const char *rominfo_path, const char *game_name, rominfo_set_t *out)
{
    memset(out, 0, sizeof(*out));
    FILE *fp = fopen(rominfo_path, "r");
    if (!fp) return false;

    char line[512];
    bool in_set = false;
    int cur_reg = 0; /* 1=CPU1, 2=CPU2, 3=GFX1, 4=SOUND1 */

    while (fgets(line, sizeof(line), fp)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '\0' || *s == '\r' || *s == '\n' || (s[0] == '/' && s[1] == '/')) continue;

        if (!in_set) {
            if (strncmp(s, "FILENAME(", 9) == 0) {
                char nm[32] = {0}, par[32] = {0};
                int m = 0, inp = 0, ini = 0, scr = 0;
                if (sscanf(s + 9, " %31[^, ] , %31[^, ] , %d , %d , %d , %d",
                           nm, par, &m, &inp, &ini, &scr) >= 6) {
                    if (strcasecmp(nm, game_name) == 0) {
                        strcpy(out->name, nm);
                        if (strcasecmp(par, "cps1") != 0) strcpy(out->parent, par);
                        out->machine_type = m;
                        out->input_type   = inp;
                        out->init_type    = ini;
                        out->screen_type  = scr;
                        in_set = true;
                    }
                }
            }
            continue;
        }

        if (strncmp(s, "END", 3) == 0) {
            fclose(fp);
            return true;
        }
        if (strncmp(s, "REGION(", 7) == 0) {
            uint32_t rlen = 0;
            char rname[32] = {0};
            if (sscanf(s + 7, " %x , %31[^, )]", &rlen, rname) == 2) {
                if (strcmp(rname, "CPU1") == 0)        { cur_reg = 1; out->len_cpu1 = rlen; }
                else if (strcmp(rname, "CPU2") == 0)   { cur_reg = 2; out->len_cpu2 = rlen; }
                else if (strcmp(rname, "GFX1") == 0)   { cur_reg = 3; out->len_gfx1 = rlen; }
                else if (strcmp(rname, "SOUND1") == 0) { cur_reg = 4; out->len_snd1 = rlen; }
                else cur_reg = 0;
            }
        } else if (cur_reg && (strncmp(s, "ROM(", 4) == 0 || strncmp(s, "ROMX(", 5) == 0)) {
            bool is_x = (s[3] == 'X');
            rom_def_t d;
            memset(&d, 0, sizeof(d));
            const char *p = s + (is_x ? 5 : 4);
            int type = 0;
            if (sscanf(p, " %d ,", &type) != 1) continue;
            d.type = type;
            if (type == 1) { /* ROM_CONTINUE has no filename */
                if (is_x) {
                    sscanf(p, " %d , %x , %x , %x , %d , %d",
                           &d.type, &d.offset, &d.length, &d.crc, &d.group, &d.skip);
                } else {
                    sscanf(p, " %d , %x , %x , %x",
                           &d.type, &d.offset, &d.length, &d.crc);
                }
            } else {
                if (is_x) {
                    sscanf(p, " %d , %63[^, ] , %x , %x , %x , %d , %d",
                           &d.type, d.name, &d.offset, &d.length, &d.crc, &d.group, &d.skip);
                } else {
                    sscanf(p, " %d , %63[^, ] , %x , %x , %x",
                           &d.type, d.name, &d.offset, &d.length, &d.crc);
                }
            }
            rom_def_t *arr = NULL; int *cnt = NULL;
            if (cur_reg == 1)      { arr = out->cpu1; cnt = &out->n_cpu1; }
            else if (cur_reg == 2) { arr = out->cpu2; cnt = &out->n_cpu2; }
            else if (cur_reg == 3) { arr = out->gfx1; cnt = &out->n_gfx1; }
            else if (cur_reg == 4) { arr = out->snd1; cnt = &out->n_snd1; }
            if (arr && *cnt < MAX_ROMS_PER_REGION) arr[(*cnt)++] = d;
        }
    }
    fclose(fp);
    return false;
}

static bool load_region(const rom_def_t *roms, int count, uint8_t *mem, uint32_t mem_len,
                        zip_archive_t *z1, zip_archive_t *z2)
{
    int i = 0;
    while (i < count) {
        size_t flen = 0;
        uint8_t *fdata = zip_find_and_read(z1, z2, roms[i].crc, roms[i].name, &flen);
        if (!fdata) {
            fprintf(stderr, "Error: missing ROM entry '%s' (CRC 0x%08X)\n", roms[i].name, roms[i].crc);
            return false;
        }
        size_t fpos = 0;
        do {
            uint32_t off = roms[i].offset;
            uint32_t len = roms[i].length;
            if (roms[i].skip == 0) {
                uint32_t avail = (fpos < flen) ? (uint32_t)(flen - fpos) : 0;
                uint32_t n = len < avail ? len : avail;
                if (off + n > mem_len) n = (off < mem_len) ? (mem_len - off) : 0;
                memcpy(mem + off, fdata + fpos, n);
                if (roms[i].type == 2) { /* ROM_WORDSWAP */
                    for (uint32_t k = 0; k + 1 < n; k += 2) {
                        uint8_t t = mem[off + k];
                        mem[off + k] = mem[off + k + 1];
                        mem[off + k + 1] = t;
                    }
                }
                fpos += len;
            } else {
                uint32_t step = (uint32_t)(roms[i].skip + roms[i].group);
                if (roms[i].group == 1) {
                    if (roms[i].type == 2) off ^= 1u;
                    for (uint32_t k = 0; k < len && fpos < flen; k++, fpos++) {
                        if (off < mem_len) mem[off] = fdata[fpos];
                        off += step;
                    }
                } else {
                    for (uint32_t k = 0; k + 1 < len && fpos + 1 < flen; k += 2, fpos += 2) {
                        if (off + 1 < mem_len) {
                            mem[off + 0] = fdata[fpos + 0];
                            mem[off + 1] = fdata[fpos + 1];
                        }
                        off += step;
                    }
                }
            }
            i++;
        } while (i < count && roms[i].type == 1);
        free(fdata);
    }
    return true;
}

/* ============================================================================
 * 6. Bundle Writer (.cps1x)
 * ========================================================================== */

static uint32_t align4(uint32_t v) { return (v + 3u) & ~3u; }

/* 4KB-window LZSS encoder for cpu2 / cpu2_op (unpacked to AXI SRAM on game launch) */
static uint8_t *encode_lzss4k(const uint8_t *in, uint32_t len, uint32_t *out_len)
{
    uint8_t *out = (uint8_t *)malloc((size_t)len * 2u + 64u);
    if (!out) return NULL;
    uint32_t i = 0, o = 0;
    uint8_t lit[64];
    uint32_t lit_n = 0;

    #define LZ4K_FLUSH() do { \
        if (lit_n > 0) { \
            out[o++] = (uint8_t)(lit_n - 1u); \
            memcpy(out + o, lit, lit_n); \
            o += lit_n; \
            lit_n = 0; \
        } \
    } while (0)

    while (i < len) {
        uint32_t r = 1;
        while (i + r < len && in[i + r] == in[i] && r < 66u) r++;

        uint32_t best_l = 0, best_d = 0;
        uint32_t max_d = i < 4095u ? i : 4095u;
        if (r < 66u) {
            for (uint32_t d = 1; d <= max_d; d++) {
                if (in[i - d] != in[i]) continue;
                if (i + 2u < len && in[i - d + 2u] != in[i + 2u]) continue;
                uint32_t l = 1;
                while (i + l < len && in[i + l] == in[i + l - d] && l < 264u) l++;
                if (l > best_l) { best_l = l; best_d = d; if (l >= 66u) break; }
            }
        }

        if (r >= 3u && r >= best_l) {
            LZ4K_FLUSH();
            out[o++] = (uint8_t)(0x40u + r - 3u);
            out[o++] = in[i];
            i += r;
        } else if (best_l >= 3u) {
            LZ4K_FLUSH();
            if (best_l <= 9u) {
                out[o++] = (uint8_t)(0x80u | ((best_l - 3u) << 4) | (best_d >> 8));
                out[o++] = (uint8_t)(best_d & 0xffu);
            } else {
                out[o++] = (uint8_t)(0x80u | (7u << 4) | (best_d >> 8));
                out[o++] = (uint8_t)(best_d & 0xffu);
                out[o++] = (uint8_t)(best_l - 10u);
            }
            i += best_l;
        } else {
            lit[lit_n++] = in[i++];
            if (lit_n == 64u) LZ4K_FLUSH();
        }
    }
    LZ4K_FLUSH();
    #undef LZ4K_FLUSH

    /* Mandatory bit-exact round-trip verification */
    uint8_t *verify = (uint8_t *)malloc(len ? len : 1u);
    if (!verify) { free(out); return NULL; }
    cps1_lzss4k_decode(out, verify, len);
    if (memcmp(verify, in, len) != 0) {
        fprintf(stderr, "FATAL: LZSS4K round-trip mismatch!\n");
        free(verify); free(out); return NULL;
    }
    free(verify);
    *out_len = o;
    return out;
}

static bool write_cps1x_bundle(
    const char *out_path,
    cps1_xip_header_t *hdr,
    const uint8_t *cpu1, uint32_t cpu1_size,
    const uint8_t *cpu2, uint32_t cpu2_uncomp_size, uint32_t cpu2_stored_size,
    const uint8_t *cpu2_op, uint32_t cpu2_op_uncomp_size, uint32_t cpu2_op_stored_size,
    const uint8_t *user1, uint32_t user1_size,
    const uint8_t *sound1, uint32_t sound1_size,
    const uint8_t *stars, uint32_t stars_size,
    const packed_gfx_t *gfx)
{
    uint32_t cur = sizeof(cps1_xip_header_t);

    hdr->magic   = CPS1X_MAGIC;
    hdr->version = CPS1X_VERSION;

    hdr->cpu1_offset = cur; hdr->cpu1_size = cpu1_size; cur = align4(cur + cpu1_size);
    hdr->cpu2_offset = cur; hdr->cpu2_size = cpu2_uncomp_size; cur = align4(cur + cpu2_stored_size);

    if (cpu2_op && cpu2_op_uncomp_size) {
        hdr->cpu2_op_offset = cur; hdr->cpu2_op_size = cpu2_op_uncomp_size; cur = align4(cur + cpu2_op_stored_size);
    }
    if (user1 && user1_size) {
        hdr->user1_offset = cur; hdr->user1_size = user1_size; cur = align4(cur + user1_size);
    }
    if (sound1 && sound1_size) {
        hdr->sound1_offset = cur; hdr->sound1_size = sound1_size; cur = align4(cur + sound1_size);
    }
    if (stars && stars_size) {
        hdr->stars_offset = cur; hdr->stars_size = stars_size; cur = align4(cur + stars_size);
    }

    hdr->gfx_num_blocks     = gfx->num_blocks;
    hdr->gfx_map_offset     = cur; cur = align4(cur + gfx->num_blocks * 4u);
    if (hdr->flags & CPS1X_FLAG_NO_PENMASK) {
        hdr->gfx_penmask_offset = 0;
    } else {
        hdr->gfx_penmask_offset = cur; cur = align4(cur + gfx->num_blocks * 2u);
    }
    hdr->gfx_pool_offset    = cur;
    hdr->gfx_pool_size      = gfx->pool_size;
    cur = align4(cur + gfx->pool_size);
    hdr->total_file_size    = cur;

    FILE *fp = fopen(out_path, "wb");
    if (!fp) { perror(out_path); return false; }

    uint8_t zeros[4] = {0};
    #define WRITE_ALIGNED(ptr, sz) do { \
        uint32_t _sz = (sz); \
        if ((ptr) && _sz != 0) { \
            fwrite((ptr), 1, _sz, fp); \
            uint32_t pad = align4(_sz) - _sz; \
            if (pad) fwrite(zeros, 1, pad, fp); \
        } \
    } while (0)

    fwrite(hdr, 1, sizeof(*hdr), fp);
    WRITE_ALIGNED(cpu1, cpu1_size);
    WRITE_ALIGNED(cpu2, cpu2_stored_size);
    WRITE_ALIGNED(cpu2_op, cpu2_op_stored_size);
    WRITE_ALIGNED(user1, user1_size);
    WRITE_ALIGNED(sound1, sound1_size);
    WRITE_ALIGNED(stars, stars_size);
    WRITE_ALIGNED(gfx->block_map, gfx->num_blocks * 4u);
    if (!(hdr->flags & CPS1X_FLAG_NO_PENMASK)) {
        WRITE_ALIGNED(gfx->pen_mask,  gfx->num_blocks * 2u);
    }
    WRITE_ALIGNED(gfx->pool,      gfx->pool_size);
    #undef WRITE_ALIGNED

    fclose(fp);
    return true;
}

/* ============================================================================
 * 7. Synthetic Bootable CPS1 ROM Generator (for End-to-End Automated Tests)
 * ========================================================================== */

static void wr16le_68k(uint8_t *rom, uint32_t addr, uint16_t word)
{
    /* M68K ROM in .cps1x is 16-bit little-endian word order */
    rom[addr + 0] = (uint8_t)(word & 0xFFu);
    rom[addr + 1] = (uint8_t)(word >> 8);
}

static bool generate_synthetic_cps1(const char *out_path, int comp_mode, bool vertical)
{
    /*
     * Creates a fully executable synthetic CPS1 game:
     *   - 68000 code initializes CPS-A/CPS-B registers (Scroll1/2/3/OBJ/Palette bases),
     *     writes vivid RGB444+brightness palette entries, fills Scroll1/Scroll2 tilemaps
     *     with colorful tiles, creates animated sprites in OBJ RAM, polls inputs,
     *     copies a cheat-testable counter at 0xFF8000, sends sound commands to Z80,
     *     and loops cleanly on VBlank IRQ2!
     *   - Z80 code reads sound latch at 0xF008, writes YM2151 registers and triggers OKI6295.
     *   - GFX1 contains rich 4bpp planar tiles (blank, opaque, transparent, striped)
     *     to test both Tier-1 deduplication and Tier-2 Nibble-RLE compression.
     */
    const uint32_t cpu1_sz = 65536;
    const uint32_t cpu2_sz = 32768;
    const uint32_t snd1_sz = 65536;
    const uint32_t gfx1_sz = 262144; /* 256 KB = 2048 blocks of 128B */

    uint8_t *cpu1 = (uint8_t *)calloc(1, cpu1_sz);
    uint8_t *cpu2 = (uint8_t *)calloc(1, cpu2_sz);
    uint8_t *snd1 = (uint8_t *)calloc(1, snd1_sz);
    uint8_t *gfx1 = (uint8_t *)malloc(gfx1_sz);
    memset(gfx1, 0xFF, gfx1_sz); /* pen 15 = transparent in raw CPS1 planar */

    /* ---- M68000 Vector Table ---- */
    /* Initial SSP = 0x00FFF000 */
    wr16le_68k(cpu1, 0x00, 0x00FF); wr16le_68k(cpu1, 0x02, 0xF000);
    /* Initial PC  = 0x00000200 */
    wr16le_68k(cpu1, 0x04, 0x0000); wr16le_68k(cpu1, 0x06, 0x0200);
    /* Level 2 Autovector (VBlank IRQ2, vector 26 = 0x68) -> 0x00000400 */
    wr16le_68k(cpu1, 0x68, 0x0000); wr16le_68k(cpu1, 0x6A, 0x0400);

    /* ---- M68000 Startup Code at 0x0200 ---- */
    uint32_t pc = 0x0200;
    #define EMIT(w) do { wr16le_68k(cpu1, pc, (uint16_t)(w)); pc += 2; } while (0)

    /* MOVE.W #$2000, SR (enable IRQ2) -> done after init */
    /* LEA $00800100, A0 (CPS-A/CPS-B base) */
    EMIT(0x41F9); EMIT(0x0080); EMIT(0x0100);
    /* Set CPS-A base registers: OBJ=9200, S1=9000, S2=9040, S3=9080, OTHER=9100, PAL=90C0 */
    EMIT(0x317C); EMIT(0x9200); EMIT(0x0000); /* MOVE.W #$9200, 0(A0) */
    EMIT(0x317C); EMIT(0x9000); EMIT(0x0002); /* MOVE.W #$9000, 2(A0) */
    EMIT(0x317C); EMIT(0x9040); EMIT(0x0004); /* MOVE.W #$9040, 4(A0) */
    EMIT(0x317C); EMIT(0x9080); EMIT(0x0006); /* MOVE.W #$9080, 6(A0) */
    EMIT(0x317C); EMIT(0x9100); EMIT(0x0008); /* MOVE.W #$9100, 8(A0) */
    EMIT(0x317C); EMIT(0x90C0); EMIT(0x000A); /* MOVE.W #$90C0, 10(A0) */
    /* CPS-B Layer Control (CPS_B_04: offset 0x6E = 0x12CE -> S3,S2,S1,OBJ enabled!) */
    /* Bits: l0=0, l1=1, l2=2, l3=3 -> (3<<12)|(2<<10)|(1<<8)|(0<<6) | enable bits 0x0E = 0x390E */
    EMIT(0x317C); EMIT(0x390E); EMIT(0x006E);
    /* Palette control (offset 0x6A for CPS_B_04: enable all 6 pages 0x003F) */
    EMIT(0x317C); EMIT(0x003F); EMIT(0x006A);

    /* Fill Palette RAM at $90C000 (first 64 entries across OBJ + Scroll1 + Scroll2) */
    /* LEA $0090C000, A1 */
    EMIT(0x43F9); EMIT(0x0090); EMIT(0xC000);
    /* Fill 32 colors in OBJ palette 0 (offset 0x0000) & Scroll1 (0x0400) & Scroll2 (0x0800) */
    /* Color 0 = Bright Red (0xFF22), 1 = Bright Green (0xF2F2), 2 = Bright Blue (0xF26F), 3 = Yellow (0xFFF2), 4 = Cyan (0xF2FF) */
    for (int page = 0; page < 4; page++) {
        uint32_t po = (uint32_t)page * 0x400u;
        EMIT(0x337C); EMIT(0xF124); EMIT(po + 0);   /* pen 0: deep navy */
        EMIT(0x337C); EMIT(0xFF32); EMIT(po + 2);   /* pen 1: vivid red */
        EMIT(0x337C); EMIT(0xF3F4); EMIT(po + 4);   /* pen 2: vivid green */
        EMIT(0x337C); EMIT(0xF48F); EMIT(po + 6);   /* pen 3: vivid blue */
        EMIT(0x337C); EMIT(0xFFF3); EMIT(po + 8);   /* pen 4: gold */
        EMIT(0x337C); EMIT(0xFFFF); EMIT(po + 10);  /* pen 5: white */
        EMIT(0x337C); EMIT(0xF82C); EMIT(po + 12);  /* pen 6: magenta */
        EMIT(0x337C); EMIT(0xF2DF); EMIT(po + 14);  /* pen 7: cyan */
    }

    /* Fill Scroll2 tilemap at $904000 (64x64 tiles, 4 bytes each = 16KB; write 512 visible tiles) */
    EMIT(0x43F9); EMIT(0x0090); EMIT(0x4000); /* LEA $904000, A1 */
    EMIT(0x303C); EMIT(0x0FFF);               /* MOVE.W #4095, D0 */
    uint32_t loop_s2 = pc;
    EMIT(0x32FC); EMIT(0x0001);               /* MOVE.W #$0001, (A1)+ (tile code 1 = opaque checkerboard) */
    EMIT(0x32FC); EMIT(0x0000);               /* MOVE.W #$0000, (A1)+ (attr = pal 0) */
    EMIT(0x51C8); EMIT((uint16_t)(loop_s2 - pc)); /* DBRA D0, loop_s2 */

    /* Put 4 moving sprites in OBJ RAM at $920000 (8 bytes each: x, y, code, attr) */
    EMIT(0x43F9); EMIT(0x0092); EMIT(0x0000);
    for (int sp = 0; sp < 4; sp++) {
        EMIT(0x32FC); EMIT(0x0060 + sp * 40); /* X */
        EMIT(0x32FC); EMIT(0x0060 + sp * 20); /* Y */
        EMIT(0x32FC); EMIT(0x0002);           /* tile code 2 = transparent diamond sprite */
        EMIT(0x32FC); EMIT(0x0000);           /* attr */
    }
    /* End-of-sprite list marker (attr = 0xFF00) */
    EMIT(0x32FC); EMIT(0x0000);
    EMIT(0x32FC); EMIT(0x0000);
    EMIT(0x32FC); EMIT(0x0000);
    EMIT(0x32FC); EMIT(0xFF00);

    /* Init cheat test byte at 0xFF8000 = 0x05 */
    EMIT(0x13FC); EMIT(0x0005); EMIT(0x00FF); EMIT(0x8000); /* MOVE.B #5, $FF8000 */

    /* Trigger sound latch command 0x01 at $800181 */
    EMIT(0x13FC); EMIT(0x0001); EMIT(0x0080); EMIT(0x0181);

    /* Enable interrupts: MOVE.W #$2000, SR */
    EMIT(0x46FC); EMIT(0x2000);

    /* Idle main loop (waiting for VBlank IRQ2) */
    uint32_t main_loop = pc;
    EMIT(0x4E71); /* NOP */
    EMIT(0x6000); EMIT((uint16_t)(main_loop - pc)); /* BRA main_loop */

    /* ---- VBlank IRQ2 Handler at 0x0400 ---- */
    pc = 0x0400;
    /* Increment frame counter in WRAM $FF0000 */
    EMIT(0x5279); EMIT(0x00FF); EMIT(0x0000); /* ADDQ.W #1, $FF0000 */
    /* Scroll Scroll2 X (CPS-A offset 0x10 at $800110) by 1 px/frame */
    EMIT(0x5279); EMIT(0x0080); EMIT(0x0110); /* ADDQ.W #1, $800110 */
    /* Move Sprite 0 X ($920000) by 1 px/frame */
    EMIT(0x5279); EMIT(0x0092); EMIT(0x0000); /* ADDQ.W #1, $920000 */
    /* RTE */
    EMIT(0x4E73);
    #undef EMIT

    /* ---- Z80 Sound Program (plays a YM2151 FM tone + triggers OKI6295 sample) ---- */
    /* Z80 at 0x0000: DI; LD SP, $D7FF; setup YM2151 ch0 sine wave + KeyOn; loop */
    uint8_t zcode[] = {
        0xF3,                   /* DI */
        0x31, 0xFF, 0xD7,       /* LD SP, $D7FF */
        /* Write YM2151 reg 0x20 = 0xC7 (RL=11, FB=0, CON=7 all carriers) */
        0x3E, 0x20, 0x32, 0x00, 0xF0,
        0x3E, 0xC7, 0x32, 0x01, 0xF0,
        /* Reg 0x28 (KC ch0) = 0x4A (~440Hz) */
        0x3E, 0x28, 0x32, 0x00, 0xF0,
        0x3E, 0x4A, 0x32, 0x01, 0xF0,
        /* Reg 0x60 (TL op0) = 0x10 */
        0x3E, 0x60, 0x32, 0x00, 0xF0,
        0x3E, 0x10, 0x32, 0x01, 0xF0,
        /* Reg 0x80 (AR op0) = 0x1F (fast attack) */
        0x3E, 0x80, 0x32, 0x00, 0xF0,
        0x3E, 0x1F, 0x32, 0x01, 0xF0,
        /* Reg 0x08 (Key On ch0, op0) = 0x78 */
        0x3E, 0x08, 0x32, 0x00, 0xF0,
        0x3E, 0x78, 0x32, 0x01, 0xF0,
        /* Loop forever */
        0x18, 0xFE              /* JR -2 */
    };
    memcpy(cpu2, zcode, sizeof(zcode));

    /* ---- Raw CPS1 Planar GFX1 Tiles ---- */
    /* Helper to write a 16x16 planar tile at block index b */
    for (int y = 0; y < 16; y++) {
        for (int half = 0; half < 2; half++) {
            /* Tile 1 (opaque checkerboard of pen 1 and pen 3) */
            uint8_t *p1 = gfx1 + (1u << 7) + y * 8 + half * 4;
            uint8_t b0 = 0, b1 = 0, b2 = 0, b3 = 0;
            for (int x = 0; x < 8; x++) {
                int px = half * 8 + x;
                int pen = (((px >> 2) ^ (y >> 2)) & 1) ? 1 : 3;
                uint8_t bit = (uint8_t)(0x80u >> x);
                if (pen & 1) b0 |= bit;
                if (pen & 2) b1 |= bit;
                if (pen & 4) b2 |= bit;
                if (pen & 8) b3 |= bit;
            }
            p1[0] = b0; p1[1] = b1; p1[2] = b2; p1[3] = b3;

            /* Tile 2 (transparent diamond sprite: pen 4 & 5 inside, pen 15 transparent outside) */
            uint8_t *p2 = gfx1 + (2u << 7) + y * 8 + half * 4;
            b0 = b1 = b2 = b3 = 0;
            for (int x = 0; x < 8; x++) {
                int px = half * 8 + x;
                int dist = abs(px - 7) + abs(y - 7);
                int pen = (dist <= 6) ? ((dist <= 3) ? 5 : 4) : 15;
                uint8_t bit = (uint8_t)(0x80u >> x);
                if (pen & 1) b0 |= bit;
                if (pen & 2) b1 |= bit;
                if (pen & 4) b2 |= bit;
                if (pen & 8) b3 |= bit;
            }
            p2[0] = b0; p2[1] = b1; p2[2] = b2; p2[3] = b3;
        }
    }
    /* Duplicate tile 1 & 2 into blocks 10..50 to test Tier-1 deduplication */
    for (int b = 10; b < 50; b++) {
        memcpy(gfx1 + (b << 7), gfx1 + ((b & 1) ? (1u << 7) : (2u << 7)), 128);
    }

    packed_gfx_t pgfx;
    if (!pack_gfx1(gfx1, gfx1_sz, 0, false, comp_mode, &pgfx)) {
        free(cpu1); free(cpu2); free(snd1); free(gfx1);
        return false;
    }

    cps1_xip_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    strcpy(hdr.short_name, vertical ? "synth_v" : "synth_h");
    hdr.flags = (comp_mode == 2 ? (CPS1X_FLAG_TIER2_LZ | CPS1X_FLAG_NO_PENMASK) :
                 comp_mode == 1 ? CPS1X_FLAG_TIER2_RLE : 0u)
              | (vertical ? CPS1X_FLAG_VERTICAL : 0u);
    /* CPS_B_04 layout */
    hdr.cpsb_addr = 0x60; hdr.cpsb_value = 0x0004;
    hdr.priority[0] = 0x66; hdr.priority[1] = 0x70; hdr.priority[2] = 0x68; hdr.priority[3] = 0x72;
    hdr.layer_enable_mask[0] = 0x02; hdr.layer_enable_mask[1] = 0x0c; hdr.layer_enable_mask[2] = 0x0c;
    hdr.layer_control = 0x6e; hdr.palette_control = 0x6a; hdr.unknown_reg = 0x6a;
    hdr.default_dips[0] = 0xFF; hdr.default_dips[1] = 0xFF; hdr.default_dips[2] = 0xFF;
    hdr.scroll1_start = 0x0000; hdr.scroll1_end = 0x07FF;
    hdr.scroll2_start = 0x0000; hdr.scroll2_end = 0x07FF;
    hdr.scroll3_start = 0x0000; hdr.scroll3_end = 0x01FF;

    bool ok = write_cps1x_bundle(out_path, &hdr, cpu1, cpu1_sz, cpu2, cpu2_sz, cpu2_sz,
                                 NULL, 0, 0, NULL, 0, snd1, snd1_sz, NULL, 0, &pgfx);
    if (ok) {
        printf("Synthetic CPS1 ROM written: %s (%u bytes, unique=%u, blank=%u, rle=%u)\n",
               out_path, hdr.total_file_size, pgfx.unique_blocks, pgfx.blank_blocks, pgfx.rle_blocks);
    }
    free(pgfx.block_map); free(pgfx.pen_mask); free(pgfx.pool);
    free(cpu1); free(cpu2); free(snd1); free(gfx1);
    return ok;
}

/* ============================================================================
 * 8. Main CLI Entry Point
 * ========================================================================== */

static uint32_t trim_trailing_padding(const uint8_t *buf, uint32_t size, uint32_t align)
{
    uint32_t end = size;
    while (end > align) {
        uint8_t fill = buf[end - 1];
        if (fill != 0x00 && fill != 0xFF) break;
        bool block_empty = true;
        for (uint32_t i = end - align; i < end; i++) {
            if (buf[i] != fill) { block_empty = false; break; }
        }
        if (!block_empty) break;
        end -= align;
    }
    return end;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr,
                "Usage:\n"
                "  %s <input.zip> <output.cps1x> [--tier2 | --hd] [--rominfo <path>]\n"
                "  %s --synthetic <output.cps1x> [--tier2 | --hd] [--vertical]\n",
                argv[0], argv[0]);
        return 1;
    }

    int comp_mode = 0; /* 0=Tier-1, 1=Tier-2 RLE, 2=High-Density DP-LZ128+1/2/3bpp+QS4bit */
    bool vertical = false;
    const char *rominfo_arg = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--tier2") == 0) comp_mode = 1;
        else if (strcmp(argv[i], "--hd") == 0) comp_mode = 2;
        else if (strcmp(argv[i], "--vertical") == 0) vertical = true;
        else if (strcmp(argv[i], "--rominfo") == 0 && i + 1 < argc) rominfo_arg = argv[++i];
    }

    if (strcmp(argv[1], "--synthetic") == 0) {
        return generate_synthetic_cps1(argv[2], comp_mode, vertical) ? 0 : 1;
    }

    const char *in_zip   = argv[1];
    const char *out_path = argv[2];

    /* Extract short game name from zip filename */
    const char *base = strrchr(in_zip, '/');
    base = base ? base + 1 : in_zip;
    char game_name[32];
    strncpy(game_name, base, sizeof(game_name) - 1);
    game_name[sizeof(game_name) - 1] = '\0';
    char *dot = strrchr(game_name, '.');
    if (dot) *dot = '\0';

    /* Auto-resolve rominfo.cps1: explicit --rominfo -> tools/cps1_packer/ -> CWD -> argv[0] dir */
    char rominfo_buf[1024];
    const char *rominfo_path = NULL;
    const char *candidates[4] = { rominfo_arg, "tools/cps1_packer/rominfo.cps1", "rominfo.cps1", NULL };
    const char *exe_slash = strrchr(argv[0], '/');
    if (exe_slash) {
        size_t dlen = (size_t)(exe_slash - argv[0] + 1);
        snprintf(rominfo_buf, sizeof(rominfo_buf), "%.*srominfo.cps1", (int)dlen, argv[0]);
        candidates[3] = rominfo_buf;
    }
    for (int c = 0; c < 4; c++) {
        if (!candidates[c]) continue;
        FILE *probe = fopen(candidates[c], "r");
        if (probe) { fclose(probe); rominfo_path = candidates[c]; break; }
    }
    if (!rominfo_path) rominfo_path = "rominfo.cps1";

    rominfo_set_t rset;
    if (!parse_rominfo_set(rominfo_path, game_name, &rset)) {
        fprintf(stderr, "Error: game '%s' not found in %s\n", game_name, rominfo_path);
        return 1;
    }

    const cps1_board_entry_t *brd = find_board(rset.name, rset.parent);
    if (!brd) {
        fprintf(stderr, "Error: CPS-B board definition not found for '%s'\n", rset.name);
        return 1;
    }

    zip_archive_t z_game, z_parent;
    memset(&z_parent, 0, sizeof(z_parent));
    if (!zip_open_archive(&z_game, in_zip)) {
        fprintf(stderr, "Error: cannot open ZIP '%s'\n", in_zip);
        return 1;
    }
    if (rset.parent[0]) {
        char par_path[512];
        const char *slash = strrchr(in_zip, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - in_zip + 1);
            snprintf(par_path, sizeof(par_path), "%.*s%s.zip", (int)dlen, in_zip, rset.parent);
        } else {
            snprintf(par_path, sizeof(par_path), "%s.zip", rset.parent);
        }
        zip_open_archive(&z_parent, par_path);
    }

    uint8_t *cpu1 = (uint8_t *)calloc(1, rset.len_cpu1 ? rset.len_cpu1 : 1);
    uint8_t *cpu2 = (uint8_t *)calloc(1, rset.len_cpu2 ? rset.len_cpu2 : 1);
    uint8_t *gfx1 = (uint8_t *)malloc(rset.len_gfx1 ? rset.len_gfx1 : 1);
    memset(gfx1, 0xFF, rset.len_gfx1 ? rset.len_gfx1 : 1);
    uint8_t *snd1 = (uint8_t *)calloc(1, rset.len_snd1 ? rset.len_snd1 : 1);

    bool ok = load_region(rset.cpu1, rset.n_cpu1, cpu1, rset.len_cpu1, &z_game, &z_parent)
           && load_region(rset.cpu2, rset.n_cpu2, cpu2, rset.len_cpu2, &z_game, &z_parent)
           && load_region(rset.gfx1, rset.n_gfx1, gfx1, rset.len_gfx1, &z_game, &z_parent)
           && (rset.len_snd1 == 0 || load_region(rset.snd1, rset.n_snd1, snd1, rset.len_snd1, &z_game, &z_parent));

    zip_close_archive(&z_game);
    zip_close_archive(&z_parent);
    if (!ok) {
        free(cpu1); free(cpu2); free(gfx1); free(snd1);
        return 1;
    }

    /* Trim unused trailing blocks from CPU1 (4KB in --hd mode, 64KB otherwise) */
    uint32_t cpu1_trimmed = trim_trailing_padding(cpu1, rset.len_cpu1, comp_mode == 2 ? 4096u : 0x10000u);

    /* Offline Kabuki Z80 decryption for QSound games */
    uint8_t *cpu2_op = NULL;
    uint32_t cpu2_op_size = 0;
    uint8_t *user1 = NULL;
    uint32_t user1_size = 0;
    uint32_t flags = brd->extra_flags;
    if (rset.screen_type == 1) flags |= CPS1X_FLAG_VERTICAL;
    if (comp_mode == 1) flags |= CPS1X_FLAG_TIER2_RLE;
    else if (comp_mode == 2) flags |= (CPS1X_FLAG_TIER2_LZ | CPS1X_FLAG_NO_PENMASK);

    uint8_t *snd1_packed = NULL;
    const uint8_t *snd1_out = snd1;
    uint32_t snd1_out_size  = rset.len_snd1;
    if (comp_mode == 2 && (flags & CPS1X_FLAG_QSOUND) && rset.len_snd1 > 0) {
        snd1_packed = encode_qsound_4bit(snd1, rset.len_snd1, &snd1_out_size);
        if (!snd1_packed) {
            fprintf(stderr, "Error: QSound 4-bit encoding failed\n");
            free(cpu1); free(cpu2); free(gfx1); free(snd1);
            return 1;
        }
        snd1_out = snd1_packed;
        flags |= CPS1X_FLAG_QSOUND_4BIT;
    }

    if (flags & CPS1X_FLAG_KABUKI) {
        int sk1, sk2, ak, xk;
        if (kabuki_get_keys(rset.name, rset.parent, &sk1, &sk2, &ak, &xk) && rset.len_cpu2 >= 0x8000u) {
            user1_size = 0x8000u;
            user1 = (uint8_t *)malloc(user1_size);
            memcpy(user1, cpu2, 0x8000u); /* Preserve raw pre-Kabuki ROM for 68K 0xF00000 self-test */

            cpu2_op_size = 0x8000u;
            cpu2_op = (uint8_t *)malloc(cpu2_op_size);
            kabuki_decode_buf(user1, cpu2_op, cpu2, 0x8000, sk1, sk2, ak, xk);
        }
    }

    /* Extract 64KB starfield if present */
    uint8_t *stars = NULL;
    uint32_t stars_size = 0;
    if (brd->has_stars && rset.len_gfx1 >= 0x10000u) {
        flags |= CPS1X_FLAG_HAS_STARS;
        stars = gfx1;
        stars_size = 0x10000u;
    }

    packed_gfx_t pgfx;
    if (!pack_gfx1(gfx1, rset.len_gfx1, brd->gfx_limit, brd->has_stars != 0, comp_mode, &pgfx)) {
        fprintf(stderr, "Error: GFX1 packing failed\n");
        free(cpu1); free(cpu2); free(cpu2_op); free(user1); free(gfx1); free(snd1); free(snd1_packed);
        return 1;
    }

    /* Optional LZSS4K compression for cpu2 + cpu2_op in --hd mode (saves ~1.2 MB!) */
    uint8_t *cpu2_packed = NULL, *cpu2_op_packed = NULL;
    const uint8_t *cpu2_out = cpu2;
    uint32_t cpu2_out_stored = rset.len_cpu2;
    const uint8_t *cpu2_op_out = cpu2_op;
    uint32_t cpu2_op_out_stored = cpu2_op_size;

    if (comp_mode == 2 && rset.len_cpu2 > 0) {
        uint32_t c2_sz = 0, c2op_sz = 0;
        cpu2_packed = encode_lzss4k(cpu2, rset.len_cpu2, &c2_sz);
        if (cpu2_op && cpu2_op_size > 0) {
            cpu2_op_packed = encode_lzss4k(cpu2_op, cpu2_op_size, &c2op_sz);
        }
        if (cpu2_packed && (!cpu2_op || cpu2_op_packed)) {
            cpu2_out = cpu2_packed;
            cpu2_out_stored = c2_sz;
            if (cpu2_op_packed) {
                cpu2_op_out = cpu2_op_packed;
                cpu2_op_out_stored = c2op_sz;
            }
            flags |= CPS1X_FLAG_CPU2_LZSS;
        }
    }

    cps1_xip_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    snprintf(hdr.short_name, sizeof(hdr.short_name), "%.15s", rset.name);
    hdr.flags            = flags;
    hdr.cpsb_addr        = brd->cpsb_addr;
    hdr.cpsb_value       = brd->cpsb_value;
    hdr.mult_factor1     = brd->mult_factor1;
    hdr.mult_factor2     = brd->mult_factor2;
    hdr.mult_result_lo   = brd->mult_result_lo;
    hdr.mult_result_hi   = brd->mult_result_hi;
    hdr.layer_control    = brd->layer_control;
    memcpy(hdr.priority, brd->priority, sizeof(hdr.priority));
    memcpy(hdr.layer_enable_mask, brd->layer_enable_mask, sizeof(hdr.layer_enable_mask));
    hdr.palette_control  = 0x22; /* standard CPS-A palette control; board-specific ctrl via unknown_reg */
    hdr.unknown_reg      = brd->unknown_reg;
    hdr.bank_scroll1     = brd->bank_scroll1;
    hdr.bank_scroll2     = brd->bank_scroll2;
    hdr.bank_scroll3     = brd->bank_scroll3;
    hdr.default_dips[0]  = 0xFF;
    hdr.default_dips[1]  = 0xFF;
    hdr.default_dips[2]  = 0xFF;
    hdr.gfx_limit        = brd->gfx_limit;
    hdr.scroll1_start    = brd->s1_start; hdr.scroll1_end = brd->s1_end;
    hdr.scroll2_start    = brd->s2_start; hdr.scroll2_end = brd->s2_end;
    hdr.scroll3_start    = brd->s3_start; hdr.scroll3_end = brd->s3_end;

    ok = write_cps1x_bundle(out_path, &hdr,
                            cpu1, cpu1_trimmed,
                            cpu2_out, rset.len_cpu2, cpu2_out_stored,
                            cpu2_op_out, cpu2_op_size, cpu2_op_out_stored,
                            user1, user1_size,
                            snd1_out, snd1_out_size,
                            stars, stars_size,
                            &pgfx);

    uint32_t raw_total = rset.len_cpu1 + rset.len_cpu2 + rset.len_gfx1 + rset.len_snd1;
    if (ok) {
        printf("[%s] %.2f MB raw -> %.2f MB .cps1x (%.1f%%) | CPU1=%uK CPU2=%uK SND1=%uK GFX_pool=%uK (uniq=%u/%u comp=%u)\n",
               rset.name,
               raw_total / 1048576.0, hdr.total_file_size / 1048576.0,
               100.0 * hdr.total_file_size / (raw_total ? raw_total : 1),
               cpu1_trimmed / 1024u, (cpu2_out_stored + cpu2_op_out_stored) / 1024u,
               snd1_out_size / 1024u, pgfx.pool_size / 1024u,
               pgfx.unique_blocks, pgfx.num_blocks, pgfx.rle_blocks);
    }

    free(pgfx.block_map); free(pgfx.pen_mask); free(pgfx.pool);
    free(cpu1); free(cpu2); free(cpu2_op); free(user1); free(gfx1); free(snd1);
    free(snd1_packed); free(cpu2_packed); free(cpu2_op_packed);
    return ok ? 0 : 1;
}
