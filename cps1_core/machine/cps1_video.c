/*
 * CPS1 Ultra-Fast ITCM+DTCM 16-Scanline Strip RGB565 Software Renderer
 *
 * STM32H7B0 memory placement:
 *   - .dtcm_emu (0-wait DTCM):
 *       cps1_pal565[3072]     =  6,144 B (OBJ/S1/S2/S3 stored in pen^15 order for zero-XOR blit!)
 *       cps1_strip[16 * 384]  = 12,288 B (0-wait local strip framebuffer!)
 *   - .itcm_emu (0-wait ITCM):
 *       All 4bpp tile/sprite blitters, Tier-2 2-way tile cache lookup, & 6:5 / TATE / YOKO blitters!
 *   - AXI RAM_EMU (dynamic pool from _CPS1_FREE_RAM_START):
 *       Optional Tier-2 Nibble-RLE 2-way set-associative 128-byte tile cache (up to 192 KB!)
 *   - OSPI XIP Flash (0 B RAM!):
 *       gfx_map[], gfx_penmask[], gfx_pool[], stars[]
 */

#include <string.h>
#include "cps1.h"

#ifdef TARGET_GNW
#define VID_ITCM_FN  __attribute__((section(".itcm_emu")))
#define VID_DTCM_VAR __attribute__((section(".dtcm_emu")))
#else
#define VID_ITCM_FN
#define VID_DTCM_VAR
#endif

/* CPS-A register byte offsets in cps1_output[] */
#define CPS1_OBJ_BASE        0x00
#define CPS1_SCROLL1_BASE    0x02
#define CPS1_SCROLL2_BASE    0x04
#define CPS1_SCROLL3_BASE    0x06
#define CPS1_OTHER_BASE      0x08
#define CPS1_PALETTE_BASE    0x0a
#define CPS1_SCROLL1_SCROLLX 0x0c
#define CPS1_SCROLL1_SCROLLY 0x0e
#define CPS1_SCROLL2_SCROLLX 0x10
#define CPS1_SCROLL2_SCROLLY 0x12
#define CPS1_SCROLL3_SCROLLX 0x14
#define CPS1_SCROLL3_SCROLLY 0x16
#define CPS1_STARS1_SCROLLX  0x18
#define CPS1_STARS1_SCROLLY  0x1a
#define CPS1_STARS2_SCROLLX  0x1c
#define CPS1_STARS2_SCROLLY  0x1e
#define CPS1_VIDEO_CONTROL   0x22
#define CPS1_ROWSCROLL_OFFS  0x20

#define CPS1_SCROLL_MASK     (((~0x3fffu) & 0x3ffffu) >> 1)
#define CPS1_OTHER_MASK      (((~0x07ffu) & 0x3ffffu) >> 1)
#define CPS1_PALETTE_MASK    (((~0x07ffu) & 0x3ffffu) >> 1)
#define CPS1_OBJ_MASK        (((~0x07ffu) & 0x3ffffu) >> 1)

#define CPS1_MAX_OBJ         256
#define CPS1_VISIBLE_X0      64
#define CPS1_VISIBLE_Y0      16
#define CPS1_VIS_W           384
#define CPS1_VIS_H           224
#define STRIP_H              16

#define cps_port(off)        (cps1_output[((off) & 0xfeu) >> 1])

/* ---- DTCM hot buffers (30,720 B total: pal565 + strip + Tier-2 tile cache tags) ---- */
static uint16_t cps1_pal565[6 * 32 * 16] VID_DTCM_VAR;
static uint16_t cps1_strip[STRIP_H * CPS1_VIS_W] VID_DTCM_VAR __attribute__((aligned(16)));

/* ---- AXI SRAM cold/medium state ---- */
static uint16_t cps1_old_pal[6 * 32 * 16];
static uint8_t  cps1_pal_dirty_all;

typedef struct {
    int16_t  sx;
    int16_t  sy;
    uint32_t code;
    uint16_t attr;
    uint16_t pad;
} cps1_obj_t;

static cps1_obj_t cps1_obj_latch[CPS1_MAX_OBJ];
static int32_t    cps1_obj_count;

/* Flattened per-sprite draw list expanded for multi-tile sprites (y-filtered per strip!) */
#define MAX_FLAT_OBJS 1024
typedef struct {
    int16_t  sx;   /* 0..511 screen space (visible 64..447) */
    int16_t  sy;   /* 0..511 screen space (visible 16..239) */
    uint32_t code;
    uint16_t attr;
    uint16_t pad;
} cps1_flat_obj_t;

static cps1_flat_obj_t flat_objs[MAX_FLAT_OBJS];
static int32_t         flat_obj_count;

/* Cached pointers into XIP ROM */
static const uint32_t *gfx_map;
static const uint16_t *gfx_penmask;
static const uint8_t  *gfx_pool;
static const uint8_t  *stars_rom;
static uint32_t        gfx_num_blocks;
static uint16_t        s1_start, s1_end;
static uint16_t        s2_start, s2_end;
static uint16_t        s3_start, s3_end;
static uint32_t        obj_min_blk;
static uint32_t        obj_s1_lo, obj_s1_hi;
static uint32_t        obj_s3_lo, obj_s3_hi;
static uint8_t         obj_mask_scroll;
static uint8_t         gfx_is_tier2;
static uint8_t         gfx_is_lz;
static uint8_t         has_stars;
static uint8_t         bank_s1, bank_s2, bank_s3;
static uint32_t        hdr_flags;

/* Tier-2 Nibble-RLE 2-way set-associative 128-byte tile cache */
#define TC_MAX_SETS 1024 /* Up to 2048 blocks = 256 KB */
typedef struct {
    uint32_t tag[2];
    uint8_t  lru;
    uint8_t  pad[3];
} tc_set_t;

static tc_set_t tc_meta[TC_MAX_SETS] VID_DTCM_VAR;
static uint8_t *tc_data;
static uint32_t tc_set_mask;
static uint32_t tc_hits;
static uint32_t tc_misses;
static uint8_t  tc_scratch[128];

/* Priority masks (stored both original pen space 0..14 and inverted pen^15 space 1..15) */
static uint16_t prio_orig[4];
static uint16_t prio_inv[4];

static inline uint16_t *cps1_gfx_base(uint16_t reg_off, uint32_t word_mask)
{
    uint32_t base = ((uint32_t)cps_port(reg_off) << 7) & word_mask;
    if (base >= 0x18000u) base &= 0x17fffu;
    return &cps1_gfxram[base];
}

/* Convert CPS1 16-bit BRGB palette word -> RGB565 */
static inline uint16_t cps1_color_to_rgb565(uint16_t v)
{
    uint32_t bright = 0x0fu + (((uint32_t)(v >> 12) & 0x0fu) << 1); /* 15..45 */
    uint32_t r = ((uint32_t)(v >> 8) & 0x0fu) * bright; /* 0..675 */
    uint32_t g = ((uint32_t)(v >> 4) & 0x0fu) * bright;
    uint32_t b = ((uint32_t)(v)      & 0x0fu) * bright;
    /* Map 0..675 -> 5/6/5 bits: (c * 31 + 337) / 675 ≈ (c * 47) >> 10, (c * 63 + 337) / 675 ≈ (c * 96) >> 10 */
    uint32_t r5 = (r * 47u + 512u) >> 10; if (r5 > 31u) r5 = 31u;
    uint32_t g6 = (g * 95u + 512u) >> 10; if (g6 > 63u) g6 = 63u;
    uint32_t b5 = (b * 47u + 512u) >> 10; if (b5 > 31u) b5 = 31u;
    return (uint16_t)((r5 << 11) | (g6 << 5) | b5);
}

static void cps1_build_palette(void)
{
    uint16_t *pal_ram = cps1_gfx_base(CPS1_PALETTE_BASE, CPS1_PALETTE_MASK);
    int force = cps1_pal_dirty_all;
    cps1_pal_dirty_all = 0;

    /* Pages 0..3 (OBJ, S1, S2, S3): store at (pen ^ 15) so 4bpp nibbles index with ZERO XOR! */
    for (uint32_t ofs = 0; ofs < 4u * 32u * 16u; ofs++) {
        if ((ofs & 0x0fu) == 0x0fu) continue;
        uint16_t v = pal_ram[ofs];
        if (force || v != cps1_old_pal[ofs]) {
            cps1_old_pal[ofs] = v;
            cps1_pal565[ofs ^ 0x0fu] = cps1_color_to_rgb565(v);
        }
    }

    if (has_stars) {
        /* Pages 4..5 (Stars1, Stars2): direct order */
        for (uint32_t ofs = 4u * 32u * 16u; ofs < 6u * 32u * 16u; ofs++) {
            uint16_t v = pal_ram[ofs];
            if (force || v != cps1_old_pal[ofs]) {
                cps1_old_pal[ofs] = v;
                cps1_pal565[ofs] = cps1_color_to_rgb565(v);
            }
        }
    }
}

void cps1_video_init(uint8_t *tile_cache_mem, uint32_t tile_cache_bytes)
{
    gfx_map        = (const uint32_t *)(cps1_xip_base + cps1_hdr->gfx_map_offset);
    gfx_penmask    = cps1_hdr->gfx_penmask_offset
                     ? (const uint16_t *)(cps1_xip_base + cps1_hdr->gfx_penmask_offset)
                     : NULL;
    gfx_pool       = cps1_xip_base + cps1_hdr->gfx_pool_offset;
    gfx_num_blocks = cps1_hdr->gfx_num_blocks;
    if (cps1_hdr->gfx_limit != 0u) {
        uint32_t lim_blks = (cps1_hdr->gfx_limit + 1u) >> 7;
        if (lim_blks < gfx_num_blocks) gfx_num_blocks = lim_blks;
    }
    hdr_flags      = cps1_hdr->flags;
    gfx_is_lz      = (hdr_flags & CPS1X_FLAG_TIER2_LZ) ? 1u : 0u;
    gfx_is_tier2   = (hdr_flags & (CPS1X_FLAG_TIER2_RLE | CPS1X_FLAG_TIER2_LZ)) ? 1u : 0u;
    has_stars      = (hdr_flags & CPS1X_FLAG_HAS_STARS) && cps1_hdr->stars_offset ? 1u : 0u;
    stars_rom      = has_stars ? (cps1_xip_base + cps1_hdr->stars_offset) : NULL;
    bank_s1        = cps1_hdr->bank_scroll1;
    bank_s2        = cps1_hdr->bank_scroll2;
    bank_s3        = cps1_hdr->bank_scroll3;

    /* Per-layer valid tile code ranges & OBJ masking (exact NJEMU vidhrdw.c logic) */
    s1_start = cps1_hdr->scroll1_start;
    s1_end   = cps1_hdr->scroll1_end;
    s2_start = cps1_hdr->scroll2_start;
    s2_end   = cps1_hdr->scroll2_end;
    s3_start = cps1_hdr->scroll3_start;
    s3_end   = cps1_hdr->scroll3_end;

    obj_min_blk     = has_stars ? (0x10000u >> 7) : 0u;
    /* Pang3 and synthetic test ROMs span all three layers from 0x0000: skip OBJ masking */
    obj_mask_scroll = !(s1_start == 0u && s2_start == 0u && s3_start == 0u);
    {
        uint32_t b1 = (uint32_t)bank_s1 << 15;
        obj_s1_lo = ((b1 + (uint32_t)s1_start) << 6) >> 7;
        obj_s1_hi = (((b1 + (uint32_t)s1_end) << 6) | 0x3ffu) >> 7;

        uint32_t b3 = (uint32_t)bank_s3 << 12;
        obj_s3_lo = ((b3 + (uint32_t)s3_start) << 9) >> 7;
        obj_s3_hi = (((b3 + (uint32_t)s3_end) << 9) | 0x1ffu) >> 7;
    }

    /* Configure 2-way set-associative Tier-2 tile cache (power-of-2 sets, 256 B per set) */
    tc_data     = NULL;
    tc_set_mask = 0;
    if (gfx_is_tier2 && tile_cache_mem && tile_cache_bytes >= 512u) {
        uint32_t sets = 1u;
        while ((sets << 1) <= TC_MAX_SETS && ((sets << 1) * 256u) <= tile_cache_bytes) {
            sets <<= 1;
        }
        tc_data     = tile_cache_mem;
        tc_set_mask = sets - 1u;
    }

    cps1_video_reset();
}

void cps1_video_reset(void)
{
    memset(cps1_pal565, 0, sizeof(cps1_pal565));
    cps1_pal_dirty_all = 1;
    memset(cps1_obj_latch, 0, sizeof(cps1_obj_latch));
    cps1_obj_count = 0;
    tc_hits = tc_misses = 0;

    if (tc_data) {
        uint32_t sets = tc_set_mask + 1u;
        for (uint32_t i = 0; i < sets; i++) {
            tc_meta[i].tag[0] = 0xffffffffu;
            tc_meta[i].tag[1] = 0xffffffffu;
            tc_meta[i].lru    = 0;
        }
    }

    /* Default CPS-A base registers (matching NJEMU reset) */
    cps_port(CPS1_OBJ_BASE)     = 0x9200;
    cps_port(CPS1_SCROLL1_BASE) = 0x9000;
    cps_port(CPS1_SCROLL2_BASE) = 0x9040;
    cps_port(CPS1_SCROLL3_BASE) = 0x9080;
    cps_port(CPS1_OTHER_BASE)   = 0x9100;
    cps_port(CPS1_PALETTE_BASE) = 0x90c0;
}

void cps1_video_objram_latch(void)
{
    uint16_t *base = cps1_gfx_base(CPS1_OBJ_BASE, CPS1_OBJ_MASK);
    int32_t cnt = 0;
    for (int32_t i = 0; i < CPS1_MAX_OBJ; i++, base += 4) {
        if ((base[3] & 0xff00u) == 0xff00u) break;
        cps1_obj_latch[cnt].sx   = (int16_t)base[0];
        cps1_obj_latch[cnt].sy   = (int16_t)base[1];
        cps1_obj_latch[cnt].code = base[2];
        cps1_obj_latch[cnt].attr = base[3];
        cnt++;
    }
    cps1_obj_count = cnt;
    cps1_build_palette();
}

/* ============================================================================
 * Hot ITCM Block Fetch (Tier-1 zero-overhead XIP + Tier-2 2-way Tile Cache)
 * ========================================================================== */

static VID_ITCM_FN __attribute__((noinline))
void cps1_decode_compressed_block(const uint8_t *src, uint8_t *dst)
{
    if (gfx_is_lz) {
        cps1_lz_decode_block128(src, dst);
    } else {
        cps1_rle_decode_block128(src, dst);
    }
}

static VID_ITCM_FN __attribute__((noinline))
const uint32_t *cps1_get_block(uint32_t block_idx, uint32_t *out_attr)
{
    if (__builtin_expect(block_idx >= gfx_num_blocks, 0)) {
        *out_attr = CPS1_BLK_BLANK;
        return NULL;
    }
    uint32_t entry = gfx_map[block_idx];
    uint32_t attr  = CPS1_MAP_ATTR(entry);
    *out_attr = attr;
    if (attr == CPS1_BLK_BLANK) return NULL;

    uint32_t off = CPS1_MAP_OFFSET(entry);
    if (__builtin_expect(!CPS1_MAP_IS_RLE(entry), 1)) {
        return (const uint32_t *)(gfx_pool + off);
    }

    /* Tier-2 compressed block: check 2-way set-associative AXI SRAM Tile Cache */
    if (__builtin_expect(tc_data != NULL, 1)) {
        uint32_t set = ((off >> 2) ^ (off >> 11)) & tc_set_mask;
        tc_set_t *m  = &tc_meta[set];
        if (m->tag[0] == off) {
            m->lru = 1;
            tc_hits++;
            return (const uint32_t *)(tc_data + (set << 8));
        }
        if (m->tag[1] == off) {
            m->lru = 0;
            tc_hits++;
            return (const uint32_t *)(tc_data + (set << 8) + 128u);
        }
        tc_misses++;
        uint32_t way = m->lru;
        m->tag[way] = off;
        m->lru      = (uint8_t)(way ^ 1u);
        uint8_t *dst = tc_data + (set << 8) + (way << 7);
        cps1_decode_compressed_block(gfx_pool + off, dst);
        return (const uint32_t *)dst;
    }

    cps1_decode_compressed_block(gfx_pool + off, tc_scratch);
    return (const uint32_t *)tc_scratch;
}

/* ============================================================================
 * Hot ITCM 8-Pixel 4bpp Word Blitters (DTCM destination, zero-XOR palette)
 * ========================================================================== */

static VID_ITCM_FN __attribute__((noinline))
void blit_8px_opaque(uint16_t *dst, uint32_t dw, const uint16_t *pal)
{
    uint32_t p0 = pal[dw & 0xfu];
    uint32_t p1 = pal[(dw >> 4) & 0xfu];
    uint32_t p2 = pal[(dw >> 8) & 0xfu];
    uint32_t p3 = pal[(dw >> 12) & 0xfu];
    uint32_t p4 = pal[(dw >> 16) & 0xfu];
    uint32_t p5 = pal[(dw >> 20) & 0xfu];
    uint32_t p6 = pal[(dw >> 24) & 0xfu];
    uint32_t p7 = pal[dw >> 28];

    if (__builtin_expect(((uintptr_t)dst & 3u) == 0u, 1)) {
        uint32_t *d32 = (uint32_t *)dst;
        d32[0] = p0 | (p1 << 16);
        d32[1] = p2 | (p3 << 16);
        d32[2] = p4 | (p5 << 16);
        d32[3] = p6 | (p7 << 16);
    } else {
        dst[0] = (uint16_t)p0;
        uint32_t *d32 = (uint32_t *)(dst + 1);
        d32[0] = p1 | (p2 << 16);
        d32[1] = p3 | (p4 << 16);
        d32[2] = p5 | (p6 << 16);
        dst[7] = (uint16_t)p7;
    }
}

static VID_ITCM_FN __attribute__((noinline))
void blit_8px_opaque_fx(uint16_t *dst, uint32_t dw, const uint16_t *pal)
{
    uint32_t p7 = pal[dw & 0xfu];
    uint32_t p6 = pal[(dw >> 4) & 0xfu];
    uint32_t p5 = pal[(dw >> 8) & 0xfu];
    uint32_t p4 = pal[(dw >> 12) & 0xfu];
    uint32_t p3 = pal[(dw >> 16) & 0xfu];
    uint32_t p2 = pal[(dw >> 20) & 0xfu];
    uint32_t p1 = pal[(dw >> 24) & 0xfu];
    uint32_t p0 = pal[dw >> 28];

    if (__builtin_expect(((uintptr_t)dst & 3u) == 0u, 1)) {
        uint32_t *d32 = (uint32_t *)dst;
        d32[0] = p0 | (p1 << 16);
        d32[1] = p2 | (p3 << 16);
        d32[2] = p4 | (p5 << 16);
        d32[3] = p6 | (p7 << 16);
    } else {
        dst[0] = (uint16_t)p0;
        uint32_t *d32 = (uint32_t *)(dst + 1);
        d32[0] = p1 | (p2 << 16);
        d32[1] = p3 | (p4 << 16);
        d32[2] = p5 | (p6 << 16);
        dst[7] = (uint16_t)p7;
    }
}

static VID_ITCM_FN __attribute__((noinline))
void blit_8px_trans(uint16_t *dst, uint32_t dw, const uint16_t *pal)
{
    if (!dw) return;
    uint32_t p;
    p = dw & 0xfu;         if (p) dst[0] = pal[p];
    p = (dw >> 4) & 0xfu;  if (p) dst[1] = pal[p];
    p = (dw >> 8) & 0xfu;  if (p) dst[2] = pal[p];
    p = (dw >> 12) & 0xfu; if (p) dst[3] = pal[p];
    p = (dw >> 16) & 0xfu; if (p) dst[4] = pal[p];
    p = (dw >> 20) & 0xfu; if (p) dst[5] = pal[p];
    p = (dw >> 24) & 0xfu; if (p) dst[6] = pal[p];
    p = dw >> 28;          if (p) dst[7] = pal[p];
}

static VID_ITCM_FN __attribute__((noinline))
void blit_8px_trans_fx(uint16_t *dst, uint32_t dw, const uint16_t *pal)
{
    if (!dw) return;
    uint32_t p;
    p = dw & 0xfu;         if (p) dst[7] = pal[p];
    p = (dw >> 4) & 0xfu;  if (p) dst[6] = pal[p];
    p = (dw >> 8) & 0xfu;  if (p) dst[5] = pal[p];
    p = (dw >> 12) & 0xfu; if (p) dst[4] = pal[p];
    p = (dw >> 16) & 0xfu; if (p) dst[3] = pal[p];
    p = (dw >> 20) & 0xfu; if (p) dst[2] = pal[p];
    p = (dw >> 24) & 0xfu; if (p) dst[1] = pal[p];
    p = dw >> 28;          if (p) dst[0] = pal[p];
}

static VID_ITCM_FN __attribute__((noinline))
void blit_8px_clip(uint16_t *row_base, int32_t x, uint32_t dw,
                   const uint16_t *pal, int flipx)
{
    if (!dw) return;
    if (!flipx) {
        for (int i = 0; i < 8; i++, dw >>= 4) {
            int32_t px = x + i;
            if ((uint32_t)px < CPS1_VIS_W) {
                uint32_t p = dw & 0xfu;
                if (p) row_base[px] = pal[p];
            }
        }
    } else {
        for (int i = 7; i >= 0; i--, dw >>= 4) {
            int32_t px = x + i;
            if ((uint32_t)px < CPS1_VIS_W) {
                uint32_t p = dw & 0xfu;
                if (p) row_base[px] = pal[p];
            }
        }
    }
}

static VID_ITCM_FN __attribute__((noinline))
void blit_8px_bghi(uint16_t *row_base, int32_t x, uint32_t dw,
                   const uint16_t *pal, uint16_t inv_mask, int flipx)
{
    if (!dw) return;
    if (!flipx) {
        for (int i = 0; i < 8; i++, dw >>= 4) {
            int32_t px = x + i;
            if ((uint32_t)px < CPS1_VIS_W) {
                uint32_t p = dw & 0xfu;
                if (inv_mask & (1u << p)) row_base[px] = pal[p];
            }
        }
    } else {
        for (int i = 7; i >= 0; i--, dw >>= 4) {
            int32_t px = x + i;
            if ((uint32_t)px < CPS1_VIS_W) {
                uint32_t p = dw & 0xfu;
                if (inv_mask & (1u << p)) row_base[px] = pal[p];
            }
        }
    }
}

/* ============================================================================
 * Per-Strip Layer Renderers (all draw into 0-wait DTCM cps1_strip[0..15][0..383])
 * ========================================================================== */

static VID_ITCM_FN __attribute__((noinline))
void strip_render_stars(int32_t strip_y0, uint16_t layer_ctrl, uint32_t frame_num)
{
    if (!stars_rom) return;
    uint32_t fofs = (frame_num >> 4) & 0x0fu;
    uint16_t em3  = cps1_hdr->layer_enable_mask[3];
    uint16_t em4  = cps1_hdr->layer_enable_mask[4];

    for (int s = 0; s < 2; s++) {
        /* s=0: Stars2 (mask[3], rom+4, pal 0xa00), s=1: Stars1 (mask[4], rom+0, pal 0x800) */
        if (!(layer_ctrl & (s == 0 ? em3 : em4))) continue;
        uint16_t sx0 = cps_port(s == 0 ? CPS1_STARS2_SCROLLX : CPS1_STARS1_SCROLLX);
        uint16_t sy0 = cps_port(s == 0 ? CPS1_STARS2_SCROLLY : CPS1_STARS1_SCROLLY);
        const uint8_t  *col = stars_rom + (s == 0 ? 4 : 0);
        const uint16_t *pal = &cps1_pal565[(s == 0 ? 0xa00u : 0x800u) + fofs];

        /* Each of 16 vertical columns has 256 rows -> check ONLY the 16 rows matching this strip! */
        for (uint32_t c = 0; c < 16u; c++) {
            uint32_t base_x = (c << 5) - sx0;
            for (int32_t dy = 0; dy < STRIP_H; dy++) {
                uint32_t y_scr = (uint32_t)(strip_y0 + dy);
                uint32_t r = (y_scr + sy0) & 0xffu;
                uint8_t  v = col[((c << 8) | r) << 3];
                if (v != 0x0fu) {
                    int32_t x = (int32_t)((base_x + (v & 0x1fu)) & 0x1ffu) - CPS1_VISIBLE_X0;
                    if ((uint32_t)x < CPS1_VIS_W) {
                        cps1_strip[dy * CPS1_VIS_W + x] = pal[(v & 0xe0u) >> 1];
                    }
                }
            }
        }
    }
}

static VID_ITCM_FN __attribute__((noinline))
void strip_render_scroll1(int32_t strip_y0, const uint16_t *s1_ram,
                          int16_t scrollx, int16_t scrolly, int bghi_only)
{
    int32_t logical_col = scrollx >> 3;
    int32_t logical_row = scrolly >> 3;
    int32_t scroll_col  = scrollx & 7;
    int32_t scroll_row  = scrolly & 7;

    int32_t min_x = (CPS1_VISIBLE_X0 + scroll_col) >> 3;
    int32_t max_x = (CPS1_VISIBLE_X0 + CPS1_VIS_W - 1 + scroll_col) >> 3;
    int32_t min_y = (strip_y0 + scroll_row) >> 3;
    int32_t max_y = (strip_y0 + STRIP_H - 1 + scroll_row) >> 3;

    uint32_t bank_base = (uint32_t)bank_s1 << 15;
    int32_t sy = (min_y << 3) - scroll_row;

    for (int32_t y = min_y; y <= max_y; y++, sy += 8) {
        int32_t r_start = strip_y0 - sy;          if (r_start < 0) r_start = 0;
        int32_t r_end   = (strip_y0 + STRIP_H) - sy; if (r_end > 8) r_end = 8;
        int32_t sx = (min_x << 3) - scroll_col - CPS1_VISIBLE_X0;

        for (int32_t x = min_x; x <= max_x; x++, sx += 8) {
            uint32_t row_m = (uint32_t)(logical_row + y);
            uint32_t col_m = (uint32_t)(logical_col + x);
            uint32_t offs  = ((row_m & 0x1fu) + ((col_m & 0x3fu) << 5) + ((row_m & 0x20u) << 6)) << 1;
            uint32_t gfxset = (offs >> 6) & 1u;
            uint32_t code   = s1_ram[offs];
            if (code == 0x20u || code < (uint32_t)s1_start || code > (uint32_t)s1_end) continue;
            uint32_t blk    = (bank_base + code) >> 1;

            uint16_t attr   = s1_ram[offs + 1];
            uint16_t inv_m  = 0;
            if (bghi_only) {
                uint32_t grp = (attr >> 7) & 3u;
                if (!prio_orig[grp]) continue;
                if (gfx_penmask && blk < gfx_num_blocks && !(gfx_penmask[blk] & prio_orig[grp])) continue;
                inv_m = prio_inv[grp];
            }

            uint32_t battr;
            const uint32_t *w = cps1_get_block(blk, &battr);
            if (!w) continue;
            w += (code & 1u) * 16u;

            const uint16_t *pal = &cps1_pal565[0x200u + ((attr & 0x1fu) << 4)];
            int flipx = (attr & 0x20u) != 0;
            int flipy = (attr & 0x40u) != 0;

            for (int32_t r = r_start; r < r_end; r++) {
                uint32_t sr = flipy ? (uint32_t)(7 - r) : (uint32_t)r;
                uint32_t dw = w[(sr << 1) + gfxset];
                uint16_t *row_ptr = &cps1_strip[(sy + r - strip_y0) * CPS1_VIS_W];
                if (bghi_only) {
                    blit_8px_bghi(row_ptr, sx, dw, pal, inv_m, flipx);
                } else if ((uint32_t)sx <= (CPS1_VIS_W - 8u)) {
                    if (battr == CPS1_BLK_OPAQUE) {
                        if (!flipx) blit_8px_opaque(row_ptr + sx, dw, pal);
                        else        blit_8px_opaque_fx(row_ptr + sx, dw, pal);
                    } else {
                        if (!flipx) blit_8px_trans(row_ptr + sx, dw, pal);
                        else        blit_8px_trans_fx(row_ptr + sx, dw, pal);
                    }
                } else {
                    blit_8px_clip(row_ptr, sx, dw, pal, flipx);
                }
            }
        }
    }
}

static VID_ITCM_FN __attribute__((noinline))
void strip_render_scroll2(int32_t strip_y0, const uint16_t *s2_ram,
                          const uint16_t *other_ram, int distort,
                          int16_t base_sx, int16_t scrolly, int bghi_only)
{
    uint32_t bank_base = (uint32_t)bank_s2 << 14;
    uint16_t otheroffs = cps_port(CPS1_ROWSCROLL_OFFS);
    int32_t  logical_row = scrolly >> 4;
    int32_t  scroll_row  = scrolly & 15;

    /* Detect if all 16 scanlines in this strip share the same scroll2x (99% fast path!) */
    int16_t line_sx[STRIP_H];
    int uniform = 1;
    if (distort) {
        line_sx[0] = (int16_t)(base_sx + other_ram[(strip_y0 + otheroffs) & 0x3ffu]);
        for (int32_t dy = 1; dy < STRIP_H; dy++) {
            line_sx[dy] = (int16_t)(base_sx + other_ram[(strip_y0 + dy + otheroffs) & 0x3ffu]);
            if (line_sx[dy] != line_sx[0]) uniform = 0;
        }
    } else {
        line_sx[0] = base_sx;
    }

    int32_t dy = 0;
    while (dy < STRIP_H) {
        int16_t cur_sx = line_sx[dy];
        int32_t dy_end = dy + 1;
        if (uniform) {
            dy_end = STRIP_H;
        } else {
            while (dy_end < STRIP_H && line_sx[dy_end] == cur_sx) dy_end++;
        }

        int32_t y_top = strip_y0 + dy;
        int32_t y_bot = strip_y0 + dy_end - 1;

        int32_t logical_col = cur_sx >> 4;
        int32_t scroll_col  = cur_sx & 15;
        int32_t min_x = (CPS1_VISIBLE_X0 + scroll_col) >> 4;
        int32_t max_x = (CPS1_VISIBLE_X0 + CPS1_VIS_W - 1 + scroll_col) >> 4;
        int32_t min_y = (y_top + scroll_row) >> 4;
        int32_t max_y = (y_bot + scroll_row) >> 4;
        int32_t sy    = (min_y << 4) - scroll_row;

        for (int32_t y = min_y; y <= max_y; y++, sy += 16) {
            int32_t r_start = y_top - sy;         if (r_start < 0) r_start = 0;
            int32_t r_end   = (y_bot + 1) - sy;   if (r_end > 16)  r_end = 16;
            int32_t sx = (min_x << 4) - scroll_col - CPS1_VISIBLE_X0;

            for (int32_t x = min_x; x <= max_x; x++, sx += 16) {
                uint32_t row_m = (uint32_t)(logical_row + y);
                uint32_t col_m = (uint32_t)(logical_col + x);
                uint32_t offs  = ((row_m & 0x0fu) + ((col_m & 0x3fu) << 4) + ((row_m & 0x30u) << 6)) << 1;
                uint32_t code  = s2_ram[offs];
                if (code < (uint32_t)s2_start || code > (uint32_t)s2_end) {
                    if (!((hdr_flags & CPS1X_FLAG_KLUDGE_MERCS) && code >= 0x5400u && code <= 0x5bffu)) {
                        continue;
                    }
                }
                uint32_t blk   = bank_base + code;

                uint16_t attr  = s2_ram[offs + 1];
                uint16_t inv_m = 0;
                if (bghi_only) {
                    uint32_t grp = (attr >> 7) & 3u;
                    if (!prio_orig[grp]) continue;
                    if (gfx_penmask && blk < gfx_num_blocks && !(gfx_penmask[blk] & prio_orig[grp])) continue;
                    inv_m = prio_inv[grp];
                }

                uint32_t battr;
                const uint32_t *w = cps1_get_block(blk, &battr);
                if (!w) continue;

                const uint16_t *pal = &cps1_pal565[0x400u + ((attr & 0x1fu) << 4)];
                int flipx = (attr & 0x20u) != 0;
                int flipy = (attr & 0x40u) != 0;
                int fast  = (!bghi_only && (uint32_t)sx <= (CPS1_VIS_W - 16u));

                for (int32_t r = r_start; r < r_end; r++) {
                    uint32_t sr = flipy ? (uint32_t)(15 - r) : (uint32_t)r;
                    uint32_t w0 = w[(sr << 1) + 0u];
                    uint32_t w1 = w[(sr << 1) + 1u];
                    uint16_t *row_ptr = &cps1_strip[(sy + r - strip_y0) * CPS1_VIS_W];
                    if (fast) {
                        if (battr == CPS1_BLK_OPAQUE) {
                            if (!flipx) {
                                blit_8px_opaque(row_ptr + sx,     w0, pal);
                                blit_8px_opaque(row_ptr + sx + 8, w1, pal);
                            } else {
                                blit_8px_opaque_fx(row_ptr + sx,     w1, pal);
                                blit_8px_opaque_fx(row_ptr + sx + 8, w0, pal);
                            }
                        } else {
                            if (!flipx) {
                                blit_8px_trans(row_ptr + sx,     w0, pal);
                                blit_8px_trans(row_ptr + sx + 8, w1, pal);
                            } else {
                                blit_8px_trans_fx(row_ptr + sx,     w1, pal);
                                blit_8px_trans_fx(row_ptr + sx + 8, w0, pal);
                            }
                        }
                    } else if (bghi_only) {
                        if (!flipx) {
                            blit_8px_bghi(row_ptr, sx,     w0, pal, inv_m, 0);
                            blit_8px_bghi(row_ptr, sx + 8, w1, pal, inv_m, 0);
                        } else {
                            blit_8px_bghi(row_ptr, sx,     w1, pal, inv_m, 1);
                            blit_8px_bghi(row_ptr, sx + 8, w0, pal, inv_m, 1);
                        }
                    } else {
                        if (!flipx) {
                            blit_8px_clip(row_ptr, sx,     w0, pal, 0);
                            blit_8px_clip(row_ptr, sx + 8, w1, pal, 0);
                        } else {
                            blit_8px_clip(row_ptr, sx,     w1, pal, 1);
                            blit_8px_clip(row_ptr, sx + 8, w0, pal, 1);
                        }
                    }
                }
            }
        }
        dy = dy_end;
    }
}

static VID_ITCM_FN __attribute__((noinline))
void strip_render_scroll3(int32_t strip_y0, const uint16_t *s3_ram,
                          int16_t scrollx, int16_t scrolly, int bghi_only)
{
    int32_t logical_col = scrollx >> 5;
    int32_t logical_row = scrolly >> 5;
    int32_t scroll_col  = scrollx & 31;
    int32_t scroll_row  = scrolly & 31;

    int32_t min_x = (CPS1_VISIBLE_X0 + scroll_col) >> 5;
    int32_t max_x = (CPS1_VISIBLE_X0 + CPS1_VIS_W - 1 + scroll_col) >> 5;
    int32_t min_y = (strip_y0 + scroll_row) >> 5;
    int32_t max_y = (strip_y0 + STRIP_H - 1 + scroll_row) >> 5;

    uint32_t bank_base = (uint32_t)bank_s3 << 12;
    int kludge_3w = (hdr_flags & CPS1X_FLAG_KLUDGE_3WOND) != 0;
    int32_t sy = (min_y << 5) - scroll_row;

    for (int32_t y = min_y; y <= max_y; y++, sy += 32) {
        int32_t r_start = strip_y0 - sy;          if (r_start < 0) r_start = 0;
        int32_t r_end   = (strip_y0 + STRIP_H) - sy; if (r_end > 32) r_end = 32;
        int32_t sx = (min_x << 5) - scroll_col - CPS1_VISIBLE_X0;

        for (int32_t x = min_x; x <= max_x; x++, sx += 32) {
            uint32_t row_m = (uint32_t)(logical_row + y);
            uint32_t col_m = (uint32_t)(logical_col + x);
            uint32_t offs  = ((row_m & 0x07u) + ((col_m & 0x3fu) << 3) + ((row_m & 0x38u) << 6)) << 1;
            uint32_t code  = s3_ram[offs];
            if (kludge_3w && code < 0x0e00u) code += 0x1000u;
            if (code < (uint32_t)s3_start || code > (uint32_t)s3_end) {
                if (!((hdr_flags & CPS1X_FLAG_KLUDGE_MERCS) && code >= 0x1700u && code <= 0x17ffu)) {
                    continue;
                }
            }

            uint16_t attr  = s3_ram[offs + 1];
            uint16_t inv_m = 0;
            uint32_t grp   = (attr >> 7) & 3u;
            if (bghi_only) {
                if (!prio_orig[grp]) continue;
                inv_m = prio_inv[grp];
            }

            uint32_t base_blk   = (bank_base + code) << 2;
            const uint16_t *pal = &cps1_pal565[0x600u + ((attr & 0x1fu) << 4)];
            int flipx = (attr & 0x20u) != 0;
            int flipy = (attr & 0x40u) != 0;
            int fast  = (!bghi_only && (uint32_t)sx <= (CPS1_VIS_W - 32u));

            uint32_t cached_sb = 0xffffffffu;
            const uint32_t *w  = NULL;
            uint32_t battr     = CPS1_BLK_BLANK;

            for (int32_t r = r_start; r < r_end; r++) {
                uint32_t sr = flipy ? (uint32_t)(31 - r) : (uint32_t)r;
                uint32_t sb = base_blk + (sr >> 3);
                if (sb != cached_sb) {
                    cached_sb = sb;
                    if (bghi_only && gfx_penmask && sb < gfx_num_blocks && !(gfx_penmask[sb] & prio_orig[grp])) {
                        w = NULL;
                    } else {
                        w = cps1_get_block(sb, &battr);
                    }
                }
                if (!w) continue;

                const uint32_t *rw = w + ((sr & 7u) << 2);
                uint16_t *row_ptr  = &cps1_strip[(sy + r - strip_y0) * CPS1_VIS_W];
                if (fast) {
                    if (battr == CPS1_BLK_OPAQUE) {
                        if (!flipx) {
                            blit_8px_opaque(row_ptr + sx,      rw[0], pal);
                            blit_8px_opaque(row_ptr + sx + 8,  rw[1], pal);
                            blit_8px_opaque(row_ptr + sx + 16, rw[2], pal);
                            blit_8px_opaque(row_ptr + sx + 24, rw[3], pal);
                        } else {
                            blit_8px_opaque_fx(row_ptr + sx,      rw[3], pal);
                            blit_8px_opaque_fx(row_ptr + sx + 8,  rw[2], pal);
                            blit_8px_opaque_fx(row_ptr + sx + 16, rw[1], pal);
                            blit_8px_opaque_fx(row_ptr + sx + 24, rw[0], pal);
                        }
                    } else {
                        if (!flipx) {
                            blit_8px_trans(row_ptr + sx,      rw[0], pal);
                            blit_8px_trans(row_ptr + sx + 8,  rw[1], pal);
                            blit_8px_trans(row_ptr + sx + 16, rw[2], pal);
                            blit_8px_trans(row_ptr + sx + 24, rw[3], pal);
                        } else {
                            blit_8px_trans_fx(row_ptr + sx,      rw[3], pal);
                            blit_8px_trans_fx(row_ptr + sx + 8,  rw[2], pal);
                            blit_8px_trans_fx(row_ptr + sx + 16, rw[1], pal);
                            blit_8px_trans_fx(row_ptr + sx + 24, rw[0], pal);
                        }
                    }
                } else if (bghi_only) {
                    if (!flipx) {
                        blit_8px_bghi(row_ptr, sx,      rw[0], pal, inv_m, 0);
                        blit_8px_bghi(row_ptr, sx + 8,  rw[1], pal, inv_m, 0);
                        blit_8px_bghi(row_ptr, sx + 16, rw[2], pal, inv_m, 0);
                        blit_8px_bghi(row_ptr, sx + 24, rw[3], pal, inv_m, 0);
                    } else {
                        blit_8px_bghi(row_ptr, sx,      rw[3], pal, inv_m, 1);
                        blit_8px_bghi(row_ptr, sx + 8,  rw[2], pal, inv_m, 1);
                        blit_8px_bghi(row_ptr, sx + 16, rw[1], pal, inv_m, 1);
                        blit_8px_bghi(row_ptr, sx + 24, rw[0], pal, inv_m, 1);
                    }
                } else {
                    if (!flipx) {
                        blit_8px_clip(row_ptr, sx,      rw[0], pal, 0);
                        blit_8px_clip(row_ptr, sx + 8,  rw[1], pal, 0);
                        blit_8px_clip(row_ptr, sx + 16, rw[2], pal, 0);
                        blit_8px_clip(row_ptr, sx + 24, rw[3], pal, 0);
                    } else {
                        blit_8px_clip(row_ptr, sx,      rw[3], pal, 1);
                        blit_8px_clip(row_ptr, sx + 8,  rw[2], pal, 1);
                        blit_8px_clip(row_ptr, sx + 16, rw[1], pal, 1);
                        blit_8px_clip(row_ptr, sx + 24, rw[0], pal, 1);
                    }
                }
            }
        }
    }
}

static inline int obj_code_is_blank(uint32_t code)
{
    if (code < obj_min_blk || code >= gfx_num_blocks) return 1;
    if (obj_mask_scroll) {
        if (code >= obj_s1_lo && code <= obj_s1_hi) return 1;
        if (code >= obj_s3_lo && code <= obj_s3_hi) return 1;
        if ((hdr_flags & CPS1X_FLAG_KLUDGE_MERCS) && code >= 0x5c00u && code <= 0x5fffu) return 1;
    }
    return CPS1_MAP_ATTR(gfx_map[code]) == CPS1_BLK_BLANK;
}

static void prepare_flat_objects(void)
{
    flat_obj_count = 0;
    /* Draw back-to-front (from last latched object down to index 0, matching NJEMU) */
    for (int32_t i = cps1_obj_count - 1; i >= 0; i--) {
        int32_t  sx   = cps1_obj_latch[i].sx;
        int32_t  sy   = cps1_obj_latch[i].sy;
        uint32_t code = cps1_obj_latch[i].code;
        uint16_t attr = cps1_obj_latch[i].attr;

        if (hdr_flags & CPS1X_FLAG_KLUDGE_FORGOT)      code += 0x4000u;
        else if (hdr_flags & CPS1X_FLAG_KLUDGE_GHOULS) { if (code >= 0x1000u) code += 0x4000u; }
        else if (hdr_flags & CPS1X_FLAG_KLUDGE_3WOND)  { if (code >= 0x2a00u) code += 0x4000u; }

        if (code >= gfx_num_blocks) continue;

        if (!(attr & 0xff00u)) {
            if (obj_code_is_blank(code)) continue;
            int32_t fx = sx & 0x1ff; if (fx >= 448) fx -= 512;
            int32_t fy = sy & 0x1ff; if (fy >= 240) fy -= 512;
            if (fx + 16 <= CPS1_VISIBLE_X0 || fx >= CPS1_VISIBLE_X0 + CPS1_VIS_W) continue;
            if (fy + 16 <= CPS1_VISIBLE_Y0 || fy >= CPS1_VISIBLE_Y0 + CPS1_VIS_H) continue;
            if (flat_obj_count < MAX_FLAT_OBJS) {
                flat_objs[flat_obj_count++] = (cps1_flat_obj_t){
                    (int16_t)(fx - CPS1_VISIBLE_X0), (int16_t)fy, code, attr, 0
                };
            }
            continue;
        }

        int32_t nx = (attr >> 8) & 0x0f;
        int32_t ny = (attr >> 12) & 0x0f;
        for (int32_t ty = 0; ty <= ny; ty++) {
            for (int32_t tx = 0; tx <= nx; tx++) {
                uint32_t ncode = (code & ~0xfu) + ((code + (uint32_t)tx) & 0xfu) + ((uint32_t)ty << 4);
                if (obj_code_is_blank(ncode)) continue;
                int32_t nsx = (attr & 0x20u) ? (sx + ((nx - tx) << 4)) : (sx + (tx << 4));
                int32_t nsy = (attr & 0x40u) ? (sy + ((ny - ty) << 4)) : (sy + (ty << 4));
                int32_t fx = nsx & 0x1ff; if (fx >= 448) fx -= 512;
                int32_t fy = nsy & 0x1ff; if (fy >= 240) fy -= 512;
                if (fx + 16 <= CPS1_VISIBLE_X0 || fx >= CPS1_VISIBLE_X0 + CPS1_VIS_W) continue;
                if (fy + 16 <= CPS1_VISIBLE_Y0 || fy >= CPS1_VISIBLE_Y0 + CPS1_VIS_H) continue;
                if (flat_obj_count < MAX_FLAT_OBJS) {
                    flat_objs[flat_obj_count++] = (cps1_flat_obj_t){
                        (int16_t)(fx - CPS1_VISIBLE_X0), (int16_t)fy, ncode, attr, 0
                    };
                }
            }
        }
    }
}

static VID_ITCM_FN __attribute__((noinline))
void strip_render_objects(int32_t strip_y0)
{
    int32_t strip_y1 = strip_y0 + STRIP_H;
    for (int32_t i = 0; i < flat_obj_count; i++) {
        int32_t sy = flat_objs[i].sy;
        if (sy + 16 <= strip_y0 || sy >= strip_y1) continue;

        uint32_t battr;
        const uint32_t *w = cps1_get_block(flat_objs[i].code, &battr);
        if (!w) continue;

        int32_t  sx    = flat_objs[i].sx;
        uint16_t attr  = flat_objs[i].attr;
        const uint16_t *pal = &cps1_pal565[(attr & 0x1fu) << 4];
        int flipx = (attr & 0x20u) != 0;
        int flipy = (attr & 0x40u) != 0;
        int fast  = ((uint32_t)sx <= (CPS1_VIS_W - 16u));

        int32_t r_start = strip_y0 - sy; if (r_start < 0) r_start = 0;
        int32_t r_end   = strip_y1 - sy; if (r_end > 16)  r_end = 16;

        for (int32_t r = r_start; r < r_end; r++) {
            uint32_t sr = flipy ? (uint32_t)(15 - r) : (uint32_t)r;
            uint32_t w0 = w[(sr << 1) + 0u];
            uint32_t w1 = w[(sr << 1) + 1u];
            uint16_t *row_ptr = &cps1_strip[(sy + r - strip_y0) * CPS1_VIS_W];
            if (fast) {
                if (battr == CPS1_BLK_OPAQUE) {
                    if (!flipx) {
                        blit_8px_opaque(row_ptr + sx,     w0, pal);
                        blit_8px_opaque(row_ptr + sx + 8, w1, pal);
                    } else {
                        blit_8px_opaque_fx(row_ptr + sx,     w1, pal);
                        blit_8px_opaque_fx(row_ptr + sx + 8, w0, pal);
                    }
                } else {
                    if (!flipx) {
                        blit_8px_trans(row_ptr + sx,     w0, pal);
                        blit_8px_trans(row_ptr + sx + 8, w1, pal);
                    } else {
                        blit_8px_trans_fx(row_ptr + sx,     w1, pal);
                        blit_8px_trans_fx(row_ptr + sx + 8, w0, pal);
                    }
                }
            } else {
                if (!flipx) {
                    blit_8px_clip(row_ptr, sx,     w0, pal, 0);
                    blit_8px_clip(row_ptr, sx + 8, w1, pal, 0);
                } else {
                    blit_8px_clip(row_ptr, sx,     w1, pal, 1);
                    blit_8px_clip(row_ptr, sx + 8, w0, pal, 1);
                }
            }
        }
    }
}

/* ============================================================================
 * Hot ITCM DTCM Strip -> 320x240 LCD Framebuffer Flush (32-bit packed writes)
 * ========================================================================== */

static inline uint16_t rgb565_avg(uint16_t a, uint16_t b)
{
    return (uint16_t)((a & b) + (((a ^ b) & 0xf7deu) >> 1));
}

static VID_ITCM_FN __attribute__((noinline))
void flush_strip_6_5(uint16_t *lcd_fb, int32_t out_y0)
{
    /* 384 -> 320 (exact 6:5 blended) centered vertically at rows 8..231 on 320x240 LCD */
    for (int32_t dy = 0; dy < STRIP_H; dy++) {
        const uint16_t *src = &cps1_strip[dy * CPS1_VIS_W];
        uint32_t *dst32 = (uint32_t *)&lcd_fb[(out_y0 + dy) * 320];
        for (int32_t gx = 0; gx < 32; gx++) {
            /* 12 src pixels -> 10 dst pixels = 5 uint32_t writes per iteration */
            uint16_t a0 = src[0], a1 = src[1], a2 = src[2], a3 = src[3], a4 = src[4], a5 = src[5];
            uint16_t b0 = src[6], b1 = src[7], b2 = src[8], b3 = src[9], b4 = src[10], b5 = src[11];
            src += 12;
            uint16_t o0 = a0;
            uint16_t o1 = rgb565_avg(a1, a2);
            uint16_t o2 = rgb565_avg(a2, a3);
            uint16_t o3 = rgb565_avg(a3, a4);
            uint16_t o4 = a5;
            uint16_t o5 = b0;
            uint16_t o6 = rgb565_avg(b1, b2);
            uint16_t o7 = rgb565_avg(b2, b3);
            uint16_t o8 = rgb565_avg(b3, b4);
            uint16_t o9 = b5;
            dst32[0] = (uint32_t)o0 | ((uint32_t)o1 << 16);
            dst32[1] = (uint32_t)o2 | ((uint32_t)o3 << 16);
            dst32[2] = (uint32_t)o4 | ((uint32_t)o5 << 16);
            dst32[3] = (uint32_t)o6 | ((uint32_t)o7 << 16);
            dst32[4] = (uint32_t)o8 | ((uint32_t)o9 << 16);
            dst32 += 5;
        }
    }
}

static VID_ITCM_FN __attribute__((noinline))
void flush_strip_crop_1_1(uint16_t *lcd_fb, int32_t out_y0)
{
    for (int32_t dy = 0; dy < STRIP_H; dy++) {
        const uint32_t *src32 = (const uint32_t *)&cps1_strip[dy * CPS1_VIS_W + 32];
        uint32_t *dst32 = (uint32_t *)&lcd_fb[(out_y0 + dy) * 320];
        for (int32_t x = 0; x < 160; x++) {
            dst32[x] = src32[x];
        }
    }
}

static VID_ITCM_FN __attribute__((noinline))
void flush_strip_yoko(uint16_t *lcd_fb, int32_t vis_y0)
{
    /*
     * Vertical CPS1 games (ROT270): logical (x=0..383, y=0..223) rotated 90 deg CCW
     * into horizontal 320x240 LCD -> 224 wide (lcd_x = 48 + y) x 240 tall (384 -> 240 = 8:5).
     */
    for (int32_t dy = 0; dy < STRIP_H; dy++) {
        const uint16_t *src = &cps1_strip[dy * CPS1_VIS_W];
        int32_t lcd_x = 48 + vis_y0 + dy;
        for (int32_t ly = 0; ly < 240; ly++) {
            /* Map ly [0..239] -> sx [383..0] via 8:5 ratio */
            int32_t sx = 383 - ((ly * 8) / 5);
            lcd_fb[ly * 320 + lcd_x] = src[sx];
        }
    }
}

/* ============================================================================
 * Top-Level Frame Render Entry
 * ========================================================================== */

void cps1_video_render_frame(uint16_t *lcd_fb, cps1_display_mode_t disp_mode, uint32_t frame_num)
{
    if (!lcd_fb) return;

    uint16_t video_ctrl = cps_port(CPS1_VIDEO_CONTROL);
    uint16_t layer_ctrl = cps_port(cps1_hdr->layer_control);

    const uint16_t *s1_ram    = cps1_gfx_base(CPS1_SCROLL1_BASE, CPS1_SCROLL_MASK);
    const uint16_t *s2_ram    = cps1_gfx_base(CPS1_SCROLL2_BASE, CPS1_SCROLL_MASK);
    const uint16_t *s3_ram    = cps1_gfx_base(CPS1_SCROLL3_BASE, CPS1_SCROLL_MASK);
    const uint16_t *other_ram = cps1_gfx_base(CPS1_OTHER_BASE,   CPS1_OTHER_MASK);

    int16_t s1x = (int16_t)cps_port(CPS1_SCROLL1_SCROLLX);
    int16_t s1y = (int16_t)cps_port(CPS1_SCROLL1_SCROLLY);
    int16_t s2x = (int16_t)cps_port(CPS1_SCROLL2_SCROLLX);
    int16_t s2y = (int16_t)cps_port(CPS1_SCROLL2_SCROLLY);
    int16_t s3x = (int16_t)cps_port(CPS1_SCROLL3_SCROLLX);
    int16_t s3y = (int16_t)cps_port(CPS1_SCROLL3_SCROLLY);

    /* Layer priority order (exact NJEMU/CPS-B logic) */
    uint8_t enabled[4];
    enabled[0] = 1;
    enabled[1] = (layer_ctrl & cps1_hdr->layer_enable_mask[0]) ? 1u : 0u;
    enabled[2] = (layer_ctrl & cps1_hdr->layer_enable_mask[1]) ? 1u : 0u;
    enabled[3] = (layer_ctrl & cps1_hdr->layer_enable_mask[2]) ? 1u : 0u;

    int l[4];
    l[0] = (layer_ctrl >> 6)  & 3;
    l[1] = (layer_ctrl >> 8)  & 3;
    l[2] = (layer_ctrl >> 10) & 3;
    l[3] = (layer_ctrl >> 12) & 3;

    for (int i = 0; i < 4; i++) {
        if (!enabled[l[i]]) l[i] = -1;
    }
    for (int i = 0; i < 4; i++) {
        for (int j = i + 1; j < 4; j++) {
            if (l[i] == l[j]) l[i] = -1;
        }
    }

    /* Update BgHi priority masks */
    uint16_t any_prio = 0;
    for (int i = 0; i < 4; i++) {
        uint16_t pm = cps_port(cps1_hdr->priority[i]) & 0x7fffu;
        prio_orig[i] = pm;
        uint16_t inv = 0;
        if (pm) {
            for (int p = 0; p < 15; p++) {
                if (pm & (1u << p)) inv |= (uint16_t)(1u << (p ^ 15));
            }
        }
        prio_inv[i] = inv;
        any_prio |= pm;
    }

    int high_layer = 0;
    if (any_prio) {
        if (l[3] == 0 && l[2] > 0)      high_layer = l[2];
        else if (l[2] == 0 && l[1] > 0) high_layer = l[1];
        else if (l[1] == 0 && l[0] > 0) high_layer = l[0];
        if (high_layer > 0 && !enabled[high_layer]) high_layer = 0;
    }

    prepare_flat_objects();

    int distort = (video_ctrl & 1u) != 0;

    /* Clear 8-pixel top/bottom bars on horizontal/TATE modes, or sidebars on YOKO */
    if (disp_mode == CPS1_DISP_YOKO_FIT) {
        for (int y = 0; y < 240; y++) {
            uint32_t *row = (uint32_t *)&lcd_fb[y * 320];
            for (int x = 0; x < 24; x++) { row[x] = 0; row[136 + x] = 0; }
        }
    } else {
        memset(lcd_fb, 0, 8u * 320u * sizeof(uint16_t));
        memset(lcd_fb + 232u * 320u, 0, 8u * 320u * sizeof(uint16_t));
    }

    /* Render 14 strips of 16 scanlines (224 scanlines total) in 0-wait DTCM! */
    for (int32_t strip = 0; strip < 14; strip++) {
        int32_t vis_y0   = strip * STRIP_H;
        int32_t strip_y0 = CPS1_VISIBLE_Y0 + vis_y0;

        /* Clear DTCM strip to black using 32-bit stores */
        memset(cps1_strip, 0, sizeof(cps1_strip));

        if (has_stars) {
            strip_render_stars(strip_y0, layer_ctrl, frame_num);
        }

        for (int pass = 0; pass < 4; pass++) {
            switch (l[pass]) {
            case 0:
                strip_render_objects(strip_y0);
                if (high_layer == 1)      strip_render_scroll1(strip_y0, s1_ram, s1x, s1y, 1);
                else if (high_layer == 2) strip_render_scroll2(strip_y0, s2_ram, other_ram, distort, s2x, s2y, 1);
                else if (high_layer == 3) strip_render_scroll3(strip_y0, s3_ram, s3x, s3y, 1);
                break;
            case 1:
                strip_render_scroll1(strip_y0, s1_ram, s1x, s1y, 0);
                break;
            case 2:
                strip_render_scroll2(strip_y0, s2_ram, other_ram, distort, s2x, s2y, 0);
                break;
            case 3:
                strip_render_scroll3(strip_y0, s3_ram, s3x, s3y, 0);
                break;
            default:
                break;
            }
        }

        if (disp_mode == CPS1_DISP_CROP_1_1) {
            flush_strip_crop_1_1(lcd_fb, 8 + vis_y0);
        } else if (disp_mode == CPS1_DISP_YOKO_FIT) {
            flush_strip_yoko(lcd_fb, vis_y0);
        } else {
            /* Both CPS1_DISP_FIT_6_5 and CPS1_DISP_TATE_90 map 384x224 -> 320x224! */
            flush_strip_6_5(lcd_fb, 8 + vis_y0);
        }
    }
}

void cps1_video_get_cache_stats(uint32_t *hits, uint32_t *misses)
{
    if (hits)   *hits   = tc_hits;
    if (misses) *misses = tc_misses;
}

int cps1_video_save_state(const cps1_stream_io_t *io)
{
    if (!io->write(io->ctx, &cps1_obj_count, sizeof(cps1_obj_count))) return 0;
    if (!io->write(io->ctx, cps1_obj_latch, sizeof(cps1_obj_latch)))  return 0;
    return 1;
}

int cps1_video_load_state(const cps1_stream_io_t *io)
{
    if (!io->read(io->ctx, &cps1_obj_count, sizeof(cps1_obj_count))) return 0;
    if (!io->read(io->ctx, cps1_obj_latch, sizeof(cps1_obj_latch)))  return 0;
    if (cps1_obj_count < 0 || cps1_obj_count > CPS1_MAX_OBJ) cps1_obj_count = 0;
    cps1_pal_dirty_all = 1;
    cps1_build_palette();
    return 1;
}
