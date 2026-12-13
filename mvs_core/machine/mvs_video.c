/*
 * Neo Geo MVS LSPC2 Ultra-Fast ITCM+DTCM Scanline RGB565 Renderer
 *
 * STM32H7B0 memory placement:
 *   - .dtcm_mvs (0-wait DTCM, ~17.5 KB):
 *       mvs_vram_hi[0x0800]     = 4,096 B (SCB2/SCB3/SCB4 hot sprite attributes)
 *       mvs_pal565[4096]        = 8,192 B (active RGB565 palette bank)
 *       mvs_line_buf[320]       =   640 B (0-wait scanline compose buffer -> 160x 32-bit LCD burst)
 *       mvs_active_spr[381]     = 4,572 B (parsed sprite chain list)
 *   - .sram4 (32 KB SRAM4, 24 KB used):
 *       tc_meta[2048]           = 24,576 B (2-way tile cache tags for 512 KB AXI SRAM cache!)
 *   - .overlay_mvs_bss (AXI RAM_EMU):
 *       mvs_vram_lo[0x8000]     = 65,536 B (SCB1 + Fix map)
 *       mvs_pal_ram[2][4096]    = 16,384 B (dual 16-bit palette banks)
 *       tc_data                 = up to 512 KB (4,096 x 128B decoded C-ROM sprite tiles!)
 *   - .itcm_mvs (0-wait ITCM):
 *       Tile cache lookup, Tier-2 DP-LZ128 decode, 16px & H-shrink blitters, Fix blitter
 */

#include <string.h>
#include "mvs_video.h"

#ifdef TARGET_GNW
#define MVS_VID_ITCM_FN  __attribute__((section(".itcm_mvs")))
#define MVS_VID_DTCM_VAR __attribute__((section(".dtcm_mvs")))
#define MVS_VID_AHB_VAR  __attribute__((section(".ahb_mvs")))
#else
#define MVS_VID_ITCM_FN
#define MVS_VID_DTCM_VAR
#define MVS_VID_AHB_VAR
#endif

#define MVS_MAX_SPRITES      381
#define MVS_MAX_SPR_PER_LINE 96
#define MVS_LCD_W            320
#define MVS_VIS_Y0           16
#define MVS_VIS_Y1           239

/* ---- Split 68 KB VRAM & Dual Palette RAM ---- */
uint16_t mvs_vram_lo[0x8000];
uint16_t mvs_pal_ram[2][0x1000] MVS_VID_AHB_VAR;

uint16_t mvs_vram_hi[0x0800] MVS_VID_DTCM_VAR;
static uint16_t mvs_pal565[0x1000] MVS_VID_DTCM_VAR;
static uint16_t mvs_line_buf[MVS_LCD_W] MVS_VID_DTCM_VAR __attribute__((aligned(16)));

typedef struct {
    int16_t         x;
    uint16_t        y;
    uint16_t        rows;
    uint16_t        scb1_off;
    uint8_t         zoom_x;
    uint8_t         zoom_y;
    uint8_t         fullmode;
    uint8_t         last_tile;   /* 0xFF = uncached; 0..31 = cached SCB1 tile index */
    uint16_t        last_attr;   /* cached SCB1 attr word (palette, flips, auto-anim) */
    uint8_t         last_tattr;  /* MVS_TILE_BLANK / MVS_TILE_OPAQUE / MVS_TILE_TRANS */
    uint8_t         pad;
    uint32_t        last_epoch;  /* tc_misses snapshot when last_tw was fetched */
    const uint32_t *last_tw;     /* cached decoded 128B tile pointer (NULL if blank) */
} mvs_active_spr_t;

static mvs_active_spr_t mvs_active_spr[MVS_MAX_SPRITES] MVS_VID_DTCM_VAR;

/* 14-band (16 scanlines/band = 224 visible lines) Y-culling buckets in 0-wait DTCM */
#define MVS_NUM_BANDS 14
#define MVS_BAND_CAP  160
static uint16_t mvs_band_idx[MVS_NUM_BANDS][MVS_BAND_CAP] MVS_VID_DTCM_VAR;
static uint16_t mvs_band_cnt[MVS_NUM_BANDS] MVS_VID_DTCM_VAR;
static uint8_t  mvs_band_ovf[MVS_NUM_BANDS] MVS_VID_DTCM_VAR;

/* Compact per-8-line Fix Layer non-blank row cache in 0-wait DTCM (480 B) */
typedef struct {
    const uint32_t *tile;
    const uint16_t *pal;
    uint16_t        x_off;
    uint8_t         opaque;
    uint8_t         pad;
} mvs_fix_cell_t;
static mvs_fix_cell_t mvs_fix_row[40] MVS_VID_DTCM_VAR;

/* ---- Video Registers ---- */
static uint16_t vram_offset;
static uint16_t vram_modulo;
static uint16_t vram_read_buf;
static uint8_t  pal_bank;
static uint8_t  dark_mode;
static uint8_t  fix_use_bios;

/* ---- XIP ROM Pointers ---- */
static const uint8_t  *lo_rom;
static const uint32_t *sfix_map;
static const uint8_t  *sfix_pool;
static uint32_t        sfix_num_tiles;

static const uint32_t *srom_map;
static const uint8_t  *srom_pool;
static uint32_t        srom_num_tiles;

static const uint32_t *crom_map;
static const uint8_t  *crom_pool;
static uint32_t        crom_num_tiles;
static uint32_t        crom_tile_mask;

/* ---- 384 KB 3-Way Set-Associative Sprite Tile Cache (Tags in fast AXI SRAM!) ---- */
#define MVS_TC_MAX_SETS 1024u /* 1024 sets x 3 ways x 128 B = 384 KB (3,072 tiles!) */
typedef struct {
    uint32_t tag[3];
    uint8_t  victim;
    uint8_t  pad[3];
} mvs_tc_set_t;

static mvs_tc_set_t tc_meta[MVS_TC_MAX_SETS]; /* 16 KB in cached AXI SRAM (much faster than D3 SRAM4!) */
static uint8_t     *tc_data;
static uint32_t     tc_set_mask;
static uint32_t     tc_hits;
static uint32_t     tc_misses;
static uint8_t      tc_scratch[128] __attribute__((aligned(4)));

/*
 * Exact Neo Geo LSPC2 Hardware Horizontal Shrink Table (zoom_x = 0..14 -> 1..15 pixels)
 * Verified bit-for-bit against FBNeo neo_sprite_render.h (XZOOM 0..14).
 */
static const uint8_t hshrink_idx[15][16] = {
    { 8 },                                                     /* zx= 0 (1px)  */
    { 4, 8 },                                                  /* zx= 1 (2px)  */
    { 4, 8, 12 },                                              /* zx= 2 (3px)  */
    { 2, 4, 8, 12 },                                           /* zx= 3 (4px)  */
    { 2, 4, 8, 12, 14 },                                       /* zx= 4 (5px)  */
    { 2, 4, 6, 8, 12, 14 },                                    /* zx= 5 (6px)  */
    { 2, 4, 6, 8, 10, 12, 14 },                                /* zx= 6 (7px)  */
    { 0, 2, 4, 6, 8, 10, 12, 14 },                             /* zx= 7 (8px)  */
    { 0, 2, 4, 6, 8, 9, 10, 12, 14 },                          /* zx= 8 (9px)  */
    { 0, 2, 3, 4, 6, 8, 9, 10, 12, 14 },                       /* zx= 9 (10px) */
    { 0, 2, 3, 4, 6, 8, 9, 10, 12, 14, 15 },                   /* zx=10 (11px) */
    { 0, 2, 3, 4, 6, 7, 8, 9, 10, 12, 14, 15 },                /* zx=11 (12px) */
    { 0, 2, 3, 4, 6, 7, 8, 9, 10, 12, 13, 14, 15 },            /* zx=12 (13px) */
    { 0, 1, 2, 3, 4, 6, 7, 8, 9, 10, 12, 13, 14, 15 },         /* zx=13 (14px) */
    { 0, 1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },     /* zx=14 (15px) */
};

/* ---- Palette Conversion (Neo Geo 16-bit D R0 G0 B0 R4..1 G4..1 B4..1 -> RGB565) ---- */

static inline uint16_t mvs_color_to_rgb565(uint16_t v, uint8_t dark)
{
    uint32_t d  = (uint32_t)(v >> 15) & 1u;
    uint32_t r6 = (((uint32_t)v >> 6) & 0x3cu) | (((uint32_t)v >> 13) & 2u) | d;
    uint32_t g6 = (((uint32_t)v >> 2) & 0x3cu) | (((uint32_t)v >> 12) & 2u) | d;
    uint32_t b6 = (((uint32_t)v << 2) & 0x3cu) | (((uint32_t)v >> 11) & 2u) | d;
    if (dark) {
        r6 >>= 1;
        g6 >>= 1;
        b6 >>= 1;
    }
    return (uint16_t)(((r6 >> 1) << 11) | (g6 << 5) | (b6 >> 1));
}

void mvs_video_rebuild_palette(void)
{
    const uint16_t *src = mvs_pal_ram[pal_bank];
    uint8_t d = dark_mode;
    for (uint32_t i = 0; i < 0x1000u; i++) {
        mvs_pal565[i] = mvs_color_to_rgb565(src[i], d);
    }
}

/* ---- Split VRAM Helpers ---- */

static inline uint16_t vram_read_raw(uint16_t addr)
{
    return (addr < 0x8000u) ? mvs_vram_lo[addr] : mvs_vram_hi[addr & 0x07ffu];
}

static inline void vram_write_raw(uint16_t addr, uint16_t val)
{
    if (addr < 0x8000u) mvs_vram_lo[addr] = val;
    else                mvs_vram_hi[addr & 0x07ffu] = val;
}

void mvs_vram_set_offset(uint16_t off)
{
    vram_offset   = off;
    vram_read_buf = vram_read_raw(off);
}

uint16_t mvs_vram_read_data(void)
{
    return vram_read_buf;
}

void mvs_vram_write_data(uint16_t val)
{
    vram_write_raw(vram_offset, val);
    /* Hardware A15 does NOT carry on auto-increment/decrement */
    vram_offset   = (uint16_t)((vram_offset & 0x8000u) | ((vram_offset + vram_modulo) & 0x7fffu));
    vram_read_buf = vram_read_raw(vram_offset);
}

void mvs_vram_set_modulo(uint16_t mod) { vram_modulo = mod; }
uint16_t mvs_vram_get_modulo(void)     { return vram_modulo; }

uint16_t mvs_pal_read16(uint32_t word_off)
{
    return mvs_pal_ram[pal_bank][word_off & 0x0fffu];
}

void mvs_pal_write16(uint32_t word_off, uint16_t val)
{
    uint32_t idx = word_off & 0x0fffu;
    if (mvs_pal_ram[pal_bank][idx] != val) {
        mvs_pal_ram[pal_bank][idx] = val;
        mvs_pal565[idx] = mvs_color_to_rgb565(val, dark_mode);
    }
}

void mvs_pal_write8(uint32_t byte_off, uint8_t val)
{
    uint32_t idx = (byte_off >> 1) & 0x0fffu;
    uint16_t cur = mvs_pal_ram[pal_bank][idx];
    uint16_t nxt = (byte_off & 1u) ? (uint16_t)((cur & 0xff00u) | val)
                                   : (uint16_t)((cur & 0x00ffu) | ((uint16_t)val << 8));
    if (nxt != cur) {
        mvs_pal_ram[pal_bank][idx] = nxt;
        mvs_pal565[idx] = mvs_color_to_rgb565(nxt, dark_mode);
    }
}

void mvs_video_set_pal_bank(uint8_t bank)
{
    bank &= 1u;
    if (pal_bank != bank) {
        pal_bank = bank;
        mvs_video_rebuild_palette();
    }
}

void mvs_video_set_dark_mode(uint8_t dark)
{
    dark = dark ? 1u : 0u;
    if (dark_mode != dark) {
        dark_mode = dark;
        mvs_video_rebuild_palette();
    }
}

void mvs_video_set_fix_bios(uint8_t use_bios)
{
    fix_use_bios = use_bios ? 1u : 0u;
}

/* ---- Init & Reset ---- */

void mvs_video_init(const mvs_bios_header_t *bios_hdr, const uint8_t *bios_base,
                    const mvs_xip_header_t *rom_hdr, const uint8_t *rom_base,
                    uint8_t *tile_cache_mem, uint32_t tile_cache_bytes)
{
    lo_rom         = bios_base + bios_hdr->lo_offset;
    sfix_map       = (const uint32_t *)(bios_base + bios_hdr->sfix_map_offset);
    sfix_pool      = bios_base + bios_hdr->sfix_pool_offset;
    sfix_num_tiles = bios_hdr->sfix_num_tiles;

    srom_map       = (const uint32_t *)(rom_base + rom_hdr->srom_map_offset);
    srom_pool      = rom_base + rom_hdr->srom_pool_offset;
    srom_num_tiles = rom_hdr->srom_num_tiles;

    crom_map       = (const uint32_t *)(rom_base + rom_hdr->crom_map_offset);
    crom_pool      = rom_base + rom_hdr->crom_pool_offset;
    crom_num_tiles = rom_hdr->crom_num_tiles;

    uint32_t mask = 0xffffffffu;
    if (crom_num_tiles > 1u) {
        for (uint32_t bit = 0x80000000u; bit != 0; bit >>= 1) {
            if ((crom_num_tiles - 1u) & bit) break;
            mask >>= 1;
        }
    } else {
        mask = 0u;
    }
    crom_tile_mask = mask;

    /* Configure 3-way set-associative AXI SRAM Sprite Tile Cache (up to 384 KB = 3,072 tiles!) */
    tc_data     = NULL;
    tc_set_mask = 0;
    if (tile_cache_mem && tile_cache_bytes >= 384u) {
        uint32_t sets = 1u;
        while ((sets << 1) <= MVS_TC_MAX_SETS && ((sets << 1) * 384u) <= tile_cache_bytes) {
            sets <<= 1;
        }
        tc_data     = tile_cache_mem;
        tc_set_mask = sets - 1u;
    }

    mvs_video_reset();
}

void mvs_video_reset(void)
{
    memset(mvs_vram_lo, 0, sizeof(mvs_vram_lo));
    memset(mvs_vram_hi, 0, sizeof(mvs_vram_hi));
    memset(mvs_pal_ram, 0, sizeof(mvs_pal_ram));
    memset(mvs_pal565,  0, sizeof(mvs_pal565));

    vram_offset   = 0;
    vram_modulo   = 0;
    vram_read_buf = 0;
    pal_bank      = 0;
    dark_mode     = 0;
    fix_use_bios  = 1; /* BIOS sfix active at boot until $3A001B */
    tc_hits = tc_misses = 0;

    if (tc_data) {
        uint32_t sets = tc_set_mask + 1u;
        for (uint32_t i = 0; i < sets; i++) {
            tc_meta[i].tag[0] = 0xffffffffu;
            tc_meta[i].tag[1] = 0xffffffffu;
            tc_meta[i].tag[2] = 0xffffffffu;
            tc_meta[i].victim = 0;
        }
    }
}

/* ============================================================================
 * Hot ITCM Sprite Tile Fetch (512 KB 2-Way AXI Cache + Tier-2 DP-LZ128 Decode)
 * ========================================================================== */

static MVS_VID_ITCM_FN __attribute__((noinline))
void mvs_decode_tile128(const uint8_t *src, uint8_t *dst)
{
    mvs_lz_decode_block128(src, dst);
}

static MVS_VID_ITCM_FN __attribute__((noinline))
const uint32_t *mvs_get_crom_tile(uint32_t code, uint32_t *out_attr)
{
    code &= crom_tile_mask;
    if (__builtin_expect(code >= crom_num_tiles, 0)) {
        *out_attr = MVS_TILE_BLANK;
        return NULL;
    }
    uint32_t entry = crom_map[code];
    uint32_t attr  = MVS_MAP_ATTR(entry);
    *out_attr = attr;
    if (attr == MVS_TILE_BLANK) return NULL;

    uint32_t off = MVS_MAP_OFFSET(entry);
    if (__builtin_expect(!MVS_MAP_IS_COMP(entry), 0)) {
        return (const uint32_t *)(crom_pool + off);
    }

    if (__builtin_expect(tc_data != NULL, 1)) {
        uint32_t set = ((off >> 2) ^ (off >> 12)) & tc_set_mask;
        mvs_tc_set_t *m = &tc_meta[set];
        uint32_t set_off = (set + (set << 1)) << 7; /* set * 384 */
        if (m->tag[0] == off) {
            if (m->victim == 0u) m->victim = 1u;
            tc_hits++;
            return (const uint32_t *)(tc_data + set_off);
        }
        if (m->tag[1] == off) {
            if (m->victim == 1u) m->victim = 2u;
            tc_hits++;
            return (const uint32_t *)(tc_data + set_off + 128u);
        }
        if (m->tag[2] == off) {
            if (m->victim == 2u) m->victim = 0u;
            tc_hits++;
            return (const uint32_t *)(tc_data + set_off + 256u);
        }
        tc_misses++;
        uint32_t way = m->victim;
        m->tag[way]  = off;
        m->victim    = (way == 2u) ? 0u : (uint8_t)(way + 1u);
        uint8_t *dst = tc_data + set_off + (way << 7);
        mvs_decode_tile128(crom_pool + off, dst);
        return (const uint32_t *)dst;
    }

    mvs_decode_tile128(crom_pool + off, tc_scratch);
    return (const uint32_t *)tc_scratch;
}

/* ============================================================================
 * Hot ITCM Blitters (0-wait DTCM mvs_line_buf destination, -mno-unaligned-access safe)
 * ========================================================================== */

static inline void mvs_blit8_opaque_body(uint16_t *dst, uint32_t dw, const uint16_t *pal)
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

static inline void mvs_blit8_opaque_fx_body(uint16_t *dst, uint32_t dw, const uint16_t *pal)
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

static inline void mvs_blit8_trans_body(uint16_t *dst, uint32_t dw, const uint16_t *pal)
{
    uint32_t lo = dw & 0xffffu;
    if (lo) {
        uint32_t p;
        p = lo & 0xfu;         if (p) dst[0] = pal[p];
        p = (lo >> 4) & 0xfu;  if (p) dst[1] = pal[p];
        p = (lo >> 8) & 0xfu;  if (p) dst[2] = pal[p];
        p = lo >> 12;          if (p) dst[3] = pal[p];
    }
    uint32_t hi = dw >> 16;
    if (hi) {
        uint32_t p;
        p = hi & 0xfu;         if (p) dst[4] = pal[p];
        p = (hi >> 4) & 0xfu;  if (p) dst[5] = pal[p];
        p = (hi >> 8) & 0xfu;  if (p) dst[6] = pal[p];
        p = hi >> 12;          if (p) dst[7] = pal[p];
    }
}

static inline void mvs_blit8_trans_fx_body(uint16_t *dst, uint32_t dw, const uint16_t *pal)
{
    uint32_t lo = dw & 0xffffu;
    if (lo) {
        uint32_t p;
        p = lo & 0xfu;         if (p) dst[7] = pal[p];
        p = (lo >> 4) & 0xfu;  if (p) dst[6] = pal[p];
        p = (lo >> 8) & 0xfu;  if (p) dst[5] = pal[p];
        p = lo >> 12;          if (p) dst[4] = pal[p];
    }
    uint32_t hi = dw >> 16;
    if (hi) {
        uint32_t p;
        p = hi & 0xfu;         if (p) dst[3] = pal[p];
        p = (hi >> 4) & 0xfu;  if (p) dst[2] = pal[p];
        p = (hi >> 8) & 0xfu;  if (p) dst[1] = pal[p];
        p = hi >> 12;          if (p) dst[0] = pal[p];
    }
}

static MVS_VID_ITCM_FN __attribute__((noinline))
void mvs_blit8_opaque(uint16_t *dst, uint32_t dw, const uint16_t *pal)
{
    mvs_blit8_opaque_body(dst, dw, pal);
}

static MVS_VID_ITCM_FN __attribute__((noinline))
void mvs_blit8_trans(uint16_t *dst, uint32_t dw, const uint16_t *pal)
{
    mvs_blit8_trans_body(dst, dw, pal);
}

static MVS_VID_ITCM_FN __attribute__((noinline))
void mvs_blit16_opaque(uint16_t *dst, uint32_t w0, uint32_t w1, const uint16_t *pal)
{
    mvs_blit8_opaque_body(dst,     w0, pal);
    mvs_blit8_opaque_body(dst + 8, w1, pal);
}

static MVS_VID_ITCM_FN __attribute__((noinline))
void mvs_blit16_opaque_fx(uint16_t *dst, uint32_t w0, uint32_t w1, const uint16_t *pal)
{
    mvs_blit8_opaque_fx_body(dst,     w1, pal);
    mvs_blit8_opaque_fx_body(dst + 8, w0, pal);
}

static MVS_VID_ITCM_FN __attribute__((noinline))
void mvs_blit16_trans(uint16_t *dst, uint32_t w0, uint32_t w1, const uint16_t *pal)
{
    if (w0) mvs_blit8_trans_body(dst,     w0, pal);
    if (w1) mvs_blit8_trans_body(dst + 8, w1, pal);
}

static MVS_VID_ITCM_FN __attribute__((noinline))
void mvs_blit16_trans_fx(uint16_t *dst, uint32_t w0, uint32_t w1, const uint16_t *pal)
{
    if (w1) mvs_blit8_trans_fx_body(dst,     w1, pal);
    if (w0) mvs_blit8_trans_fx_body(dst + 8, w0, pal);
}

static MVS_VID_ITCM_FN __attribute__((noinline))
void mvs_blit_spr_16clip(int32_t x, uint32_t w0, uint32_t w1, const uint16_t *pal, int flipx)
{
    if (!flipx) {
        if (w0) {
            for (int i = 0; i < 8; i++, w0 >>= 4) {
                int32_t px = x + i;
                if ((uint32_t)px < MVS_LCD_W) {
                    uint32_t p = w0 & 0xfu;
                    if (p) mvs_line_buf[px] = pal[p];
                }
            }
        }
        if (w1) {
            for (int i = 0; i < 8; i++, w1 >>= 4) {
                int32_t px = x + 8 + i;
                if ((uint32_t)px < MVS_LCD_W) {
                    uint32_t p = w1 & 0xfu;
                    if (p) mvs_line_buf[px] = pal[p];
                }
            }
        }
    } else {
        if (w1) {
            for (int i = 7; i >= 0; i--, w1 >>= 4) {
                int32_t px = x + i;
                if ((uint32_t)px < MVS_LCD_W) {
                    uint32_t p = w1 & 0xfu;
                    if (p) mvs_line_buf[px] = pal[p];
                }
            }
        }
        if (w0) {
            for (int i = 7; i >= 0; i--, w0 >>= 4) {
                int32_t px = x + 8 + i;
                if ((uint32_t)px < MVS_LCD_W) {
                    uint32_t p = w0 & 0xfu;
                    if (p) mvs_line_buf[px] = pal[p];
                }
            }
        }
    }
}

static MVS_VID_ITCM_FN __attribute__((noinline))
void mvs_blit_spr_hshrink(int32_t x, uint8_t zx, uint32_t w0, uint32_t w1,
                          const uint16_t *pal, int flipx)
{
    const uint8_t *tbl = hshrink_idx[zx];
    int32_t n = (int32_t)zx + 1;
    if (!flipx) {
        for (int32_t k = 0; k < n; k++) {
            int32_t px = x + k;
            if ((uint32_t)px >= MVS_LCD_W) continue;
            uint32_t si = tbl[k];
            uint32_t p  = (si < 8u) ? ((w0 >> (si << 2)) & 0xfu) : ((w1 >> ((si - 8u) << 2)) & 0xfu);
            if (p) mvs_line_buf[px] = pal[p];
        }
    } else {
        for (int32_t k = 0; k < n; k++) {
            int32_t px = x + (n - 1 - k);
            if ((uint32_t)px >= MVS_LCD_W) continue;
            uint32_t si = tbl[k];
            uint32_t p  = (si < 8u) ? ((w0 >> (si << 2)) & 0xfu) : ((w1 >> ((si - 8u) << 2)) & 0xfu);
            if (p) mvs_line_buf[px] = pal[p];
        }
    }
}

/* ============================================================================
 * Scanline Range Renderer (Full Frame or Mid-Frame IRQ2 Raster Slices)
 * ========================================================================== */

void mvs_video_clear_letterbox(uint16_t *lcd_fb)
{
    if (!lcd_fb) return;
    /* Top 8 rows (Y=0..7) and bottom 8 rows (Y=232..239) = black */
    memset(&lcd_fb[0], 0, 8u * MVS_LCD_W * sizeof(uint16_t));
    memset(&lcd_fb[232u * MVS_LCD_W], 0, 8u * MVS_LCD_W * sizeof(uint16_t));
}

static MVS_VID_ITCM_FN __attribute__((noinline))
int mvs_prepare_sprites(int y_start, int y_end, int use_bands)
{
    int32_t sx = 0, sy = 0, rows = 0;
    uint8_t zy = 0, zx = 0, fullmode = 0;
    int cnt = 0;

    int b0 = (y_start - MVS_VIS_Y0) >> 4;
    int b1 = (y_end   - MVS_VIS_Y0) >> 4;
    if (use_bands) {
        for (int b = b0; b <= b1; b++) {
            mvs_band_cnt[b] = 0;
            mvs_band_ovf[b] = 0;
        }
    }
    uint32_t span = (uint32_t)(y_end - y_start);

    for (int s = 0; s < MVS_MAX_SPRITES; s++) {
        uint16_t scb2 = mvs_vram_hi[0x000u + s];
        uint16_t scb3 = mvs_vram_hi[0x200u + s];
        uint16_t scb4 = mvs_vram_hi[0x400u + s];

        if (scb3 & 0x40u) {
            sx = (sx + zx + 1) & 0x1ff;
        } else {
            sy = (0x200 - (scb3 >> 7)) & 0x1ff;
            sx = (scb4 >> 7) & 0x1ff;
            zy = (uint8_t)(scb2 & 0xffu);
            uint32_t sz = scb3 & 0x3fu;
            if (sz > 0x20u) {
                rows     = 0x200;
                fullmode = 1;
            } else {
                rows     = (int32_t)(sz << 4);
                fullmode = 0;
            }
        }
        zx = (uint8_t)((scb2 >> 8) & 0x0fu);
        if (rows == 0) continue;

        int32_t draw_x = (sx >= 0x1e0) ? (sx - 0x200) : sx;
        if (draw_x + (int32_t)zx < 0 || draw_x >= MVS_LCD_W) continue;

        /* Conservative exact vertical span in Z_512 (accounts for non-fullmode zoom_y clip) */
        uint32_t eff_rows = (uint32_t)rows;
        if (!fullmode && zy != 0xffu && eff_rows <= 256u) {
            uint32_t zmax = (uint32_t)zy + 1u;
            if (eff_rows > zmax) eff_rows = zmax;
        }

        /* Exact circular interval intersection against [y_start, y_end] */
        if ((((uint32_t)y_start - (uint32_t)sy) & 0x1ffu) >= eff_rows &&
            (((uint32_t)sy - (uint32_t)y_start) & 0x1ffu) > span) {
            continue;
        }

        int idx = cnt++;
        mvs_active_spr_t *sp = &mvs_active_spr[idx];
        sp->x          = (int16_t)draw_x;
        sp->y          = (uint16_t)sy;
        sp->rows       = (uint16_t)rows;
        sp->scb1_off   = (uint16_t)(s << 6);
        sp->zoom_x     = zx;
        sp->zoom_y     = zy;
        sp->fullmode   = fullmode;
        sp->last_tile  = 0xffu;
        sp->last_attr  = 0;
        sp->last_tattr = MVS_TILE_BLANK;
        sp->pad        = 0;
        sp->last_epoch = 0xffffffffu;
        sp->last_tw    = NULL;

        if (use_bands) {
            if (eff_rows >= 240u) {
                for (int b = b0; b <= b1; b++) {
                    uint16_t bc = mvs_band_cnt[b];
                    if (__builtin_expect(bc < MVS_BAND_CAP, 1)) {
                        mvs_band_idx[b][bc] = (uint16_t)idx;
                        mvs_band_cnt[b] = (uint16_t)(bc + 1u);
                    } else {
                        mvs_band_ovf[b] = 1u;
                    }
                }
            } else {
                for (int b = b0; b <= b1; b++) {
                    uint32_t by0 = (uint32_t)(MVS_VIS_Y0 + (b << 4));
                    if (((by0 - (uint32_t)sy) & 0x1ffu) < eff_rows ||
                        (((uint32_t)sy - by0) & 0x1ffu) < 16u) {
                        uint16_t bc = mvs_band_cnt[b];
                        if (__builtin_expect(bc < MVS_BAND_CAP, 1)) {
                            mvs_band_idx[b][bc] = (uint16_t)idx;
                            mvs_band_cnt[b] = (uint16_t)(bc + 1u);
                        } else {
                            mvs_band_ovf[b] = 1u;
                        }
                    }
                }
            }
        }
    }
    return cnt;
}

MVS_VID_ITCM_FN
void mvs_video_render_lines(uint16_t *lcd_fb, int y_start, int y_end,
                            mvs_display_mode_t disp_mode,
                            uint8_t auto_anim_cnt, uint8_t auto_anim_disabled)
{
    if (!lcd_fb) return;
    if (y_start < MVS_VIS_Y0) y_start = MVS_VIS_Y0;
    if (y_end   > MVS_VIS_Y1) y_end   = MVS_VIS_Y1;
    if (y_start > y_end) return;

    int use_bands = ((y_end - y_start) >= 16);
    int spr_cnt   = mvs_prepare_sprites(y_start, y_end, use_bands);
    uint16_t bg_col = mvs_pal565[0x0fffu];
    uint32_t bg32   = (uint32_t)bg_col | ((uint32_t)bg_col << 16);

    const uint32_t *fmap  = fix_use_bios ? sfix_map       : srom_map;
    const uint8_t  *fpool = fix_use_bios ? sfix_pool      : srom_pool;
    uint32_t        fnum  = fix_use_bios ? sfix_num_tiles : srom_num_tiles;
    int fix_c0 = (disp_mode == MVS_DISP_CROP_304) ? 1  : 0;
    int fix_c1 = (disp_mode == MVS_DISP_CROP_304) ? 39 : 40;
    int fix_cached_cy = -1;
    int fix_row_cnt   = 0;
    uint32_t coh_hits = 0;

    for (int y = y_start; y <= y_end; y++) {
        /* 1. Clear 0-wait DTCM scanline buffer (4x unrolled STMIA burst) */
        uint32_t *lb32 = (uint32_t *)mvs_line_buf;
        for (int i = 0; i < MVS_LCD_W / 2; i += 4) {
            lb32[i + 0] = bg32;
            lb32[i + 1] = bg32;
            lb32[i + 2] = bg32;
            lb32[i + 3] = bg32;
        }

        /* 2. Composite sprites intersecting scanline y (hardware limit 96/line) */
        int on_line = 0;
        int b = (y - MVS_VIS_Y0) >> 4;
        int band_active = use_bands && !mvs_band_ovf[b];
        int loop_n = band_active ? (int)mvs_band_cnt[b] : spr_cnt;
        const uint16_t *bidx = band_active ? mvs_band_idx[b] : NULL;

        for (int i = 0; i < loop_n; i++) {
            mvs_active_spr_t *sp = &mvs_active_spr[bidx ? (int)bidx[i] : i];
            uint32_t spr_line = ((uint32_t)y - sp->y) & 0x1ffu;
            if (spr_line >= sp->rows) continue;

            uint32_t tile, row_y;
            if (__builtin_expect(sp->zoom_y == 0xffu, 1)) {
                /* Unzoomed Y fast path: zero 000-lo.lo OSPI Flash read! */
                tile  = spr_line >> 4;
                row_y = spr_line & 0x0fu;
            } else {
                uint32_t zline  = spr_line & 0xffu;
                uint32_t invert = spr_line & 0x100u;
                if (invert) zline ^= 0xffu;
                if (sp->fullmode) {
                    uint32_t period = ((uint32_t)sp->zoom_y + 1u) << 1;
                    zline %= period;
                    if (zline > sp->zoom_y) {
                        zline   = period - 1u - zline;
                        invert ^= 0x100u;
                    }
                } else if (zline > sp->zoom_y) {
                    continue;
                }
                uint8_t zv = lo_rom[((uint32_t)sp->zoom_y << 8) + zline];
                tile  = zv >> 4;
                row_y = zv & 0x0fu;
                if (invert) {
                    tile  ^= 0x1fu;
                    row_y ^= 0x0fu;
                }
            }

            if (++on_line > MVS_MAX_SPR_PER_LINE) break;

            /*
             * Per-sprite vertical tile coherence cache (0-wait DTCM):
             * 15 out of 16 consecutive scanlines hit the exact same SCB1 tile!
             * Validated against tc_misses epoch so eviction is 100% impossible.
             */
            const uint32_t *tw;
            uint16_t attr;
            uint32_t tattr;
            if (__builtin_expect(tile == sp->last_tile, 1)) {
                tattr = sp->last_tattr;
                if (tattr == MVS_TILE_BLANK) continue;
                if (__builtin_expect(tc_data != NULL && sp->last_epoch == tc_misses, 1)) {
                    tw   = sp->last_tw;
                    attr = sp->last_attr;
                    coh_hits++;
                    goto have_tile;
                }
            }

            {
                uint32_t scb1_idx = (uint32_t)sp->scb1_off + (tile << 1);
                uint32_t code = mvs_vram_lo[scb1_idx];
                attr          = mvs_vram_lo[scb1_idx + 1u];
                code |= ((uint32_t)(attr & 0x00f0u) << 12);

                if (!auto_anim_disabled) {
                    if (attr & 0x0008u)      code = (code & ~7u) | (auto_anim_cnt & 7u);
                    else if (attr & 0x0004u) code = (code & ~3u) | (auto_anim_cnt & 3u);
                }

                tw = mvs_get_crom_tile(code, &tattr);
                sp->last_tile  = (uint8_t)tile;
                sp->last_attr  = attr;
                sp->last_tattr = (uint8_t)tattr;
                sp->last_epoch = tc_misses;
                sp->last_tw    = tw;
                if (!tw) continue;
            }

        have_tile:
            if (attr & 0x0002u) row_y ^= 0x0fu;
            uint32_t w0 = tw[(row_y << 1) + 0u];
            uint32_t w1 = tw[(row_y << 1) + 1u];
            if ((w0 | w1) == 0u) continue;
            const uint16_t *pal = &mvs_pal565[(attr & 0xff00u) >> 4];
            int flipx = attr & 0x0001u;

            if (__builtin_expect(sp->zoom_x == 15u, 1)) {
                if (__builtin_expect((uint32_t)sp->x <= (MVS_LCD_W - 16u), 1)) {
                    uint16_t *dst = &mvs_line_buf[sp->x];
                    if (tattr == MVS_TILE_OPAQUE) {
                        if (!flipx) mvs_blit16_opaque(dst, w0, w1, pal);
                        else        mvs_blit16_opaque_fx(dst, w0, w1, pal);
                    } else {
                        if (!flipx) mvs_blit16_trans(dst, w0, w1, pal);
                        else        mvs_blit16_trans_fx(dst, w0, w1, pal);
                    }
                } else {
                    mvs_blit_spr_16clip(sp->x, w0, w1, pal, flipx);
                }
            } else {
                mvs_blit_spr_hshrink(sp->x, sp->zoom_x, w0, w1, pal, flipx);
            }
        }

        /* 3. Overlay Fix Layer (cached once per 8-line row cy -> skips 85%+ blank HUD rows!) */
        int cy = y >> 3;
        if (cy != fix_cached_cy) {
            fix_cached_cy = cy;
            fix_row_cnt   = 0;
            for (int cx = fix_c0; cx < fix_c1; cx++) {
                uint16_t fword = mvs_vram_lo[0x7000u + ((uint32_t)cx << 5) + (uint32_t)cy];
                uint32_t fcode = fword & 0x0fffu;
                if (fcode >= fnum) continue;
                uint32_t fe = fmap[fcode];
                uint32_t fa = MVS_MAP_ATTR(fe);
                if (fa == MVS_TILE_BLANK) continue;

                mvs_fix_cell_t *fc = &mvs_fix_row[fix_row_cnt++];
                fc->tile   = (const uint32_t *)(fpool + MVS_MAP_OFFSET(fe));
                fc->pal    = &mvs_pal565[(fword >> 12) << 4];
                fc->x_off  = (uint16_t)(cx << 3);
                fc->opaque = (fa == MVS_TILE_OPAQUE) ? 1u : 0u;
                fc->pad    = 0;
            }
        }
        if (fix_row_cnt > 0) {
            uint32_t frow = (uint32_t)y & 7u;
            for (int k = 0; k < fix_row_cnt; k++) {
                const mvs_fix_cell_t *fc = &mvs_fix_row[k];
                uint32_t dw = fc->tile[frow];
                if (fc->opaque) {
                    mvs_blit8_opaque(&mvs_line_buf[fc->x_off], dw, fc->pal);
                } else if (dw) {
                    mvs_blit8_trans(&mvs_line_buf[fc->x_off], dw, fc->pal);
                }
            }
        }

        /* 4. Optional clean 304x224 arcade safe-area side crop */
        if (disp_mode == MVS_DISP_CROP_304) {
            lb32[0] = lb32[1] = lb32[2] = lb32[3] = 0u;
            lb32[156] = lb32[157] = lb32[158] = lb32[159] = 0u;
        }

        /* 5. Burst-flush DTCM scanline -> uncached LTDC framebuffer (160 x 32-bit posted writes!) */
        uint32_t *dst32 = (uint32_t *)&lcd_fb[(y - MVS_VIS_Y0 + 8) * MVS_LCD_W];
        for (int i = 0; i < MVS_LCD_W / 2; i += 4) {
            dst32[i + 0] = lb32[i + 0];
            dst32[i + 1] = lb32[i + 1];
            dst32[i + 2] = lb32[i + 2];
            dst32[i + 3] = lb32[i + 3];
        }
    }
    tc_hits += coh_hits;
}

void mvs_video_get_cache_stats(uint32_t *hits, uint32_t *misses)
{
    if (hits)   *hits   = tc_hits;
    if (misses) *misses = tc_misses;
}

void mvs_video_get_regs(mvs_video_regs_t *out)
{
    out->vram_offset   = vram_offset;
    out->vram_modulo   = vram_modulo;
    out->vram_read_buf = vram_read_buf;
    out->pal_bank      = pal_bank;
    out->dark_mode     = dark_mode;
    out->fix_use_bios  = fix_use_bios;
    out->pad[0] = out->pad[1] = out->pad[2] = 0;
}

void mvs_video_set_regs(const mvs_video_regs_t *in)
{
    vram_offset   = in->vram_offset;
    vram_modulo   = in->vram_modulo;
    vram_read_buf = in->vram_read_buf;
    pal_bank      = in->pal_bank & 1u;
    dark_mode     = in->dark_mode ? 1u : 0u;
    fix_use_bios  = in->fix_use_bios ? 1u : 0u;
    mvs_video_rebuild_palette();
}
