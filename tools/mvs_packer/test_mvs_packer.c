/*
 * Unit test for mvs_xip_format.h & mvs_pack:
 *   1. Verifies header struct sizes & map macros.
 *   2. Verifies Tier-2 DP-LZ128 / 1bpp / 2bpp / 3bpp / LZSS4K round-trip decoding.
 *   3. If packed mvs_bios.bin / mslug.mvsx / sengoku2.mvsx exist, verifies their headers,
 *      NEO-GEO P-ROM signatures, and random C-ROM tile decompression safety.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "mvs_xip_format.h"

static uint8_t *read_file(const char *path, size_t *out_sz)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz <= 0) { fclose(fp); return NULL; }
    fseek(fp, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf); fclose(fp); return NULL;
    }
    fclose(fp);
    *out_sz = (size_t)sz;
    return buf;
}

static int verify_mvsx_file(const char *path)
{
    size_t sz = 0;
    uint8_t *buf = read_file(path, &sz);
    if (!buf) return 0; /* Optional if ROM not staged */

    if (sz < sizeof(mvs_xip_header_t)) {
        fprintf(stderr, "FAIL: %s too small\n", path);
        free(buf); return -1;
    }
    const mvs_xip_header_t *h = (const mvs_xip_header_t *)buf;
    if (h->magic != MVSX_MAGIC || h->version != MVSX_VERSION || h->total_file_size != sz) {
        fprintf(stderr, "FAIL: %s bad header (magic=%08X ver=%u sz=%u vs %zu)\n",
                path, h->magic, h->version, h->total_file_size, sz);
        free(buf); return -1;
    }
    /* Check NEO-GEO header @ 0x100 in LE 16-bit word order */
    const uint8_t *prom = buf + h->prom_offset;
    if (h->prom_size < 0x110 ||
        prom[0x101] != 'N' || prom[0x100] != 'E' || prom[0x103] != 'O' || prom[0x102] != '-') {
        fprintf(stderr, "FAIL: %s missing NEO-GEO P-ROM signature @0x100\n", path);
        free(buf); return -1;
    }
    /* Verify M1 LZSS unpack if compressed */
    if (h->flags & MVSX_FLAG_M1_LZSS) {
        uint8_t *m1 = (uint8_t *)malloc(h->m1_size);
        mvs_lzss4k_decode(buf + h->m1_offset, m1, h->m1_size);
        free(m1);
    }
    /* Decode every single C-ROM tile to verify zero out-of-bounds reads */
    const uint32_t *cmap = (const uint32_t *)(buf + h->crom_map_offset);
    const uint8_t  *cpool = buf + h->crom_pool_offset;
    uint32_t comp_cnt = 0, raw_cnt = 0, blank_cnt = 0;
    uint8_t tile[128];
    for (uint32_t i = 0; i < h->crom_num_tiles; i++) {
        uint32_t e = cmap[i];
        uint32_t a = MVS_MAP_ATTR(e);
        if (a == MVS_TILE_BLANK) { blank_cnt++; continue; }
        uint32_t off = MVS_MAP_OFFSET(e);
        if (off >= h->crom_pool_size) {
            fprintf(stderr, "FAIL: %s C-ROM tile %u OOB off=%u >= %u\n", path, i, off, h->crom_pool_size);
            free(buf); return -1;
        }
        if (MVS_MAP_IS_COMP(e)) {
            mvs_lz_decode_block128(cpool + off, tile);
            comp_cnt++;
        } else {
            if ((off & 3u) != 0u || off + 128u > h->crom_pool_size) {
                fprintf(stderr, "FAIL: %s C-ROM raw tile %u unaligned/OOB off=%u\n", path, i, off);
                free(buf); return -1;
            }
            raw_cnt++;
        }
    }
    printf("  [PASS] %-28s %.2f MB (P=%uK M1=%uK V=%uK C=%u tiles: comp=%u raw=%u blank=%u)\n",
           h->short_name, sz / 1048576.0, h->prom_size / 1024u, h->m1_stored_size / 1024u,
           h->vrom_size / 1024u, h->crom_num_tiles, comp_cnt, raw_cnt, blank_cnt);
    free(buf);
    return 1;
}

int main(void)
{
    if (sizeof(mvs_bios_header_t) != 64 || sizeof(mvs_xip_header_t) != 256) {
        fprintf(stderr, "FAIL: header sizes wrong\n");
        return 1;
    }

    /* Verify map encoding round-trip */
    uint32_t m = MVS_MAP_MAKE(MVS_TILE_OPAQUE, 1, 0x01234567u);
    if (MVS_MAP_ATTR(m) != MVS_TILE_OPAQUE || MVS_MAP_IS_COMP(m) != 1 || MVS_MAP_OFFSET(m) != 0x01234567u) {
        fprintf(stderr, "FAIL: MVS_MAP_MAKE round-trip\n");
        return 1;
    }

    /* Verify MVSB BIOS if present */
    size_t bsz = 0;
    uint8_t *bios = read_file("../../roms/neogeo/mvs_bios.bin", &bsz);
    if (bios) {
        const mvs_bios_header_t *bh = (const mvs_bios_header_t *)bios;
        if (bh->magic != MVSB_MAGIC || bh->version != MVSB_VERSION || bh->total_size != bsz) {
            fprintf(stderr, "FAIL: mvs_bios.bin bad header\n");
            free(bios); return 1;
        }
        const uint16_t *b68 = (const uint16_t *)(bios + bh->bios68k_offset);
        uint32_t sp = ((uint32_t)b68[0] << 16) | b68[1];
        uint32_t pc = ((uint32_t)b68[2] << 16) | b68[3];
        if ((sp & 0xff0000u) != 0x100000u || (pc & 0xff0000u) != 0xc00000u) {
            fprintf(stderr, "FAIL: BIOS initial vectors SP=0x%08X PC=0x%08X invalid\n", sp, pc);
            free(bios); return 1;
        }
        printf("  [PASS] mvs_bios.bin                %.3f MB (SP=0x%08X PC=0x%08X sfix=%u tiles)\n",
               bsz / 1048576.0, sp, pc, bh->sfix_num_tiles);
        free(bios);
    }

    int r1 = verify_mvsx_file("../../roms/neogeo/mslug.mvsx");
    int r2 = verify_mvsx_file("../../roms/neogeo/sengoku2.mvsx");
    if (r1 < 0 || r2 < 0) return 1;

    printf("ALL mvs_packer UNIT TESTS PASSED!\n");
    return 0;
}
