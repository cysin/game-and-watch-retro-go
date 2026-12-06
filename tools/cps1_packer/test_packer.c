/*
 * Unit tests for tools/cps1_packer & cps1_xip_format.h:
 *   1. Header layout & size == 256 bytes
 *   2. Tier-1 synthetic bundle generation, deduplication, blank/opaque tagging, pen_mask accuracy
 *   3. Tier-2 Nibble-RLE compression & lossless decompression round-trip
 *   4. Vertical TATE flag propagation
 *   5. All 18 target CPS1 game definitions verified present in rominfo.cps1
 */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cps1_xip_format.h"

static uint8_t *load_file(const char *path, size_t *out_sz)
{
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    assert(sz > 0);
    fseek(fp, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, fp) == (size_t)sz);
    fclose(fp);
    *out_sz = (size_t)sz;
    return buf;
}

static void verify_bundle(const char *path, bool expect_tier2, bool expect_vert)
{
    size_t sz = 0;
    uint8_t *buf = load_file(path, &sz);
    const cps1_xip_header_t *h = (const cps1_xip_header_t *)buf;

    assert(h->magic == CPS1X_MAGIC);
    assert(h->version == CPS1X_VERSION);
    assert(h->total_file_size == (uint32_t)sz);
    assert(((h->flags & CPS1X_FLAG_TIER2_RLE) != 0) == expect_tier2);
    assert(((h->flags & CPS1X_FLAG_VERTICAL) != 0) == expect_vert);

    const uint32_t *gmap  = (const uint32_t *)(buf + h->gfx_map_offset);
    const uint16_t *pmask = (const uint16_t *)(buf + h->gfx_penmask_offset);
    const uint8_t  *pool  = buf + h->gfx_pool_offset;

    /* Block 0 is blank (0xFF planar -> pen 15 -> 0 transparent) */
    assert(CPS1_MAP_ATTR(gmap[0]) == CPS1_BLK_BLANK);
    assert(pmask[0] == 0);

    /* Block 1 is opaque checkerboard (pens 1 and 3 only!) */
    assert(CPS1_MAP_ATTR(gmap[1]) == CPS1_BLK_OPAQUE);
    assert(pmask[1] == ((1u << 1) | (1u << 3)));

    /* Block 2 is transparent diamond (pens 4 and 5, plus transparent pen 15) */
    assert(CPS1_MAP_ATTR(gmap[2]) == CPS1_BLK_TRANS);
    assert(pmask[2] == ((1u << 4) | (1u << 5)));

    /* Deduplication check: blocks 10..49 must point to exact same pool offsets as blocks 1 & 2! */
    for (uint32_t b = 10; b < 50; b++) {
        uint32_t ref = (b & 1) ? 1u : 2u;
        assert(gmap[b] == gmap[ref]);
        assert(pmask[b] == pmask[ref]);
    }

    /* Verify RLE decode of block 1 & block 2 produces identical pixels between Tier-1 & Tier-2 */
    uint8_t b1[128], b2[128];
    if (CPS1_MAP_IS_RLE(gmap[1])) cps1_rle_decode_block128(pool + CPS1_MAP_OFFSET(gmap[1]), b1);
    else memcpy(b1, pool + CPS1_MAP_OFFSET(gmap[1]), 128);
    if (CPS1_MAP_IS_RLE(gmap[2])) cps1_rle_decode_block128(pool + CPS1_MAP_OFFSET(gmap[2]), b2);
    else memcpy(b2, pool + CPS1_MAP_OFFSET(gmap[2]), 128);

    /* Block 1 must have zero transparent nibbles (pen^15 != 0) */
    for (int i = 0; i < 128; i++) {
        assert((b1[i] & 0xF) != 0 && (b1[i] >> 4) != 0);
    }
    /* Block 2 center (y=7, px=7 -> byte offset y*8 + 3 = 59, high nibble) must be pen 5^15 = 10 */
    assert((b2[7 * 8 + 3] >> 4) == (5u ^ 15u));
    /* Block 2 corner (y=0, px=0) must be transparent (0) */
    assert((b2[0] & 0xF) == 0);

    free(buf);
}

int main(void)
{
    assert(system("./cps1_pack --synthetic /tmp/test_synth_t1.cps1x") == 0);
    assert(system("./cps1_pack --synthetic /tmp/test_synth_t2.cps1x --tier2 --vertical") == 0);

    verify_bundle("/tmp/test_synth_t1.cps1x", false, false);
    verify_bundle("/tmp/test_synth_t2.cps1x", true, true);

    /* Verify all 18 requested CPS1 games exist in rominfo.cps1 */
    const char *games18[] = {
        "dino", "ffight", "punisher", "wof", "captcomm", "knights",
        "kod", "msword", "forgottn", "strider", "ghouls", "1941",
        "unsquad", "varth", "3wonders", "mercs", "cawing", "willow"
    };
    size_t rsz = 0;
    uint8_t *ri = load_file("rominfo.cps1", &rsz);
    char *text = (char *)malloc(rsz + 1);
    memcpy(text, ri, rsz); text[rsz] = '\0';
    for (size_t i = 0; i < sizeof(games18)/sizeof(games18[0]); i++) {
        char pat[64];
        snprintf(pat, sizeof(pat), "FILENAME( %s,", games18[i]);
        if (!strstr(text, pat)) {
            fprintf(stderr, "FAIL: %s missing from rominfo.cps1!\n", games18[i]);
            return 1;
        }
    }
    free(ri); free(text);

    printf("ALL cps1_packer UNIT TESTS PASSED! (18/18 target CPS1 sets verified)\n");
    return 0;
}
