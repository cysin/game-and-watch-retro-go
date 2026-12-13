/*
 * snes_pack — Convert raw .sfc/.smc SNES ROMs into 8 KB LZ4-HC paged .snesx
 * bundles for 64 MB STM32H7B0 Game & Watch OSPI XIP.
 *
 * Features:
 *   - Strips 512-byte copier (.smc) header automatically
 *   - Scores LoROM / HiROM / ExHiROM headers robustly (handles Konami quirks
 *     such as Contra III's 0x7FD5='S' spilled title byte)
 *   - Compresses each 8 KB block with HC hash-chain LZ4 + lazy matching
 *   - Automatically stores incompressible blocks RAW (4-byte aligned) so the
 *     runtime Map[] points straight to OSPI XIP Flash with 0 cache pollution
 *   - Round-trip decodes and bit-verifies EVERY compressed block before writing
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "snes_xip_format.h"

static uint32_t calc_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
        }
    }
    return ~crc;
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static int score_snes_header(const uint8_t *rom, size_t len, size_t off, uint8_t kind)
{
    if (off + 0x40u > len) return -1000;
    const uint8_t *h = rom + off;
    int score = 0;

    uint16_t comp = rd16(h + 28);
    uint16_t chk  = rd16(h + 30);
    uint16_t rst  = rd16(h + 0x3C);
    uint8_t map_mode = h[21];
    uint8_t rom_type = h[22];
    uint8_t rom_sz   = h[23];
    uint8_t sram_sz  = h[24];
    uint8_t country  = h[25];
    uint8_t maker    = h[26];

    if ((uint16_t)(comp ^ chk) == 0xFFFFu && chk != 0u && comp != 0u) score += 10;
    if (rst >= 0x8000u) score += 6;
    if (rst < 0x8000u) score -= 20;

    /* Valid reset opcode check in ROM */
    size_t rst_off = 0;
    if (kind == SNES_MAP_LOROM) {
        rst_off = rst & 0x7FFFu;
    } else if (kind == SNES_MAP_HIROM) {
        rst_off = rst;
    } else {
        rst_off = 0x400000u + rst;
    }
    if (rst_off < len) {
        uint8_t op = rom[rst_off];
        /* Common SNES reset entry opcodes: SEI(78), CLC(18), CLD(D8), JMP(4C/5C), JML, LDA(A9), LDX(A2), STZ(9C) */
        if (op == 0x78 || op == 0x18 || op == 0xD8 || op == 0x4C ||
            op == 0x5C || op == 0xA9 || op == 0xA2 || op == 0x9C || op == 0x20) {
            score += 8;
        } else if (op == 0x00 || op == 0xFF || op == 0xDB || op == 0x42) {
            score -= 8;
        }
    }

    if (rom_sz >= 7 && rom_sz <= 14) score += 3;
    if (sram_sz <= 8) score += 2;
    if (rom_type <= 0xF6) score += 1;
    if (country <= 0x14) score += 2;
    if (maker == 0x33 || h[27] <= 0x0F) score += 1;

    /* Printable ASCII title check */
    int ascii_ok = 0;
    for (int i = 0; i < 21; i++) {
        if ((h[i] >= 0x20 && h[i] <= 0x7E) || h[i] == 0x00) ascii_ok++;
    }
    if (ascii_ok == 21) score += 4;
    else if (ascii_ok < 15) score -= 6;

    /* Mode byte alignment bonus (soft, so Contra III's 0x53 doesn't break LoROM) */
    uint8_t mode_lo = map_mode & 0x0Fu;
    if (kind == SNES_MAP_LOROM && (map_mode & 0x20) && (mode_lo == 0x00 || mode_lo == 0x02 || mode_lo == 0x03)) {
        score += 4;
    } else if (kind == SNES_MAP_HIROM && (map_mode & 0x20) && (mode_lo == 0x01)) {
        score += 4;
    } else if (kind == SNES_MAP_EXHIROM && (map_mode & 0x20) && (mode_lo == 0x05)) {
        score += 6;
    }

    return score;
}

static uint8_t detect_rom_header(const uint8_t *rom, size_t len, size_t *hdr_off_out)
{
    int s_lo = score_snes_header(rom, len, 0x7FC0u, SNES_MAP_LOROM);
    int s_hi = score_snes_header(rom, len, 0xFFC0u, SNES_MAP_HIROM);
    int s_ex = (len > 0x40FFC0u) ? score_snes_header(rom, len, 0x40FFC0u, SNES_MAP_EXHIROM) : -2000;

    if (s_ex > s_hi && s_ex >= s_lo) {
        *hdr_off_out = 0x40FFC0u;
        return SNES_MAP_EXHIROM;
    }
    if (s_hi > s_lo) {
        *hdr_off_out = 0xFFC0u;
        return SNES_MAP_HIROM;
    }
    *hdr_off_out = 0x7FC0u;
    return SNES_MAP_LOROM;
}

/*
 * High-compression raw LZ4 block encoder (hash-chain + lazy matching).
 * Strictly honors LZ4 last-5-literals & MFLIMIT=12 spec.
 */
#define LZ4_HASH_BITS 13
#define LZ4_HASH_SIZE (1u << LZ4_HASH_BITS)
#define LZ4_CHAIN_MAX 64

static inline uint32_t lz4_hash4(const uint8_t *p)
{
    uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                 ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    return (v * 2654435761u) >> (32 - LZ4_HASH_BITS);
}

static void lz4_find_best(const uint8_t *src, uint32_t n, uint32_t pos,
                          const int32_t *head, const int32_t *prev,
                          uint32_t *best_len_out, uint32_t *best_off_out)
{
    uint32_t max_len = (n >= 5u && pos < n - 5u) ? (n - 5u - pos) : 0u;
    uint32_t best_len = 0;
    uint32_t best_off = 0;
    if (max_len < 4u) {
        *best_len_out = 0;
        *best_off_out = 0;
        return;
    }

    int32_t cur = head[lz4_hash4(src + pos)];
    int steps = 0;
    while (cur >= 0 && steps < LZ4_CHAIN_MAX) {
        uint32_t off = pos - (uint32_t)cur;
        if (off == 0u || off > 65535u) break;
        if (src[cur + best_len] == src[pos + best_len] &&
            src[cur] == src[pos] && src[cur + 1] == src[pos + 1] &&
            src[cur + 2] == src[pos + 2] && src[cur + 3] == src[pos + 3]) {
            uint32_t ml = 4u;
            while (ml < max_len && src[cur + ml] == src[pos + ml]) {
                ml++;
            }
            if (ml > best_len) {
                best_len = ml;
                best_off = off;
                if (ml >= 256u || ml == max_len) break;
            }
        }
        cur = prev[cur];
        steps++;
    }
    *best_len_out = best_len;
    *best_off_out = best_off;
}

static inline void lz4_insert(const uint8_t *src, uint32_t pos, int32_t *head, int32_t *prev)
{
    uint32_t h = lz4_hash4(src + pos);
    prev[pos] = head[h];
    head[h] = (int32_t)pos;
}

static uint32_t lz4_hc_encode(const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t dst_cap)
{
    int32_t head[LZ4_HASH_SIZE];
    int32_t prev[SNESX_BLOCK_SIZE];
    for (uint32_t i = 0; i < LZ4_HASH_SIZE; i++) head[i] = -1;
    for (uint32_t i = 0; i < n; i++) prev[i] = -1;

    uint32_t pos = 0;
    uint32_t anchor = 0;
    uint32_t op = 0;
    uint32_t mflimit = (n > 12u) ? (n - 12u) : 0u;

    while (pos < mflimit) {
        uint32_t ml = 0, off = 0;
        lz4_find_best(src, n, pos, head, prev, &ml, &off);
        lz4_insert(src, pos, head, prev);

        if (ml < 4u) {
            pos++;
            continue;
        }

        /* Lazy match: check pos + 1 for a strictly longer match (+2 bytes better) */
        if (pos + 1u < mflimit) {
            uint32_t ml2 = 0, off2 = 0;
            lz4_find_best(src, n, pos + 1u, head, prev, &ml2, &off2);
            if (ml2 >= ml + 2u) {
                pos++;
                continue;
            }
        }

        uint32_t lit_len = pos - anchor;
        uint32_t ml_code = ml - 4u;
        uint8_t token = (uint8_t)(((lit_len >= 15u ? 15u : lit_len) << 4) |
                                  (ml_code >= 15u ? 15u : ml_code));

        if (op + 1u + lit_len / 255u + 1u + lit_len + 2u + ml_code / 255u + 1u >= dst_cap) {
            return dst_cap + 1u; /* Abort: larger than capacity */
        }

        dst[op++] = token;
        if (lit_len >= 15u) {
            uint32_t rem = lit_len - 15u;
            while (rem >= 255u) { dst[op++] = 255u; rem -= 255u; }
            dst[op++] = (uint8_t)rem;
        }
        memcpy(dst + op, src + anchor, lit_len);
        op += lit_len;

        dst[op++] = (uint8_t)(off & 0xFFu);
        dst[op++] = (uint8_t)(off >> 8);

        if (ml_code >= 15u) {
            uint32_t rem = ml_code - 15u;
            while (rem >= 255u) { dst[op++] = 255u; rem -= 255u; }
            dst[op++] = (uint8_t)rem;
        }

        for (uint32_t k = 1u; k < ml && pos + k < mflimit; k++) {
            lz4_insert(src, pos + k, head, prev);
        }
        pos += ml;
        anchor = pos;
    }

    /* Emit final literals */
    uint32_t lit_len = n - anchor;
    if (op + 1u + lit_len / 255u + 1u + lit_len >= dst_cap) {
        return dst_cap + 1u;
    }
    dst[op++] = (uint8_t)((lit_len >= 15u ? 15u : lit_len) << 4);
    if (lit_len >= 15u) {
        uint32_t rem = lit_len - 15u;
        while (rem >= 255u) { dst[op++] = 255u; rem -= 255u; }
        dst[op++] = (uint8_t)rem;
    }
    memcpy(dst + op, src + anchor, lit_len);
    op += lit_len;
    return op;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <input.sfc|.smc> <output.snesx> [--raw]\n", argv[0]);
        return 1;
    }
    int force_raw = (argc >= 4 && strcmp(argv[3], "--raw") == 0);

    FILE *fin = fopen(argv[1], "rb");
    if (!fin) {
        perror("fopen input");
        return 1;
    }
    fseek(fin, 0, SEEK_END);
    long fsize_l = ftell(fin);
    fseek(fin, 0, SEEK_SET);
    if (fsize_l <= 0 || fsize_l > 16 * 1024 * 1024) {
        fprintf(stderr, "Invalid input ROM size: %ld\n", fsize_l);
        fclose(fin);
        return 1;
    }
    size_t fsize = (size_t)fsize_l;
    uint8_t *raw_file = (uint8_t *)malloc(fsize);
    if (!raw_file || fread(raw_file, 1, fsize, fin) != fsize) {
        fprintf(stderr, "Failed to read input ROM\n");
        free(raw_file);
        fclose(fin);
        return 1;
    }
    fclose(fin);

    size_t smc_off = ((fsize % 1024u) == 512u) ? 512u : 0u;
    const uint8_t *rom = raw_file + smc_off;
    size_t rom_len = fsize - smc_off;

    /* Pad up to 8 KB boundary if unusual size */
    size_t padded_len = (rom_len + SNESX_BLOCK_SIZE - 1u) & ~(size_t)(SNESX_BLOCK_SIZE - 1u);
    uint8_t *rom_buf = (uint8_t *)calloc(1, padded_len);
    if (!rom_buf) {
        free(raw_file);
        return 1;
    }
    memcpy(rom_buf, rom, rom_len);
    free(raw_file);

    size_t hdr_off = 0x7FC0u;
    uint8_t map_type = detect_rom_header(rom_buf, padded_len, &hdr_off);
    const uint8_t *h = rom_buf + hdr_off;

    snesx_header_t sh;
    memset(&sh, 0, sizeof(sh));
    sh.magic = SNESX_MAGIC;
    sh.version = SNESX_VERSION;
    sh.map_type = map_type;

    uint8_t map_mode = h[21];
    uint8_t rom_type = h[22];
    uint8_t sram_code = h[24];
    uint8_t country = h[25];

    if (map_mode & 0x10u) {
        /* Guard against Konami Contra III 0x53 ('S') header byte (SlowROM LoROM) */
        if (map_mode != 0x53u) sh.flags |= SNESX_FLAG_FASTROM;
    }
    if ((country >= 2 && country <= 12) || country == 17 || country == 18) {
        sh.flags |= SNESX_FLAG_PAL;
    }
    uint32_t sram_size = 0;
    if (sram_code > 0 && sram_code <= 8) {
        sram_size = 1024u << sram_code;
    }
    /* Battery flag check (rom_type low nibble 2, 5, 6, 9, A, F) */
    uint8_t rt_lo = rom_type & 0x0Fu;
    if (sram_size > 0 && (rt_lo == 2 || rt_lo == 5 || rt_lo == 6 || rt_lo == 9 || rt_lo == 0xA)) {
        sh.flags |= SNESX_FLAG_HAS_SRAM;
    }
    sh.rom_size = (uint32_t)padded_len;
    sh.sram_size = sram_size;
    sh.block_count = (uint32_t)(padded_len / SNESX_BLOCK_SIZE);
    sh.crc32 = calc_crc32(rom_buf, padded_len);

    for (int i = 0; i < 21; i++) {
        uint8_t c = h[i];
        sh.title[i] = (c >= 0x20 && c <= 0x7E) ? (char)c : ' ';
    }
    int end_t = 20;
    while (end_t >= 0 && sh.title[end_t] == ' ') sh.title[end_t--] = '\0';
    sh.title[21] = '\0';

    uint32_t *entries = (uint32_t *)calloc(sh.block_count, sizeof(uint32_t));
    size_t out_cap = sizeof(sh) + sh.block_count * 4u + padded_len + sh.block_count * 16u;
    uint8_t *out_buf = (uint8_t *)calloc(1, out_cap);
    if (!entries || !out_buf) {
        fprintf(stderr, "OOM\n");
        free(entries); free(out_buf); free(rom_buf);
        return 1;
    }

    uint32_t data_off = (uint32_t)(sizeof(sh) + sh.block_count * sizeof(uint32_t));
    data_off = (data_off + 3u) & ~3u;

    uint8_t comp_tmp[SNESX_BLOCK_SIZE + 64];
    uint8_t verify_tmp[SNESX_BLOCK_SIZE];
    uint32_t raw_blks = 0;

    for (uint32_t b = 0; b < sh.block_count; b++) {
        const uint8_t *blk = rom_buf + (size_t)b * SNESX_BLOCK_SIZE;
        uint32_t csz = force_raw ? (SNESX_BLOCK_SIZE + 1u)
                                 : lz4_hc_encode(blk, SNESX_BLOCK_SIZE, comp_tmp, SNESX_BLOCK_SIZE - 16u);

        if (csz + 2u < SNESX_BLOCK_SIZE - 16u) {
            /* Bit-exact round-trip verification of EVERY compressed block */
            int dec_len = snesx_lz4_decode(comp_tmp, csz, verify_tmp, SNESX_BLOCK_SIZE);
            if (dec_len != (int)SNESX_BLOCK_SIZE || memcmp(verify_tmp, blk, SNESX_BLOCK_SIZE) != 0) {
                fprintf(stderr, "FATAL: LZ4 round-trip verification failed on block %u (dec=%d)\n", b, dec_len);
                free(entries); free(out_buf); free(rom_buf);
                return 2;
            }
            entries[b] = data_off; /* RAW flag = 0 */
            out_buf[data_off]     = (uint8_t)(csz & 0xFFu);
            out_buf[data_off + 1] = (uint8_t)(csz >> 8);
            memcpy(out_buf + data_off + 2u, comp_tmp, csz);
            data_off += 2u + csz;
            data_off = (data_off + 3u) & ~3u;
        } else {
            entries[b] = data_off | SNESX_BLK_FLAG_RAW;
            memcpy(out_buf + data_off, blk, SNESX_BLOCK_SIZE);
            data_off += SNESX_BLOCK_SIZE;
            raw_blks++;
        }
    }

    memcpy(out_buf, &sh, sizeof(sh));
    memcpy(out_buf + sizeof(sh), entries, sh.block_count * sizeof(uint32_t));

    FILE *fout = fopen(argv[2], "wb");
    if (!fout || fwrite(out_buf, 1, data_off, fout) != data_off) {
        perror("write output");
        if (fout) fclose(fout);
        free(entries); free(out_buf); free(rom_buf);
        return 1;
    }
    fclose(fout);

    const char *map_names[3] = { "LoROM", "HiROM", "ExHiROM" };
    printf("[snes_pack] '%s' (%s%s%s, SRAM=%uKB) %zu -> %u B (%.1f%% saved, %u/%u RAW XIP blocks)\n",
           sh.title, map_names[sh.map_type],
           (sh.flags & SNESX_FLAG_FASTROM) ? "+Fast" : "",
           (sh.flags & SNESX_FLAG_PAL) ? "+PAL" : "+NTSC",
           sh.sram_size / 1024u,
           padded_len, data_off,
           100.0 * (1.0 - (double)data_off / (double)padded_len),
           raw_blks, sh.block_count);

    free(entries);
    free(out_buf);
    free(rom_buf);
    return 0;
}
