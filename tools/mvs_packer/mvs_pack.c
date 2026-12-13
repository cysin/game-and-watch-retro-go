/*
 * mvs_pack — Offline Neo Geo MVS ROM & Shared BIOS Packer for Game & Watch Zelda (64MB OSPI XIP)
 *
 * Usage:
 *   mvs_pack --bios <neogeo_or_game.zip> <out_mvs_bios.bin> [--bios-rom uni-bios_3_2.rom]
 *   mvs_pack <game.zip> <out.mvsx> [--rominfo <rominfo.mvs>] [--name <short>] [--tier1|--tier2]
 *
 * Key offline transforms:
 *   - Shared BIOS ("MVSB", ~0.29 MB): 128KB uni-bios_3_2 + 64KB 000-lo + 64KB sm1 + dedup SFIX
 *   - P-ROM: applies ROM_CONTINUE / SWAPP (mslug) in native 16-bit LE order + tail trim
 *   - C-ROM: applies ROMX interleaving / SWAPC (sengoku2), decodes 4bpp planar -> linear chunky
 *            (128 B/tile, pen 0 transparent), deduplicates, tags BLANK/OPAQUE/TRANS, and applies
 *            Tier-2 lossless DP-LZ128 + 1/2/3bpp compression with mandatory round-trip verify!
 *   - S-ROM: decodes 8x8 fix layer -> linear 4bpp (32 B/tile, low-nibble-first) + dedup
 *   - M1 Z80 ROM: strips NJEMU 0x10000 sm1 prefix, optional LZSS4K compression for AXI SRAM unpack
 *   - V-ROM: concatenates V1/V2/... + tail trim (records pad byte for out-of-range ADPCM safety)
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

#include "mvs_xip_format.h"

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
static uint32_t align4(uint32_t v) { return (v + 3u) & ~3u; }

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

    uint8_t *cd = (uint8_t *)malloc(cd_size ? cd_size : 1);
    if (!cd) { fclose(za->fp); za->fp = NULL; return false; }
    fseek(za->fp, (long)cd_off, SEEK_SET);
    if (cd_size && fread(cd, 1, cd_size, za->fp) != cd_size) {
        free(cd); fclose(za->fp); za->fp = NULL; return false;
    }

    za->entries = (zip_entry_t *)calloc(total_entries ? total_entries : 1, sizeof(zip_entry_t));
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
        zs.next_in   = comp;
        zs.avail_in  = e->comp_size;
        zs.next_out  = out;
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
    if (name && name[0]) {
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
    }
    return NULL;
}

/* ============================================================================
 * 2. Tier-2 DP-LZ128 + 1/2/3bpp Tile Encoder & LZSS4K Encoder
 * ========================================================================== */

static size_t lz_dp_encode_n(const uint8_t *in, int n, uint8_t *out)
{
    int dp[129];
    uint8_t choice_type[129];
    uint8_t choice_len[129];
    uint8_t choice_dist[129];

    for (int i = 0; i <= n; i++) dp[i] = 1000000;
    dp[n] = 0;

    for (int i = n - 1; i >= 0; i--) {
        int best_c = 1000000;
        uint8_t bt = 2, bl = 1, bd = 0;

        int max_lit = n - i; if (max_lit > 64) max_lit = 64;
        for (int k = 1; k <= max_lit; k++) {
            int c = 1 + k + dp[i + k];
            if (c < best_c) { best_c = c; bt = 2; bl = (uint8_t)k; bd = 0; }
        }
        int z = 0;
        while (i + z < n && in[i + z] == 0 && z < 64) {
            z++;
            int c = 1 + dp[i + z];
            if (c < best_c) { best_c = c; bt = 1; bl = (uint8_t)z; bd = 0; }
        }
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
        if (lz_l < 32 && 2 + lz_l < best_len) {
            cand[0] = 0xf9u;
            cand[1] = (uint8_t)(pal[0] | (pal[1] << 4));
            memcpy(cand + 2, lz_tmp, lz_l);
            best_len = 2 + lz_l;
            memcpy(best_buf, cand, best_len);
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
        if (lz_l < 64 && 3 + lz_l < best_len) {
            cand[0] = 0xfbu;
            cand[1] = (uint8_t)(pal[0] | (pal[1] << 4));
            cand[2] = (uint8_t)(pal[2] | (pal[3] << 4));
            memcpy(cand + 3, lz_tmp, lz_l);
            best_len = 3 + lz_l;
            memcpy(best_buf, cand, best_len);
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
        if (lz_l < 96 && 5 + lz_l < best_len) {
            cand[0] = 0xfdu;
            cand[1] = (uint8_t)(pal[0] | (pal[1] << 4));
            cand[2] = (uint8_t)(pal[2] | (pal[3] << 4));
            cand[3] = (uint8_t)(pal[4] | (pal[5] << 4));
            cand[4] = (uint8_t)(pal[6] | (pal[7] << 4));
            memcpy(cand + 5, lz_tmp, lz_l);
            best_len = 5 + lz_l;
            memcpy(best_buf, cand, best_len);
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

    uint8_t *verify = (uint8_t *)malloc(len ? len : 1u);
    if (!verify) { free(out); return NULL; }
    mvs_lzss4k_decode(out, verify, len);
    if (memcmp(verify, in, len) != 0) {
        fprintf(stderr, "FATAL: LZSS4K round-trip mismatch!\n");
        free(verify); free(out); return NULL;
    }
    free(verify);
    *out_len = o;
    return out;
}

/* ============================================================================
 * 3. Neo Geo Tile Decoders & Deduplicators (S-ROM 8x8 & C-ROM 16x16)
 * ========================================================================== */

static uint64_t fnv1a(const uint8_t *b, uint32_t len)
{
    uint64_t h = 14695981039346656037ULL;
    for (uint32_t i = 0; i < len; i++) {
        h ^= b[i];
        h *= 1099511628211ULL;
    }
    return h;
}

typedef struct {
    uint32_t  num_tiles;
    uint32_t *map;
    uint8_t  *pool;
    uint32_t  pool_size;
    uint32_t  unique_tiles;
    uint32_t  blank_tiles;
    uint32_t  opaque_tiles;
    uint32_t  comp_tiles;
} packed_tiles_t;

/*
 * Decode raw Neo Geo S-ROM / SFIX 32-byte 8x8 tile -> linear 4bpp 32 bytes:
 *   Row y (0..7) occupies bytes [y*4 .. y*4+3], little-endian uint32_t:
 *   pixel 0 = low nibble of byte 0, pixel 1 = high nibble of byte 0, ..., pixel 7 = high nibble of byte 3.
 *   (Matches FBNeo NeoTextDecodeTile without nibble-swap so pixel x=0..7 is (dw >> (x*4)) & 0xF!)
 */
static void decode_srom_tile(const uint8_t raw[32], uint8_t dst[32])
{
    for (int y = 0; y < 8; y++) {
        dst[y * 4 + 0] = raw[16 + y];
        dst[y * 4 + 1] = raw[24 + y];
        dst[y * 4 + 2] = raw[ 0 + y];
        dst[y * 4 + 3] = raw[ 8 + y];
    }
}

/*
 * Decode raw interleaved Neo Geo C-ROM 128-byte 16x16 tile -> linear 4bpp 128 bytes:
 *   Matches FBNeo NeoDecodeSprites:
 *     Left  8px (x=0..7):  bytes [64 + y*4 .. 67 + y*4] -> dst[y*8 + 0..3]
 *     Right 8px (x=8..15): bytes [ 0 + y*4 ..  3 + y*4] -> dst[y*8 + 4..7]
 *   Bitplane order within each 4-byte group: [0]=b0, [2]=b1, [1]=b2, [3]=b3.
 *   Pixel x=0 is bit 0 (low nibble of byte 0), x=7 is bit 7 (high nibble of byte 3).
 */
static void decode_crom_tile(const uint8_t raw[128], uint8_t dst[128])
{
    for (int y = 0; y < 16; y++) {
        uint32_t w0 = 0, w1 = 0;
        const uint8_t *lp = raw + 64 + (y << 2);
        const uint8_t *rp = raw +  0 + (y << 2);
        for (int x = 0; x < 8; x++) {
            uint32_t ml = (((lp[3] >> x) & 1u) << 3) |
                          (((lp[1] >> x) & 1u) << 2) |
                          (((lp[2] >> x) & 1u) << 1) |
                          (((lp[0] >> x) & 1u) << 0);
            w0 |= ml << (x << 2);

            uint32_t mr = (((rp[3] >> x) & 1u) << 3) |
                          (((rp[1] >> x) & 1u) << 2) |
                          (((rp[2] >> x) & 1u) << 1) |
                          (((rp[0] >> x) & 1u) << 0);
            w1 |= mr << (x << 2);
        }
        uint8_t *row = dst + (y << 3);
        row[0] = (uint8_t)(w0 & 0xffu);
        row[1] = (uint8_t)((w0 >> 8) & 0xffu);
        row[2] = (uint8_t)((w0 >> 16) & 0xffu);
        row[3] = (uint8_t)((w0 >> 24) & 0xffu);
        row[4] = (uint8_t)(w1 & 0xffu);
        row[5] = (uint8_t)((w1 >> 8) & 0xffu);
        row[6] = (uint8_t)((w1 >> 16) & 0xffu);
        row[7] = (uint8_t)((w1 >> 24) & 0xffu);
    }
}

typedef struct {
    uint64_t hash;
    uint32_t pool_offset;
    uint8_t  raw[32];
    int      next;
} dedup32_node_t;

static bool pack_srom_tiles(const uint8_t *raw_srom, uint32_t raw_size, packed_tiles_t *out)
{
    memset(out, 0, sizeof(*out));
    uint32_t n = raw_size >> 5;
    out->num_tiles = n;
    out->map = (uint32_t *)calloc(n ? n : 1, sizeof(uint32_t));
    uint32_t pool_cap = raw_size + 4096u;
    out->pool = (uint8_t *)malloc(pool_cap);
    if (!out->map || !out->pool) return false;

    const int HT_SIZE = 16384;
    int *ht = (int *)malloc((size_t)HT_SIZE * sizeof(int));
    for (int i = 0; i < HT_SIZE; i++) ht[i] = -1;
    dedup32_node_t *nodes = (dedup32_node_t *)malloc((size_t)(n ? n : 1) * sizeof(dedup32_node_t));
    uint32_t node_cnt = 0;

    for (uint32_t t = 0; t < n; t++) {
        uint8_t dec[32];
        decode_srom_tile(raw_srom + (t << 5), dec);

        uint32_t trans = 0;
        for (int i = 0; i < 32; i++) {
            if ((dec[i] & 0x0fu) == 0) trans++;
            if ((dec[i] >> 4)    == 0) trans++;
        }
        if (trans == 64u) {
            out->map[t] = MVS_MAP_MAKE(MVS_TILE_BLANK, 0, 0);
            out->blank_tiles++;
            continue;
        }
        uint32_t attr = (trans == 0u) ? MVS_TILE_OPAQUE : MVS_TILE_TRANS;
        if (attr == MVS_TILE_OPAQUE) out->opaque_tiles++;

        uint64_t h = fnv1a(dec, 32);
        int bucket = (int)(h & (HT_SIZE - 1));
        int found = -1;
        for (int idx = ht[bucket]; idx >= 0; idx = nodes[idx].next) {
            if (nodes[idx].hash == h && memcmp(nodes[idx].raw, dec, 32) == 0) {
                found = idx;
                break;
            }
        }
        if (found >= 0) {
            out->map[t] = MVS_MAP_MAKE(attr, 0, nodes[found].pool_offset);
        } else {
            out->pool_size = align4(out->pool_size);
            if (out->pool_size + 32u > pool_cap) {
                pool_cap = pool_cap * 2u + 4096u;
                out->pool = (uint8_t *)realloc(out->pool, pool_cap);
            }
            uint32_t off = out->pool_size;
            memcpy(out->pool + off, dec, 32);
            out->pool_size += 32u;

            dedup32_node_t *nd = &nodes[node_cnt];
            nd->hash        = h;
            nd->pool_offset = off;
            memcpy(nd->raw, dec, 32);
            nd->next        = ht[bucket];
            ht[bucket]      = (int)node_cnt;
            node_cnt++;
            out->unique_tiles++;
            out->map[t] = MVS_MAP_MAKE(attr, 0, off);
        }
    }

    free(ht);
    free(nodes);
    return true;
}

typedef struct {
    uint64_t hash;
    uint32_t pool_offset;
    uint8_t  raw[128];
    uint8_t  is_comp;
    int      next;
} dedup128_node_t;

static bool pack_crom_tiles(const uint8_t *raw_crom, uint32_t raw_size, bool tier2_lz, packed_tiles_t *out)
{
    memset(out, 0, sizeof(*out));
    uint32_t n = raw_size >> 7;
    out->num_tiles = n;
    out->map = (uint32_t *)calloc(n ? n : 1, sizeof(uint32_t));
    uint32_t pool_cap = raw_size + 4096u;
    out->pool = (uint8_t *)malloc(pool_cap);
    if (!out->map || !out->pool) return false;

    const int HT_SIZE = 131072;
    int *ht = (int *)malloc((size_t)HT_SIZE * sizeof(int));
    for (int i = 0; i < HT_SIZE; i++) ht[i] = -1;
    dedup128_node_t *nodes = (dedup128_node_t *)malloc((size_t)(n ? n : 1) * sizeof(dedup128_node_t));
    uint32_t node_cnt = 0;

    for (uint32_t t = 0; t < n; t++) {
        uint8_t dec[128];
        decode_crom_tile(raw_crom + (t << 7), dec);

        uint32_t trans = 0;
        for (int i = 0; i < 128; i++) {
            if ((dec[i] & 0x0fu) == 0) trans++;
            if ((dec[i] >> 4)    == 0) trans++;
        }
        if (trans == 256u) {
            out->map[t] = MVS_MAP_MAKE(MVS_TILE_BLANK, 0, 0);
            out->blank_tiles++;
            continue;
        }
        uint32_t attr = (trans == 0u) ? MVS_TILE_OPAQUE : MVS_TILE_TRANS;
        if (attr == MVS_TILE_OPAQUE) out->opaque_tiles++;

        uint64_t h = fnv1a(dec, 128);
        int bucket = (int)(h & (HT_SIZE - 1));
        int found = -1;
        for (int idx = ht[bucket]; idx >= 0; idx = nodes[idx].next) {
            if (nodes[idx].hash == h && memcmp(nodes[idx].raw, dec, 128) == 0) {
                found = idx;
                break;
            }
        }
        if (found >= 0) {
            out->map[t] = MVS_MAP_MAKE(attr, nodes[found].is_comp, nodes[found].pool_offset);
        } else {
            uint8_t comp_buf[256];
            uint8_t is_comp = 0;
            const uint8_t *store_ptr = dec;
            uint32_t store_len = 128u;

            if (tier2_lz) {
                size_t clen = hd_encode_block128(dec, comp_buf);
                if (clen < 128u) {
                    uint8_t verify[128];
                    mvs_lz_decode_block128(comp_buf, verify);
                    if (memcmp(verify, dec, 128) != 0) {
                        fprintf(stderr, "FATAL: MVS Tier-2 DP-LZ128 round-trip mismatch at tile %u!\n", t);
                        free(ht); free(nodes);
                        return false;
                    }
                    is_comp   = 1;
                    store_ptr = comp_buf;
                    store_len = (uint32_t)clen;
                    out->comp_tiles++;
                }
            }
            if (!is_comp) {
                /* Keep uncompressed 128-byte blocks 4-byte aligned for direct uint32_t XIP reads! */
                out->pool_size = align4(out->pool_size);
            }
            if (out->pool_size + store_len + 4u > pool_cap) {
                pool_cap = pool_cap * 2u + store_len + 4096u;
                out->pool = (uint8_t *)realloc(out->pool, pool_cap);
            }
            uint32_t off = out->pool_size;
            memcpy(out->pool + off, store_ptr, store_len);
            out->pool_size += store_len;

            dedup128_node_t *nd = &nodes[node_cnt];
            nd->hash        = h;
            nd->pool_offset = off;
            nd->is_comp     = is_comp;
            memcpy(nd->raw, dec, 128);
            nd->next        = ht[bucket];
            ht[bucket]      = (int)node_cnt;
            node_cnt++;
            out->unique_tiles++;
            out->map[t] = MVS_MAP_MAKE(attr, is_comp, off);
        }
    }

    free(ht);
    free(nodes);
    return true;
}

/* ============================================================================
 * 4. NJEMU rominfo.mvs Parser & Region Loader (handles ROM, ROMX, ROM_CONTINUE)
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
    uint32_t  len_cpu1, len_cpu2, len_gfx2, len_gfx3, len_snd1, len_snd2;
    rom_def_t cpu1[MAX_ROMS_PER_REGION]; int n_cpu1;
    rom_def_t cpu2[MAX_ROMS_PER_REGION]; int n_cpu2;
    rom_def_t gfx2[MAX_ROMS_PER_REGION]; int n_gfx2;
    rom_def_t gfx3[MAX_ROMS_PER_REGION]; int n_gfx3;
    rom_def_t snd1[MAX_ROMS_PER_REGION]; int n_snd1;
    rom_def_t snd2[MAX_ROMS_PER_REGION]; int n_snd2;
} mvs_rominfo_set_t;

static bool parse_rominfo_mvs(const char *rominfo_path, const char *game_name, mvs_rominfo_set_t *out)
{
    memset(out, 0, sizeof(*out));
    FILE *fp = fopen(rominfo_path, "r");
    if (!fp) return false;

    char line[512];
    bool in_set = false;
    int cur_reg = 0; /* 1=CPU1, 2=CPU2, 3=GFX2(S), 4=GFX3(C), 5=SOUND1(V), 6=SOUND2(VB) */

    while (fgets(line, sizeof(line), fp)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '\0' || *s == '\r' || *s == '\n' || (s[0] == '/' && s[1] == '/')) continue;

        if (!in_set) {
            if (strncmp(s, "FILENAME(", 9) == 0) {
                char nm[32] = {0}, par[32] = {0};
                if (sscanf(s + 9, " %31[^, ] , %31[^, ]", nm, par) >= 2) {
                    if (strcasecmp(nm, game_name) == 0) {
                        strcpy(out->name, nm);
                        if (strcasecmp(par, "neogeo") != 0) strcpy(out->parent, par);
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
                else if (strcmp(rname, "GFX2") == 0)   { cur_reg = 3; out->len_gfx2 = rlen; }
                else if (strcmp(rname, "GFX3") == 0)   { cur_reg = 4; out->len_gfx3 = rlen; }
                else if (strcmp(rname, "SOUND1") == 0) { cur_reg = 5; out->len_snd1 = rlen; }
                else if (strcmp(rname, "SOUND2") == 0) { cur_reg = 6; out->len_snd2 = rlen; }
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
            if (type == 1) {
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
            else if (cur_reg == 3) { arr = out->gfx2; cnt = &out->n_gfx2; }
            else if (cur_reg == 4) { arr = out->gfx3; cnt = &out->n_gfx3; }
            else if (cur_reg == 5) { arr = out->snd1; cnt = &out->n_snd1; }
            else if (cur_reg == 6) { arr = out->snd2; cnt = &out->n_snd2; }
            if (arr && *cnt < MAX_ROMS_PER_REGION) arr[(*cnt)++] = d;
        }
    }
    fclose(fp);
    return false;
}

/* Built-in fallback definitions for mslug & sengoku2 (if rominfo.mvs is unavailable) */
static bool builtin_rominfo_mvs(const char *game_name, mvs_rominfo_set_t *out)
{
    memset(out, 0, sizeof(*out));
    if (strcasecmp(game_name, "mslug") == 0) {
        strcpy(out->name, "mslug");
        out->len_cpu1 = 0x200000;
        out->cpu1[0] = (rom_def_t){ 0, "201-p1.p1", 0x100000, 0x100000, 0x08d8daa5, 0, 0 };
        out->cpu1[1] = (rom_def_t){ 1, "",          0x000000, 0x100000, 0x00000000, 0, 0 };
        out->n_cpu1 = 2;
        out->len_gfx2 = 0x20000;
        out->gfx2[0] = (rom_def_t){ 0, "201-s1.s1", 0x00000, 0x20000, 0x2f55958d, 0, 0 };
        out->n_gfx2 = 1;
        out->len_cpu2 = 0x30000;
        out->cpu2[0] = (rom_def_t){ 0, "201-m1.m1", 0x10000, 0x20000, 0xc28b3253, 0, 0 };
        out->n_cpu2 = 1;
        out->len_snd1 = 0x800000;
        out->snd1[0] = (rom_def_t){ 0, "201-v1.v1", 0x000000, 0x400000, 0x23d22ed1, 0, 0 };
        out->snd1[1] = (rom_def_t){ 0, "201-v2.v2", 0x400000, 0x400000, 0x472cf9db, 0, 0 };
        out->n_snd1 = 2;
        out->len_gfx3 = 0x1000000;
        out->gfx3[0] = (rom_def_t){ 0, "201-c1.c1", 0x000000, 0x400000, 0x72813676, 1, 1 };
        out->gfx3[1] = (rom_def_t){ 0, "201-c2.c2", 0x000001, 0x400000, 0x96f62574, 1, 1 };
        out->gfx3[2] = (rom_def_t){ 0, "201-c3.c3", 0x800000, 0x400000, 0x5121456a, 1, 1 };
        out->gfx3[3] = (rom_def_t){ 0, "201-c4.c4", 0x800001, 0x400000, 0xf4ad59a3, 1, 1 };
        out->n_gfx3 = 4;
        return true;
    }
    if (strcasecmp(game_name, "sengoku2") == 0) {
        strcpy(out->name, "sengoku2");
        out->len_cpu1 = 0x100000;
        out->cpu1[0] = (rom_def_t){ 0, "040-p1.p1", 0x000000, 0x100000, 0x6dde02c2, 0, 0 };
        out->n_cpu1 = 1;
        out->len_gfx2 = 0x20000;
        out->gfx2[0] = (rom_def_t){ 0, "040-s1.s1", 0x00000, 0x20000, 0xcd9802a3, 0, 0 };
        out->n_gfx2 = 1;
        out->len_cpu2 = 0x30000;
        out->cpu2[0] = (rom_def_t){ 0, "040-m1.m1", 0x10000, 0x20000, 0xd4de4bca, 0, 0 };
        out->n_cpu2 = 1;
        out->len_snd1 = 0x300000;
        out->snd1[0] = (rom_def_t){ 0, "040-v1.v1", 0x000000, 0x200000, 0x71cb4b5d, 0, 0 };
        out->snd1[1] = (rom_def_t){ 0, "040-v2.v2", 0x200000, 0x100000, 0xc5cece01, 0, 0 };
        out->n_snd1 = 2;
        out->len_gfx3 = 0x600000;
        out->gfx3[0] = (rom_def_t){ 0, "040-c1.c1", 0x000000, 0x100000, 0xfaa8ea99, 1, 1 };
        out->gfx3[1] = (rom_def_t){ 1, "",          0x400000, 0x100000, 0x00000000, 1, 1 };
        out->gfx3[2] = (rom_def_t){ 0, "040-c2.c2", 0x000001, 0x100000, 0x87d0ec65, 1, 1 };
        out->gfx3[3] = (rom_def_t){ 1, "",          0x400001, 0x100000, 0x00000000, 1, 1 };
        out->gfx3[4] = (rom_def_t){ 0, "040-c3.c3", 0x200000, 0x080000, 0x24b5ba80, 1, 1 };
        out->gfx3[5] = (rom_def_t){ 0, "040-c4.c4", 0x200001, 0x080000, 0x1c9e9930, 1, 1 };
        out->n_gfx3 = 6;
        return true;
    }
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
                if (roms[i].type == 2) {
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

static uint32_t trim_trailing_pad(const uint8_t *buf, uint32_t len, uint32_t min_keep, uint8_t *out_pad)
{
    if (len == 0) { *out_pad = 0xffu; return 0; }
    uint8_t pad = buf[len - 1];
    *out_pad = pad;
    if (pad != 0x00u && pad != 0xffu) return align4(len);

    uint32_t end = len;
    while (end > min_keep && buf[end - 1] == pad) end--;
    /* Keep 16-byte safety guard & 4-byte alignment */
    end = align4(end + 16u);
    if (end > len) end = len;
    return end;
}

static bool write_zeros(FILE *fp, uint32_t n)
{
    static const uint8_t z[16] = {0};
    while (n > 0) {
        uint32_t c = n > 16u ? 16u : n;
        if (fwrite(z, 1, c, fp) != c) return false;
        n -= c;
    }
    return true;
}

/* ============================================================================
 * 5. Shared BIOS Packer ("MVSB", ~0.29 MB)
 * ========================================================================== */

static int pack_bios(const char *zip_path, const char *out_path, const char *bios_name)
{
    zip_archive_t za;
    if (!zip_open_archive(&za, zip_path)) {
        fprintf(stderr, "Error: cannot open BIOS zip '%s'\n", zip_path);
        return 1;
    }

    size_t bios68k_len = 0, lo_len = 0, sm1_len = 0, sfix_len = 0;
    const char *req_bios = (bios_name && bios_name[0]) ? bios_name : "uni-bios_3_2.rom";
    uint8_t *bios68k = zip_find_and_read(&za, NULL, 0, req_bios, &bios68k_len);
    if (!bios68k && !bios_name) {
        bios68k = zip_find_and_read(&za, NULL, 0, "sp-s2.sp1", &bios68k_len);
        req_bios = "sp-s2.sp1";
    }
    uint8_t *lo_rom   = zip_find_and_read(&za, NULL, 0, "000-lo.lo", &lo_len);
    uint8_t *sm1_rom  = zip_find_and_read(&za, NULL, 0, "sm1.sm1", &sm1_len);
    uint8_t *sfix_rom = zip_find_and_read(&za, NULL, 0, "sfix.sfix", &sfix_len);
    zip_close_archive(&za);

    if (!bios68k || !lo_rom || !sm1_rom || !sfix_rom) {
        fprintf(stderr, "Error: BIOS zip missing required files (bios=%p lo=%p sm1=%p sfix=%p)\n",
                (void *)bios68k, (void *)lo_rom, (void *)sm1_rom, (void *)sfix_rom);
        free(bios68k); free(lo_rom); free(sm1_rom); free(sfix_rom);
        return 1;
    }

    /* Verify 128 KB 000-lo.lo & sm1.sm1 halves are mirrored so storing 64 KB is 100% lossless */
    uint32_t lo_store  = (lo_len == 0x20000u && memcmp(lo_rom, lo_rom + 0x10000u, 0x10000u) == 0)
                         ? 0x10000u : (uint32_t)lo_len;
    uint32_t sm1_store = (sm1_len == 0x20000u && memcmp(sm1_rom, sm1_rom + 0x10000u, 0x10000u) == 0)
                         ? 0x10000u : (uint32_t)sm1_len;

    packed_tiles_t sfix;
    if (!pack_srom_tiles(sfix_rom, (uint32_t)sfix_len, &sfix)) {
        fprintf(stderr, "Error: failed to pack sfix.sfix\n");
        free(bios68k); free(lo_rom); free(sm1_rom); free(sfix_rom);
        return 1;
    }

    mvs_bios_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic   = MVSB_MAGIC;
    hdr.version = MVSB_VERSION;

    uint32_t cur = sizeof(hdr);
    hdr.bios68k_offset = cur; hdr.bios68k_size = (uint32_t)bios68k_len; cur = align4(cur + hdr.bios68k_size);
    hdr.lo_offset      = cur; hdr.lo_size      = lo_store;              cur = align4(cur + lo_store);
    hdr.sm1_offset     = cur; hdr.sm1_size     = sm1_store;             cur = align4(cur + sm1_store);
    hdr.sfix_num_tiles = sfix.num_tiles;
    hdr.sfix_map_offset  = cur; cur = align4(cur + sfix.num_tiles * 4u);
    hdr.sfix_pool_offset = cur; hdr.sfix_pool_size = sfix.pool_size;    cur = align4(cur + sfix.pool_size);
    hdr.total_size       = cur;

    FILE *fp = fopen(out_path, "wb");
    if (!fp) {
        fprintf(stderr, "Error: cannot create '%s': %s\n", out_path, strerror(errno));
        free(bios68k); free(lo_rom); free(sm1_rom); free(sfix_rom);
        free(sfix.map); free(sfix.pool);
        return 1;
    }

    uint32_t written = 0;
    #define WCHUNK(ptr, sz) do { \
        if (fwrite((ptr), 1, (sz), fp) != (sz)) { fclose(fp); return 1; } \
        written += (uint32_t)(sz); \
        uint32_t pad = align4(written) - written; \
        if (pad) { write_zeros(fp, pad); written += pad; } \
    } while (0)

    WCHUNK(&hdr, sizeof(hdr));
    WCHUNK(bios68k, hdr.bios68k_size);
    WCHUNK(lo_rom, lo_store);
    WCHUNK(sm1_rom, sm1_store);
    WCHUNK(sfix.map, sfix.num_tiles * 4u);
    WCHUNK(sfix.pool, sfix.pool_size);
    #undef WCHUNK

    fclose(fp);
    printf("MVS BIOS packed: %s (%u bytes = %.3f MB) [bios=%s %uKB, lo=%uKB, sm1=%uKB, sfix=%u/%u unique=%uKB]\n",
           out_path, written, written / 1048576.0, req_bios,
           hdr.bios68k_size / 1024u, lo_store / 1024u, sm1_store / 1024u,
           sfix.unique_tiles, sfix.num_tiles, sfix.pool_size / 1024u);

    free(bios68k); free(lo_rom); free(sm1_rom); free(sfix_rom);
    free(sfix.map); free(sfix.pool);
    return 0;
}

/* ============================================================================
 * 6. Game Packer (.zip -> .mvsx)
 * ========================================================================== */

static uint8_t default_ctrl_for_game(const char *name)
{
    if (strcasecmp(name, "sengoku2") == 0 || strcasecmp(name, "sengoku") == 0 ||
        strcasecmp(name, "roboarmy") == 0 || strcasecmp(name, "burningf") == 0 ||
        strcasecmp(name, "mutnat")   == 0) {
        return MVS_CTRL_4BTN_ACTION;
    }
    if (strncasecmp(name, "kof", 3) == 0 || strncasecmp(name, "samsh", 5) == 0 ||
        strncasecmp(name, "fatfur", 6) == 0 || strncasecmp(name, "rbff", 4) == 0 ||
        strncasecmp(name, "aof", 3) == 0 || strncasecmp(name, "lastblad", 8) == 0 ||
        strcasecmp(name, "garou") == 0) {
        return MVS_CTRL_4BTN_FIGHTER;
    }
    return MVS_CTRL_3BTN_ACTION;
}

static uint32_t extra_flags_for_game(const char *name)
{
    uint32_t f = 0;
    if (strcasecmp(name, "sengoku2") == 0) {
        f |= MVSX_FLAG_RASTER_IRQ2;
    }
    return f;
}

static void derive_short_name(const char *zip_path, char out[32])
{
    const char *base = strrchr(zip_path, '/');
    base = base ? base + 1 : zip_path;
    size_t i = 0;
    while (base[i] && base[i] != '.' && i < 31) {
        out[i] = (char)tolower((unsigned char)base[i]);
        i++;
    }
    out[i] = '\0';
}

static int pack_game(const char *zip_path, const char *out_path, const char *rominfo_path,
                     const char *explicit_name, bool tier2_lz, bool compress_m1)
{
    char short_name[32];
    if (explicit_name && explicit_name[0]) {
        strncpy(short_name, explicit_name, sizeof(short_name) - 1);
        short_name[sizeof(short_name) - 1] = '\0';
    } else {
        derive_short_name(zip_path, short_name);
    }

    mvs_rominfo_set_t ri;
    bool ri_ok = false;
    if (rominfo_path && rominfo_path[0]) {
        ri_ok = parse_rominfo_mvs(rominfo_path, short_name, &ri);
    } else {
        static const char *const candidates[] = {
            "../NJEMU/data/rominfo/rominfo.mvs",
            "../../NJEMU/data/rominfo/rominfo.mvs",
            "../../../NJEMU/data/rominfo/rominfo.mvs",
            "/home/star/work/game_watch/NJEMU/data/rominfo/rominfo.mvs",
            NULL
        };
        for (int i = 0; candidates[i]; i++) {
            if (parse_rominfo_mvs(candidates[i], short_name, &ri)) {
                ri_ok = true;
                break;
            }
        }
    }
    if (!ri_ok) {
        ri_ok = builtin_rominfo_mvs(short_name, &ri);
    }
    if (!ri_ok) {
        fprintf(stderr, "Error: game '%s' not found in rominfo.mvs or built-in table\n", short_name);
        return 1;
    }

    zip_archive_t z1, z2;
    memset(&z2, 0, sizeof(z2));
    if (!zip_open_archive(&z1, zip_path)) {
        fprintf(stderr, "Error: cannot open '%s'\n", zip_path);
        return 1;
    }
    if (ri.parent[0]) {
        char ppath[512];
        const char *slash = strrchr(zip_path, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - zip_path + 1);
            if (dlen + strlen(ri.parent) + 5 < sizeof(ppath)) {
                memcpy(ppath, zip_path, dlen);
                snprintf(ppath + dlen, sizeof(ppath) - dlen, "%s.zip", ri.parent);
                zip_open_archive(&z2, ppath);
            }
        }
    }

    uint8_t *prom = (uint8_t *)calloc(1, ri.len_cpu1 ? ri.len_cpu1 : 1);
    uint8_t *m1_raw = (uint8_t *)calloc(1, ri.len_cpu2 ? ri.len_cpu2 : 1);
    uint8_t *srom = (uint8_t *)calloc(1, ri.len_gfx2 ? ri.len_gfx2 : 1);
    uint8_t *crom = (uint8_t *)calloc(1, ri.len_gfx3 ? ri.len_gfx3 : 1);
    uint8_t *vrom = (uint8_t *)calloc(1, ri.len_snd1 ? ri.len_snd1 : 1);
    uint8_t *vromb = ri.len_snd2 ? (uint8_t *)calloc(1, ri.len_snd2) : NULL;

    bool ok = load_region(ri.cpu1, ri.n_cpu1, prom, ri.len_cpu1, &z1, &z2)
           && load_region(ri.cpu2, ri.n_cpu2, m1_raw, ri.len_cpu2, &z1, &z2)
           && load_region(ri.gfx2, ri.n_gfx2, srom, ri.len_gfx2, &z1, &z2)
           && load_region(ri.gfx3, ri.n_gfx3, crom, ri.len_gfx3, &z1, &z2)
           && load_region(ri.snd1, ri.n_snd1, vrom, ri.len_snd1, &z1, &z2)
           && (!ri.n_snd2 || load_region(ri.snd2, ri.n_snd2, vromb, ri.len_snd2, &z1, &z2));

    zip_close_archive(&z1);
    zip_close_archive(&z2);
    if (!ok) {
        free(prom); free(m1_raw); free(srom); free(crom); free(vrom); free(vromb);
        return 1;
    }

    /* Sanity check NEO-GEO cart header @ 0x000100 (16-bit LE order: "EN-OEG") */
    if (ri.len_cpu1 >= 0x108u &&
        !(prom[0x101] == 'N' && prom[0x100] == 'E' && prom[0x103] == 'O' && prom[0x102] == '-')) {
        fprintf(stderr, "Warning: '%s' P-ROM header @0x100 is not standard NEO-GEO signature (%02X %02X %02X %02X)\n",
                short_name, prom[0x101], prom[0x100], prom[0x103], prom[0x102]);
    }

    /* Strip NJEMU 0x10000 sm1 prefix from CPU2 region so we only store cart M1 ROM */
    const uint8_t *m1_ptr = m1_raw;
    uint32_t m1_size = ri.len_cpu2;
    if (ri.len_cpu2 > 0x10000u && ri.n_cpu2 > 0 && ri.cpu2[0].offset >= 0x10000u) {
        m1_ptr  = m1_raw + 0x10000u;
        m1_size = ri.len_cpu2 - 0x10000u;
    }

    /* Optional LZSS4K compression for M1 Z80 ROM */
    uint8_t *m1_comp = NULL;
    const uint8_t *m1_store_ptr = m1_ptr;
    uint32_t m1_stored_size = m1_size;
    uint32_t flags = (tier2_lz ? MVSX_FLAG_TIER2_LZ : 0u) | extra_flags_for_game(short_name);
    if (compress_m1 && m1_size > 0) {
        uint32_t clen = 0;
        m1_comp = encode_lzss4k(m1_ptr, m1_size, &clen);
        if (m1_comp && clen + 256u < m1_size) {
            m1_store_ptr   = m1_comp;
            m1_stored_size = clen;
            flags |= MVSX_FLAG_M1_LZSS;
        }
    }

    /* Trim trailing uniform padding on P-ROM & V-ROM (keep >= 64 KB min for safety) */
    uint8_t prom_pad = 0xffu, vrom_pad = 0x00u;
    uint32_t prom_trimmed = trim_trailing_pad(prom, ri.len_cpu1,
                                              ri.len_cpu1 > 0x10000u ? 0x10000u : ri.len_cpu1, &prom_pad);
    uint32_t vrom_trimmed = trim_trailing_pad(vrom, ri.len_snd1,
                                              ri.len_snd1 > 0x10000u ? 0x10000u : ri.len_snd1, &vrom_pad);

    /* Pack S-ROM (8x8 linear 4bpp dedup) & C-ROM (16x16 linear 4bpp dedup + Tier-2 DP-LZ128) */
    packed_tiles_t s_packed, c_packed;
    if (!pack_srom_tiles(srom, ri.len_gfx2, &s_packed)) {
        fprintf(stderr, "Error: S-ROM pack failed\n");
        free(prom); free(m1_raw); free(m1_comp); free(srom); free(crom); free(vrom); free(vromb);
        return 1;
    }
    if (!pack_crom_tiles(crom, ri.len_gfx3, tier2_lz, &c_packed)) {
        fprintf(stderr, "Error: C-ROM pack failed\n");
        free(prom); free(m1_raw); free(m1_comp); free(srom); free(crom); free(vrom); free(vromb);
        free(s_packed.map); free(s_packed.pool);
        return 1;
    }

    mvs_xip_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic               = MVSX_MAGIC;
    hdr.version             = MVSX_VERSION;
    hdr.flags               = flags | (vromb ? MVSX_FLAG_VROM_SPLIT_B : 0u);
    snprintf(hdr.short_name, sizeof(hdr.short_name), "%.15s", short_name);
    hdr.prom_pad_byte       = prom_pad;
    hdr.vrom_pad_byte       = vrom_pad;
    hdr.default_ctrl_preset = default_ctrl_for_game(short_name);

    uint32_t cur = sizeof(hdr);
    hdr.prom_offset       = cur; hdr.prom_size = prom_trimmed; hdr.prom_logical_size = ri.len_cpu1;
    cur = align4(cur + prom_trimmed);

    hdr.m1_offset         = cur; hdr.m1_size = m1_size; hdr.m1_stored_size = m1_stored_size;
    cur = align4(cur + m1_stored_size);

    hdr.vrom_offset       = cur; hdr.vrom_size = vrom_trimmed; hdr.vrom_logical_size = ri.len_snd1;
    cur = align4(cur + vrom_trimmed);

    if (vromb && ri.len_snd2 > 0) {
        hdr.vromb_offset  = cur; hdr.vromb_size = ri.len_snd2;
        cur = align4(cur + ri.len_snd2);
    }

    hdr.srom_num_tiles    = s_packed.num_tiles;
    hdr.srom_map_offset   = cur; cur = align4(cur + s_packed.num_tiles * 4u);
    hdr.srom_pool_offset  = cur; hdr.srom_pool_size = s_packed.pool_size;
    cur = align4(cur + s_packed.pool_size);

    hdr.crom_num_tiles    = c_packed.num_tiles;
    hdr.crom_map_offset   = cur; cur = align4(cur + c_packed.num_tiles * 4u);
    hdr.crom_pool_offset  = cur; hdr.crom_pool_size = c_packed.pool_size;
    cur = align4(cur + c_packed.pool_size);

    hdr.total_file_size   = cur;

    FILE *fp = fopen(out_path, "wb");
    if (!fp) {
        fprintf(stderr, "Error: cannot create '%s': %s\n", out_path, strerror(errno));
        free(prom); free(m1_raw); free(m1_comp); free(srom); free(crom); free(vrom); free(vromb);
        free(s_packed.map); free(s_packed.pool); free(c_packed.map); free(c_packed.pool);
        return 1;
    }

    uint32_t written = 0;
    #define WCHUNK(ptr, sz) do { \
        if ((sz) > 0 && fwrite((ptr), 1, (sz), fp) != (sz)) { fclose(fp); return 1; } \
        written += (uint32_t)(sz); \
        uint32_t pad = align4(written) - written; \
        if (pad) { write_zeros(fp, pad); written += pad; } \
    } while (0)

    WCHUNK(&hdr, sizeof(hdr));
    WCHUNK(prom, prom_trimmed);
    WCHUNK(m1_store_ptr, m1_stored_size);
    WCHUNK(vrom, vrom_trimmed);
    if (vromb && ri.len_snd2 > 0) WCHUNK(vromb, ri.len_snd2);
    WCHUNK(s_packed.map, s_packed.num_tiles * 4u);
    WCHUNK(s_packed.pool, s_packed.pool_size);
    WCHUNK(c_packed.map, c_packed.num_tiles * 4u);
    WCHUNK(c_packed.pool, c_packed.pool_size);
    #undef WCHUNK

    fclose(fp);

    uint32_t raw_total = ri.len_cpu1 + m1_size + ri.len_snd1 + ri.len_snd2 + ri.len_gfx2 + ri.len_gfx3;
    printf("MVSX packed: %-10s -> %s\n"
           "  Total : %8u B (%.2f MB)  [raw %.2f MB -> %.1f%%]\n"
           "  P-ROM : %8u B / %u B (pad=0x%02X)  M1: %u B / %u B%s\n"
           "  V-ROM : %8u B / %u B (pad=0x%02X)\n"
           "  S-ROM : %u/%u unique (blank=%u) pool=%u B\n"
           "  C-ROM : %u/%u unique (blank=%u, opaque=%u, comp=%u) map=%u B pool=%u B\n",
           short_name, out_path,
           written, written / 1048576.0, raw_total / 1048576.0,
           100.0 * (double)written / (double)(raw_total ? raw_total : 1),
           prom_trimmed, ri.len_cpu1, prom_pad,
           m1_stored_size, m1_size, (flags & MVSX_FLAG_M1_LZSS) ? " [LZSS]" : "",
           vrom_trimmed, ri.len_snd1, vrom_pad,
           s_packed.unique_tiles, s_packed.num_tiles, s_packed.blank_tiles, s_packed.pool_size,
           c_packed.unique_tiles, c_packed.num_tiles, c_packed.blank_tiles,
           c_packed.opaque_tiles, c_packed.comp_tiles,
           c_packed.num_tiles * 4u, c_packed.pool_size);

    free(prom); free(m1_raw); free(m1_comp); free(srom); free(crom); free(vrom); free(vromb);
    free(s_packed.map); free(s_packed.pool); free(c_packed.map); free(c_packed.pool);
    return 0;
}

static void usage(const char *prog)
{
    fprintf(stderr,
        "Usage:\n"
        "  %s --bios <neogeo_or_game.zip> <out_mvs_bios.bin> [--bios-rom uni-bios_3_2.rom]\n"
        "  %s <game.zip> <out.mvsx> [--rominfo <rominfo.mvs>] [--name <short>] [--tier1|--tier2] [--no-m1-lzss]\n",
        prog, prog);
}

int main(int argc, char **argv)
{
    if (argc < 3) { usage(argv[0]); return 1; }

    if (strcmp(argv[1], "--bios") == 0) {
        if (argc < 4) { usage(argv[0]); return 1; }
        const char *bios_rom = NULL;
        for (int i = 4; i < argc; i++) {
            if (strcmp(argv[i], "--bios-rom") == 0 && i + 1 < argc) bios_rom = argv[++i];
        }
        return pack_bios(argv[2], argv[3], bios_rom);
    }

    const char *zip_path = argv[1];
    const char *out_path = argv[2];
    const char *rominfo  = NULL;
    const char *name     = NULL;
    bool tier2_lz        = true;
    bool compress_m1     = true;

    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--rominfo") == 0 && i + 1 < argc) rominfo = argv[++i];
        else if (strcmp(argv[i], "--name") == 0 && i + 1 < argc) name = argv[++i];
        else if (strcmp(argv[i], "--tier1") == 0) tier2_lz = false;
        else if (strcmp(argv[i], "--tier2") == 0) tier2_lz = true;
        else if (strcmp(argv[i], "--no-m1-lzss") == 0) compress_m1 = false;
        else { fprintf(stderr, "Unknown arg: %s\n", argv[i]); usage(argv[0]); return 1; }
    }

    return pack_game(zip_path, out_path, rominfo, name, tier2_lz, compress_m1);
}
