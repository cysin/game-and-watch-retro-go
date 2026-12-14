/*
 * gen_pack — Sega Genesis / Mega Drive 16 KB Paged LZ4-HC Pre-Byteswapped .mdx Packer
 *
 * Features:
 *   - Auto-detects and deinterleaves .smd (Super Magic Drive 512 B header + 16 KB blocks)
 *   - Parses Sega header + built-in EEPROM/J-Cart/SSF2 product DB
 *   - Pre-byteswaps 16-bit big-endian ROM words to host little-endian for 0-swap C68K fetch
 *   - Compresses each 16 KB page with LZ4-HC hash-chain + lazy matching
 *   - Automatically stores incompressible pages RAW (4-byte aligned)
 *   - Round-trip decodes & bit-verifies EVERY page before writing
 *   - --synthetic <out.md> [--mdx <out.mdx>]: generates a 64 KB real M68K+Z80 hardware test ROM
 */

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gen_xip_format.h"

/* ================= Utilities ================= */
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

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static void wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void wr_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

/* ================= Built-In EEPROM / J-Cart / SSF2 DB ================= */
typedef struct {
    const char *product_code;
    uint16_t    flags;
    uint32_t    sram_start;
    uint32_t    sram_end;
    uint8_t     eeprom_type;
    uint8_t     scl;
    uint8_t     sda_in;
    uint8_t     sda_out;
} cart_db_entry_t;

static const cart_db_entry_t k_cart_db[] = {
    { "G-4060",   MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 1u, 0u, 0u },
    { "00004076", MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 1u, 0u, 0u },
    { "MK-1215",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 1u, 0u, 0u },
    { "G-4524",   MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 1u, 0u, 0u },
    { "T-12046",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 1u, 0u, 0u },
    { "T-12053",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 1u, 0u, 0u },
    { "T-50176",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 6u, 7u, 7u },
    { "T-50396",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 6u, 7u, 7u },
    { "T-50446",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 6u, 7u, 7u },
    { "T-50606",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 6u, 7u, 7u },
    { "T-081326", MDX_FLAG_EEPROM_24C02, 0x200000u, 0x200001u, 2u, 1u, 0u, 0u },
    { "T-81033",  MDX_FLAG_EEPROM_24C02, 0x200000u, 0x200001u, 2u, 1u, 0u, 0u },
    { "T-81406",  MDX_FLAG_EEPROM_24C02, 0x200000u, 0x200001u, 2u, 8u, 0u, 0u },
    { "T-81586",  MDX_FLAG_EEPROM_24C02, 0x200000u, 0x200001u, 3u, 8u, 0u, 0u },
    { "T-81576",  MDX_FLAG_EEPROM_24C02, 0x200000u, 0x200001u, 3u, 8u, 0u, 0u },
    { "T-120106", MDX_FLAG_EEPROM_24C02 | MDX_FLAG_JCART, 0x300000u, 0x380001u, 2u, 9u, 8u, 7u },
    { "T-120096", MDX_FLAG_EEPROM_24C02 | MDX_FLAG_JCART, 0x300000u, 0x380001u, 2u, 9u, 8u, 7u },
    { "T-12056",  MDX_FLAG_SSF2, 0u, 0u, 0u, 0u, 0u, 0u },
    { "MK-12056", MDX_FLAG_SSF2, 0u, 0u, 0u, 0u, 0u, 0u }
};

/* ================= LZ4-HC Block Compressor + Round-Trip Verifier ================= */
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
    uint32_t best_len = 0u, best_off = 0u;
    if (max_len < 4u) { *best_len_out = 0u; *best_off_out = 0u; return; }

    int32_t cur = head[lz4_hash4(src + pos)];
    int steps = 0;
    while (cur >= 0 && steps < LZ4_CHAIN_MAX) {
        uint32_t off = pos - (uint32_t)cur;
        if (off == 0u || off > 65535u) break;
        if (src[cur + best_len] == src[pos + best_len] &&
            src[cur] == src[pos] && src[cur + 1] == src[pos + 1] &&
            src[cur + 2] == src[pos + 2] && src[cur + 3] == src[pos + 3]) {
            uint32_t ml = 4u;
            while (ml < max_len && src[cur + ml] == src[pos + ml]) ml++;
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
    int32_t prev[GEN_PAGE_SIZE];
    for (uint32_t i = 0; i < LZ4_HASH_SIZE; i++) head[i] = -1;
    for (uint32_t i = 0; i < n; i++) prev[i] = -1;

    uint32_t pos = 0u, anchor = 0u, op = 0u;
    uint32_t mflimit = (n > 12u) ? (n - 12u) : 0u;

    while (pos < mflimit) {
        uint32_t ml = 0u, off = 0u;
        lz4_find_best(src, n, pos, head, prev, &ml, &off);
        lz4_insert(src, pos, head, prev);
        if (ml < 4u) { pos++; continue; }

        if (pos + 1u < mflimit) {
            uint32_t ml2 = 0u, off2 = 0u;
            lz4_find_best(src, n, pos + 1u, head, prev, &ml2, &off2);
            if (ml2 >= ml + 2u) { pos++; continue; }
        }

        uint32_t lit_len = pos - anchor;
        uint32_t ml_code = ml - 4u;
        uint8_t token = (uint8_t)(((lit_len >= 15u ? 15u : lit_len) << 4) |
                                  (ml_code >= 15u ? 15u : ml_code));
        if (op + 1u + lit_len / 255u + 1u + lit_len + 2u + ml_code / 255u + 1u >= dst_cap)
            return dst_cap + 1u;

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

    uint32_t lit_len = n - anchor;
    if (op + 1u + lit_len / 255u + 1u + lit_len >= dst_cap) return dst_cap + 1u;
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

static uint32_t lz4_decode_verify(const uint8_t *src, uint32_t src_len,
                                  uint8_t *dst, uint32_t dst_cap)
{
    const uint8_t *ip = src, *iend = src + src_len;
    uint8_t *op = dst, *oend = dst + dst_cap;
    while (ip < iend && op < oend) {
        uint32_t token = *ip++;
        uint32_t lit_len = token >> 4;
        if (lit_len == 15u) {
            uint8_t s;
            do { if (ip >= iend) return 0u; s = *ip++; lit_len += s; } while (s == 255u);
        }
        if (lit_len > (uint32_t)(iend - ip) || lit_len > (uint32_t)(oend - op)) return 0u;
        memcpy(op, ip, lit_len);
        ip += lit_len; op += lit_len;
        if (ip >= iend) break;
        if ((uint32_t)(iend - ip) < 2u) return 0u;
        uint32_t off = (uint32_t)ip[0] | ((uint32_t)ip[1] << 8);
        ip += 2;
        if (off == 0u || off > (uint32_t)(op - dst)) return 0u;
        uint32_t ml = (token & 0x0Fu) + 4u;
        if ((token & 0x0Fu) == 15u) {
            uint8_t s;
            do { if (ip >= iend) return 0u; s = *ip++; ml += s; } while (s == 255u);
        }
        if (ml > (uint32_t)(oend - op)) return 0u;
        const uint8_t *ref = op - off;
        while (ml--) *op++ = *ref++;
    }
    return (uint32_t)(op - dst);
}

/* ================= SMD Deinterleaver ================= */
static bool is_smd_format(const uint8_t *buf, size_t len)
{
    if (len < 512u + 16384u) return false;
    if ((len - 512u) % 16384u != 0u) return false;
    /* Classic SMD signatures: bytes 8..9 == 0xAA, 0xBB, or "SEGA" absent at $100 */
    if (buf[8] == 0xAAu && buf[9] == 0xBBu && buf[10] == 0x06u) return true;
    if (memcmp(buf + 0x100u, "SEGA", 4) != 0 && buf[1] == 0x03u) return true;
    return false;
}

static uint8_t *deinterleave_smd(const uint8_t *src, size_t src_len, size_t *out_len)
{
    size_t body = src_len - 512u;
    size_t blocks = body / 16384u;
    uint8_t *dst = (uint8_t *)malloc(body);
    if (!dst) return NULL;
    for (size_t b = 0; b < blocks; b++) {
        const uint8_t *in = src + 512u + b * 16384u;
        uint8_t *out = dst + b * 16384u;
        for (size_t i = 0; i < 8192u; i++) {
            out[i * 2u + 1u] = in[i];          /* Odd bytes first 8 KB */
            out[i * 2u + 0u] = in[8192u + i];  /* Even bytes second 8 KB */
        }
    }
    *out_len = body;
    return dst;
}

/* ================= Pack Raw Big-Endian Genesis ROM to .mdx ================= */
static int pack_rom_to_mdx(const uint8_t *rom, size_t rom_len, const char *out_path, bool force_raw)
{
    size_t padded_len = (rom_len + GEN_PAGE_MASK) & ~(size_t)GEN_PAGE_MASK;
    uint32_t num_pages = (uint32_t)(padded_len >> GEN_PAGE_SHIFT);
    if (num_pages == 0u || num_pages > 512u) {
        fprintf(stderr, "Unsupported ROM size: %zu bytes (%u pages)\n", rom_len, num_pages);
        return 1;
    }

    uint8_t *padded = (uint8_t *)calloc(1, padded_len);
    if (!padded) return 1;
    memcpy(padded, rom, rom_len);

    mdx_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic     = MDX_MAGIC;
    hdr.version   = MDX_VERSION;
    hdr.raw_size  = (uint32_t)padded_len;
    hdr.num_pages = num_pages;
    hdr.crc32     = calc_crc32(padded, padded_len);

    /* Title */
    size_t out = 0;
    bool prev_sp = false;
    const uint8_t *tsrc = padded + 0x150u;
    for (size_t i = 0; i < 48u && out < 47u; i++) {
        uint8_t c = tsrc[i];
        if (c < 0x20u || c > 0x7Eu) c = ' ';
        if (c == ' ') { if (out == 0 || prev_sp) continue; prev_sp = true; }
        else prev_sp = false;
        hdr.title[out++] = (char)c;
    }
    while (out > 0 && hdr.title[out - 1] == ' ') out--;
    hdr.title[out] = '\0';
    if (hdr.title[0] == '\0') strcpy(hdr.title, "SEGA GENESIS ROM");

    /* Region */
    bool has_u = false, has_j = false, has_e = false;
    for (size_t i = 0x1F0u; i < 0x200u && i < padded_len; i++) {
        uint8_t c = padded[i];
        if (c == 'U') has_u = true;
        else if (c == 'J') has_j = true;
        else if (c == 'E') has_e = true;
        else if (i == 0x1F0u && ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) {
            uint8_t m = (c <= '9') ? (uint8_t)(c - '0') : (uint8_t)(c - 'A' + 10);
            if (m & 4u) has_u = true;
            if (m & 1u) has_j = true;
            if (m & 8u) has_e = true;
            break;
        }
    }
    if (!has_u && has_j) hdr.flags |= MDX_FLAG_JP;
    else if (!has_u && has_e) hdr.flags |= MDX_FLAG_PAL;

    /* Product code DB */
    char prod[16];
    memcpy(prod, padded + 0x183u, 11u);
    prod[11] = '\0';
    for (size_t i = 0; i < sizeof(k_cart_db) / sizeof(k_cart_db[0]); i++) {
        size_t plen = strlen(k_cart_db[i].product_code);
        if (strncmp(prod, k_cart_db[i].product_code, plen) == 0) {
            hdr.flags |= k_cart_db[i].flags;
            if (k_cart_db[i].sram_end > 0u) {
                hdr.sram_start = k_cart_db[i].sram_start;
                hdr.sram_end   = k_cart_db[i].sram_end;
            }
            if (k_cart_db[i].eeprom_type) {
                hdr.eeprom_type    = k_cart_db[i].eeprom_type;
                hdr.eeprom_scl     = k_cart_db[i].scl;
                hdr.eeprom_sda_in  = k_cart_db[i].sda_in;
                hdr.eeprom_sda_out = k_cart_db[i].sda_out;
            }
            break;
        }
    }

    /* Standard SRAM 'RA' header */
    if (hdr.eeprom_type == 0u && padded[0x1B0u] == 'R' && padded[0x1B1u] == 'A' &&
        (padded[0x1B2u] & 0xA0u) == 0xA0u) {
        uint32_t s_start = rd_be32(padded + 0x1B4u) & 0x00FFFFFEu;
        uint32_t s_end   = rd_be32(padded + 0x1B8u) & 0x00FFFFFFu;
        if (s_end > s_start && (s_end - s_start) <= 0x100000u) {
            hdr.flags |= MDX_FLAG_SRAM;
            uint8_t stype = padded[0x1B2u] & 0x18u;
            if (stype == 0x18u)      hdr.flags |= MDX_FLAG_SRAM_ODD;
            else if (stype == 0x10u) hdr.flags |= MDX_FLAG_SRAM_EVEN;
            hdr.sram_start = s_start;
            hdr.sram_end   = s_end;
        }
    }
    if (padded_len > 0x00400000u) hdr.flags |= MDX_FLAG_SSF2;

    /* Pre-byteswap 16-bit big-endian ROM words to host little-endian */
    uint8_t *swapped = (uint8_t *)malloc(padded_len);
    if (!swapped) { free(padded); return 1; }
    for (size_t i = 0; i < padded_len; i += 2u) {
        swapped[i]      = padded[i + 1u];
        swapped[i + 1u] = padded[i];
    }

    mdx_page_desc_t *descs = (mdx_page_desc_t *)calloc(num_pages, sizeof(mdx_page_desc_t));
    uint8_t *payload = (uint8_t *)malloc(padded_len + num_pages * 16u);
    if (!descs || !payload) { free(padded); free(swapped); free(descs); free(payload); return 1; }

    uint32_t data_base = (uint32_t)(sizeof(mdx_header_t) + num_pages * sizeof(mdx_page_desc_t));
    uint32_t cur_off = 0u;
    uint32_t lz4_pages = 0u;
    uint8_t  comp_buf[GEN_PAGE_SIZE + 64u];
    uint8_t  verify_buf[GEN_PAGE_SIZE];

    for (uint32_t p = 0; p < num_pages; p++) {
        const uint8_t *pg = swapped + (size_t)p * GEN_PAGE_SIZE;
        uint32_t csz = force_raw ? (GEN_PAGE_SIZE + 1u)
                                 : lz4_hc_encode(pg, GEN_PAGE_SIZE, comp_buf, GEN_PAGE_SIZE - 32u);

        /* Align offset to 4 bytes for crisp XIP reads */
        while ((data_base + cur_off) & 3u) payload[cur_off++] = 0u;

        descs[p].offset = data_base + cur_off;
        if (csz < GEN_PAGE_SIZE - 32u) {
            /* Bit-verify round-trip decode! */
            uint32_t dsz = lz4_decode_verify(comp_buf, csz, verify_buf, GEN_PAGE_SIZE);
            if (dsz != GEN_PAGE_SIZE || memcmp(verify_buf, pg, GEN_PAGE_SIZE) != 0) {
                fprintf(stderr, "FATAL: LZ4 round-trip mismatch on page %u!\n", p);
                free(padded); free(swapped); free(descs); free(payload);
                return 1;
            }
            memcpy(payload + cur_off, comp_buf, csz);
            descs[p].comp_size = (uint16_t)csz;
            descs[p].flags     = MDX_PAGE_LZ4;
            cur_off += csz;
            lz4_pages++;
        } else {
            memcpy(payload + cur_off, pg, GEN_PAGE_SIZE);
            descs[p].comp_size = (uint16_t)GEN_PAGE_SIZE;
            descs[p].flags     = 0u;
            cur_off += GEN_PAGE_SIZE;
        }
    }

    FILE *fout = fopen(out_path, "wb");
    if (!fout) {
        perror("fopen output");
        free(padded); free(swapped); free(descs); free(payload);
        return 1;
    }
    fwrite(&hdr, sizeof(hdr), 1, fout);
    fwrite(descs, sizeof(mdx_page_desc_t), num_pages, fout);
    fwrite(payload, 1, cur_off, fout);
    fclose(fout);

    uint32_t out_total = data_base + cur_off;
    printf("[gen_pack] '%s' -> %s: %u -> %u B (%.1f%%, %u/%u LZ4 pages, flags=0x%04X)\n",
           hdr.title, out_path, (unsigned)padded_len, out_total,
           100.0 * (double)out_total / (double)padded_len,
           lz4_pages, num_pages, hdr.flags);

    free(padded);
    free(swapped);
    free(descs);
    free(payload);
    return 0;
}

/* ================= Synthetic Real M68K + Z80 Genesis Hardware Test ROM ================= */
typedef struct {
    uint8_t *buf;
    uint32_t pc;
} asm68k_t;

static void emit16(asm68k_t *a, uint16_t w) { wr_be16(a->buf + a->pc, w); a->pc += 2u; }
static void emit32(asm68k_t *a, uint32_t l) { wr_be32(a->buf + a->pc, l); a->pc += 4u; }

/* M68K tiny assembler helpers */
static void m68k_move_w_imm_absL(asm68k_t *a, uint16_t imm, uint32_t addr)
{
    emit16(a, 0x33FCu); emit16(a, imm); emit32(a, addr); /* MOVE.W #imm, (addr).L */
}
static void m68k_move_l_imm_absL(asm68k_t *a, uint32_t imm, uint32_t addr)
{
    emit16(a, 0x23FCu); emit32(a, imm); emit32(a, addr); /* MOVE.L #imm, (addr).L */
}
static void m68k_move_b_imm_absL(asm68k_t *a, uint8_t imm, uint32_t addr)
{
    emit16(a, 0x13FCu); emit16(a, imm); emit32(a, addr); /* MOVE.B #imm, (addr).L */
}

static int generate_synthetic_rom(const char *md_path, const char *mdx_path)
{
    const uint32_t rom_size = 65536u; /* 64 KB (4 x 16 KB pages) */
    uint8_t *rom = (uint8_t *)calloc(1, rom_size);
    if (!rom) return 1;

    /* 1. 68K Vector Table ($000000..$0000FF) */
    wr_be32(rom + 0x00u, 0x00FFFFFEu); /* Initial SSP */
    wr_be32(rom + 0x04u, 0x00000200u); /* Reset PC */
    wr_be32(rom + 0x70u, 0x00000F20u); /* Level 4 IRQ (H-Int) */
    wr_be32(rom + 0x78u, 0x00000F40u); /* Level 6 IRQ (V-Int) */

    /* 2. Sega Genesis ROM Header ($000100..$0001FF) */
    memcpy(rom + 0x100u, "SEGA MEGA DRIVE ", 16);
    memcpy(rom + 0x110u, "(C)RETROGO 2026 ", 16);
    memcpy(rom + 0x120u, "GENESIS SYNTHETIC TEST                          ", 48);
    memcpy(rom + 0x150u, "GENESIS SYNTHETIC TEST                          ", 48);
    memcpy(rom + 0x180u, "GM RG-00001-00", 14);
    /* Battery odd-byte SRAM at $200001..$203FFF (8 KB logical) */
    rom[0x1B0u] = 'R'; rom[0x1B1u] = 'A';
    rom[0x1B2u] = 0xF8u; rom[0x1B3u] = 0x20u;
    wr_be32(rom + 0x1B4u, 0x00200001u);
    wr_be32(rom + 0x1B8u, 0x00203FFFu);
    memcpy(rom + 0x1F0u, "U               ", 16);

    /* 3. Tile patterns at ROM $002000 (16 tiles x 32 B = 512 B) for 68K->VRAM DMA */
    for (int t = 0; t < 16; t++) {
        uint8_t *tp = rom + 0x2000u + (uint32_t)(t * 32);
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 4; x++) {
                uint8_t p0 = (uint8_t)(((t + x * 2 + y) & 7) + 1);
                uint8_t p1 = (uint8_t)(((t + x * 2 + 1 + y) & 7) + 1);
                if (t == 0) { p0 = 0; p1 = 0; } /* Tile 0 transparent */
                if (t == 15) { p0 = 0x0Eu; p1 = 0x0Fu; } /* S/H operator test tile */
                tp[y * 4 + x] = (uint8_t)((p0 << 4) | p1);
            }
        }
    }

    /* 4. Z80 Sound Program at ROM $001000 (sets YM2612 FM + Timer A + PSG tone + PSG White Noise) */
    static const uint8_t k_z80_prog[] = {
        0xF3,                   /* DI */
        0x31, 0xF0, 0x1F,       /* LD SP, 0x1FF0 */
        /* Write YM2612 CH0 FM patch: */
        0x21, 0x00, 0x40,       /* LD HL, 0x4000 (YM port 0 addr) */
        0x36, 0xB4, 0x23, 0x36, 0xC0, 0x2B, /* Reg B4 = C0 (Pan L+R) */
        0x36, 0xB0, 0x23, 0x36, 0x07, 0x2B, /* Reg B0 = 07 (Algo 7: all 4 carriers) */
        0x36, 0x30, 0x23, 0x36, 0x01, 0x2B, /* S1 MUL=1 */
        0x36, 0x40, 0x23, 0x36, 0x10, 0x2B, /* S1 TL=16 */
        0x36, 0x50, 0x23, 0x36, 0x1F, 0x2B, /* S1 AR=31 */
        0x36, 0x60, 0x23, 0x36, 0x04, 0x2B, /* S1 DR=4 */
        0x36, 0x80, 0x23, 0x36, 0x26, 0x2B, /* S1 SL=2, RR=6 */
        0x36, 0xA4, 0x23, 0x36, 0x22, 0x2B, /* CH0 Block=4, Fnum hi=2 */
        0x36, 0xA0, 0x23, 0x36, 0x84, 0x2B, /* CH0 Fnum lo=84 */
        0x36, 0x24, 0x23, 0x36, 0xF0, 0x2B, /* Timer A MSB */
        0x36, 0x25, 0x23, 0x36, 0x00, 0x2B, /* Timer A LSB */
        0x36, 0x27, 0x23, 0x36, 0x15, 0x2B, /* Start Timer A + enable flag + clear */
        0x36, 0x28, 0x23, 0x36, 0xF0, 0x2B, /* Key ON CH0 all 4 slots! */
        /* Write SN76489 PSG Tone 0 + White Noise ($7F11): */
        0x21, 0x11, 0x7F,       /* LD HL, 0x7F11 */
        0x36, 0x8A,             /* Tone 0 low = 0xA */
        0x36, 0x08,             /* Tone 0 hi  = 0x08 (period 0x8A) */
        0x36, 0x94,             /* Tone 0 vol = 4 */
        0x36, 0xE5,             /* Noise: WHITE noise (bit2=1), rate 1 */
        0x36, 0xF4,             /* Noise vol = 4 */
        /* Increment ZRAM heartbeat at $1800 in a loop */
        0x21, 0x00, 0x18,       /* LD HL, 0x1800 */
        0x34,                   /* INC (HL) */
        0x18, 0xFD              /* JR -3 */
    };
    memcpy(rom + 0x1000u, k_z80_prog, sizeof(k_z80_prog));

    /* 5. Main 68K Program at $000200 */
    asm68k_t a = { rom, 0x0200u };

    /* Cheat target constant word at $000F00 = 0x1234 (read into $FF0020 every frame!) */
    wr_be16(rom + 0x0F00u, 0x1234u);

    /* Test WRAM mirror ($E00010 -> read at $FF0010) and TAS non-writeback ($FF0012) */
    m68k_move_w_imm_absL(&a, 0xCAFEu, 0x00E00010u);
    m68k_move_b_imm_absL(&a, 0x55u,   0x00FF0012u);
    emit16(&a, 0x4AF9u); emit32(&a, 0x00FF0012u); /* TAS ($FF0012).L -> must stay 0x55 on MD! */

    /* Test SRAM odd-byte write ($200001 = 0xA5, $200003 = 0x5A) */
    m68k_move_b_imm_absL(&a, 0x01u, 0x00A130F1u);
    m68k_move_b_imm_absL(&a, 0xA5u, 0x00200001u);
    m68k_move_b_imm_absL(&a, 0x5Au, 0x00200003u);

    /* Setup VDP registers (H40, Display+VInt+DMA, H-Int every 32 lines, Plane A/B/Win/SAT) */
    static const uint16_t k_vdp_init[] = {
        0x8014u, /* Reg0: H-Int enable + Mode 5 */
        0x8174u, /* Reg1: Display ON, V-Int ON, DMA ON, V28 */
        0x8230u, /* Reg2: Plane A @ $C000 */
        0x8334u, /* Reg3: Window  @ $D000 */
        0x8407u, /* Reg4: Plane B @ $E000 */
        0x8578u, /* Reg5: SAT     @ $F000 */
        0x8701u, /* Reg7: Backdrop = CRAM[1] */
        0x8A1Fu, /* Reg10: H-Int every 32 lines */
        0x8B03u, /* Reg11: Line H-Scroll */
        0x8C89u, /* Reg12: H40 (320px) + Shadow/Highlight ON! */
        0x8D3Eu, /* Reg13: HScroll @ $F800 */
        0x8F02u, /* Reg15: Auto-inc = 2 */
        0x9001u, /* Reg16: 64x32 plane */
        0x9100u, /* Reg17: Window H=0 */
        0x9202u  /* Reg18: Window V=top 2 rows (16px) */
    };
    for (size_t i = 0; i < sizeof(k_vdp_init) / sizeof(k_vdp_init[0]); i++) {
        m68k_move_w_imm_absL(&a, k_vdp_init[i], 0x00C00004u);
    }

    /* Load CRAM palette (16 colors x 4 palettes) */
    m68k_move_l_imm_absL(&a, 0xC0000000u, 0x00C00004u); /* CRAM write addr 0 */
    static const uint16_t k_pal[16] = {
        0x0000, 0x0420, 0x000E, 0x00E0, 0x0E00, 0x00EE, 0x0EE0, 0x0E0E,
        0x0EEE, 0x0888, 0x006E, 0x06E0, 0x0E60, 0x0AE6, 0x0CCC, 0x0FFF
    };
    for (int p = 0; p < 4; p++) {
        for (int c = 0; c < 16; c++) {
            uint16_t col = (uint16_t)((k_pal[c] ^ (p * 0x0222)) & 0x0EEEu);
            m68k_move_w_imm_absL(&a, col, 0x00C00000u);
        }
    }

    /* 68K -> VRAM DMA: upload 16 tiles (256 words) from ROM $002000 to VRAM $0000 */
    m68k_move_w_imm_absL(&a, 0x9300u, 0x00C00004u); /* DMA len lo = 0x00 */
    m68k_move_w_imm_absL(&a, 0x9401u, 0x00C00004u); /* DMA len hi = 0x01 (256 words) */
    m68k_move_w_imm_absL(&a, 0x9500u, 0x00C00004u); /* DMA src lo = 0x00 */
    m68k_move_w_imm_absL(&a, 0x9610u, 0x00C00004u); /* DMA src mid = 0x10 ($2000>>1 = $1000) */
    m68k_move_w_imm_absL(&a, 0x9700u, 0x00C00004u); /* DMA src hi = 0x00 (68K DMA) */
    m68k_move_l_imm_absL(&a, 0x40000080u, 0x00C00004u); /* Trigger VRAM DMA @ $0000 */

    /* Fill Plane B ($E000), Plane A ($C000), Window ($D000) using simple 68K loops */
    /* Plane B @ $E000: 64*32 = 2048 words of tile 2 (low prio) */
    m68k_move_l_imm_absL(&a, 0x60000003u, 0x00C00004u); /* VRAM write $E000 */
    emit16(&a, 0x303Cu); emit16(&a, 2047u);              /* MOVE.W #2047, D0 */
    emit16(&a, 0x33FCu); emit16(&a, 0x2002u); emit32(&a, 0x00C00000u); /* pal1 tile 2 */
    emit16(&a, 0x51C8u); emit16(&a, 0xFFF6u);            /* DBRA D0, -10 */

    /* Plane A @ $C000: 64*32 = 2048 words of tile 3 (high prio every odd col) */
    m68k_move_l_imm_absL(&a, 0x40000003u, 0x00C00004u); /* VRAM write $C000 */
    emit16(&a, 0x303Cu); emit16(&a, 1023u);              /* MOVE.W #1023, D0 */
    emit16(&a, 0x33FCu); emit16(&a, 0x0003u); emit32(&a, 0x00C00000u); /* low tile 3 */
    emit16(&a, 0x33FCu); emit16(&a, 0x8004u); emit32(&a, 0x00C00000u); /* hi  tile 4 */
    emit16(&a, 0x51C8u); emit16(&a, 0xFFEEu);            /* DBRA D0, -18 */

    /* Window @ $D000: top 2 rows = 128 words of hi-prio tile 5 */
    m68k_move_l_imm_absL(&a, 0x50000003u, 0x00C00004u); /* VRAM write $D000 */
    emit16(&a, 0x303Cu); emit16(&a, 127u);
    emit16(&a, 0x33FCu); emit16(&a, 0xC005u); emit32(&a, 0x00C00000u); /* hi pal2 tile 5 */
    emit16(&a, 0x51C8u); emit16(&a, 0xFFF6u);

    /* SAT @ $F000: 2 sprites (normal hi sprite + S/H operator sprite!) */
    m68k_move_l_imm_absL(&a, 0x70000003u, 0x00C00004u); /* VRAM write $F000 */
    /* Sprite 0: Y=180 (screen y=52), 2x2, link=1, hi pal1 tile 6, X=200 (screen x=72) */
    m68k_move_w_imm_absL(&a, 180u,    0x00C00000u);
    m68k_move_w_imm_absL(&a, 0x0501u, 0x00C00000u);
    m68k_move_w_imm_absL(&a, 0xA006u, 0x00C00000u);
    m68k_move_w_imm_absL(&a, 200u,    0x00C00000u);
    /* Sprite 1: Y=184, 2x2, link=0, hi pal3 S/H operator tile 15, X=208 */
    m68k_move_w_imm_absL(&a, 184u,    0x00C00000u);
    m68k_move_w_imm_absL(&a, 0x0500u, 0x00C00000u);
    m68k_move_w_imm_absL(&a, 0xE00Fu, 0x00C00000u);
    m68k_move_w_imm_absL(&a, 208u,    0x00C00000u);

    /* Upload Z80 sound driver from ROM $001000 -> ZRAM $A00000 */
    m68k_move_w_imm_absL(&a, 0x0100u, 0x00A11100u); /* BUSREQ = 1 */
    m68k_move_w_imm_absL(&a, 0x0100u, 0x00A11200u); /* RESET  = release */
    /* Copy 128 bytes: LEA $1000, A0; LEA $A00000, A1; MOVE.W #127, D0; loop: MOVE.B (A0)+,(A1)+; DBRA */
    emit16(&a, 0x41F9u); emit32(&a, 0x00001000u);
    emit16(&a, 0x43F9u); emit32(&a, 0x00A00000u);
    emit16(&a, 0x303Cu); emit16(&a, 127u);
    emit16(&a, 0x12D8u);                          /* MOVE.B (A0)+, (A1)+ */
    emit16(&a, 0x51C8u); emit16(&a, 0xFFFCu);     /* DBRA D0, -4 */
    m68k_move_w_imm_absL(&a, 0x0000u, 0x00A11200u); /* Pulse Z80 RESET */
    m68k_move_w_imm_absL(&a, 0x0000u, 0x00A11100u); /* Release BUSREQ */
    m68k_move_w_imm_absL(&a, 0x0100u, 0x00A11200u); /* Start Z80! */

    /* Configure Joypad Port 1 TH pin as output ($A10009 = $40) */
    m68k_move_b_imm_absL(&a, 0x40u, 0x00A10009u);

    /* Main loop: STOP #$2000 (enable IRQs & wait for VBlank), read ROM cheat word, animate! */
    uint32_t loop_pc = a.pc;
    emit16(&a, 0x4E72u); emit16(&a, 0x2000u);     /* STOP #$2000 */
    /* Copy ROM[$0F00] -> WRAM[$FF0020] (for Game Genie / PAR ROM cheat verification!) */
    emit16(&a, 0x33F9u); emit32(&a, 0x00000F00u); emit32(&a, 0x00FF0020u);
    /* Write animated HScroll to VRAM $F800 */
    m68k_move_l_imm_absL(&a, 0x78000003u, 0x00C00004u);
    emit16(&a, 0x33F9u); emit32(&a, 0x00FF0004u); emit32(&a, 0x00C00000u);
    /* BRA loop_pc */
    emit16(&a, 0x6000u);
    emit16(&a, (uint16_t)(int16_t)((int32_t)loop_pc - (int32_t)a.pc));

    if (a.pc >= 0x0F00u) {
        fprintf(stderr, "FATAL: synthetic boot code overflowed 0x0F00 (pc=0x%X)\n", a.pc);
        free(rom);
        return 1;
    }

    /* H-Int handler at $000F20: ADDQ.W #1, ($FF0008).L; RTE */
    a.pc = 0x0F20u;
    emit16(&a, 0x5279u); emit32(&a, 0x00FF0008u);
    emit16(&a, 0x4E73u);

    /* V-Int handler at $000F40: ADDQ.W #1, ($FF0004).L; read 6-btn pad -> $FF0030; RTE */
    a.pc = 0x0F40u;
    emit16(&a, 0x5279u); emit32(&a, 0x00FF0004u);
    /* Toggle TH 3 times to reach 6-button phase 3 and read MXYZ into $FF0030 */
    m68k_move_b_imm_absL(&a, 0x00u, 0x00A10003u); /* low */
    m68k_move_b_imm_absL(&a, 0x40u, 0x00A10003u); /* rise 1 */
    m68k_move_b_imm_absL(&a, 0x00u, 0x00A10003u); /* low */
    m68k_move_b_imm_absL(&a, 0x40u, 0x00A10003u); /* rise 2 */
    m68k_move_b_imm_absL(&a, 0x00u, 0x00A10003u); /* low (phase 2 -> ?0SA 0000) */
    emit16(&a, 0x13F9u); emit32(&a, 0x00A10003u); emit32(&a, 0x00FF0031u);
    m68k_move_b_imm_absL(&a, 0x40u, 0x00A10003u); /* rise 3 (phase 3 -> ?1CB MXYZ) */
    emit16(&a, 0x13F9u); emit32(&a, 0x00A10003u); emit32(&a, 0x00FF0030u);
    m68k_move_b_imm_absL(&a, 0x00u, 0x00A10003u); /* low (phase 3 -> ?0SA 1111) */
    emit16(&a, 0x13F9u); emit32(&a, 0x00A10003u); emit32(&a, 0x00FF0032u);
    m68k_move_b_imm_absL(&a, 0x40u, 0x00A10003u); /* rise 4 -> back to phase 0 */
    emit16(&a, 0x4E73u); /* RTE */

    if (md_path) {
        FILE *f = fopen(md_path, "wb");
        if (!f) { perror("fopen synthetic .md"); free(rom); return 1; }
        fwrite(rom, 1, rom_size, f);
        fclose(f);
        printf("[gen_pack] Generated synthetic 64 KB Genesis ROM: %s\n", md_path);
    }

    int rc = 0;
    if (mdx_path) {
        rc = pack_rom_to_mdx(rom, rom_size, mdx_path, false);
    }
    free(rom);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "--synthetic") == 0) {
        const char *md_path  = argv[2];
        const char *mdx_path = (argc >= 5 && strcmp(argv[3], "--mdx") == 0) ? argv[4] : NULL;
        return generate_synthetic_rom(md_path, mdx_path);
    }

    if (argc < 3) {
        fprintf(stderr, "Usage:\n"
                        "  %s <input.md|.bin|.smd> <output.mdx> [--raw]\n"
                        "  %s --synthetic <output.md> [--mdx <output.mdx>]\n",
                        argv[0], argv[0]);
        return 1;
    }

    bool force_raw = (argc >= 4 && strcmp(argv[3], "--raw") == 0);
    FILE *fin = fopen(argv[1], "rb");
    if (!fin) { perror("fopen input"); return 1; }
    fseek(fin, 0, SEEK_END);
    long fsz = ftell(fin);
    fseek(fin, 0, SEEK_SET);
    if (fsz <= 512 || fsz > 16 * 1024 * 1024) {
        fprintf(stderr, "Invalid input ROM size: %ld\n", fsz);
        fclose(fin);
        return 1;
    }
    size_t raw_len = (size_t)fsz;
    uint8_t *raw = (uint8_t *)malloc(raw_len);
    if (!raw || fread(raw, 1, raw_len, fin) != raw_len) {
        fprintf(stderr, "Failed to read input ROM\n");
        fclose(fin);
        free(raw);
        return 1;
    }
    fclose(fin);

    uint8_t *rom = raw;
    size_t rom_len = raw_len;
    if (is_smd_format(raw, raw_len)) {
        printf("[gen_pack] Detected .smd interleaved ROM -> deinterleaving...\n");
        rom = deinterleave_smd(raw, raw_len, &rom_len);
        free(raw);
        if (!rom) return 1;
    }

    int rc = pack_rom_to_mdx(rom, rom_len, argv[2], force_raw);
    free(rom);
    return rc;
}
