#include "snes_internal.h"

/*
 * Ultra-Fast Single-Scanline SNES PPU (STM32H7B0 Cortex-M7 Optimized)
 *
 * Key optimizations for 280 MHz Cortex-M7 + 16 KB D-Cache + Uncached LTDC FB:
 *   - 64 KB Lazy 4bpp Planar-to-Chunky Tile Cache (g_vram_4bpp[2048][8] + 2 KB DTCM meta):
 *     1-LDR tile row read (32 B = 1 cache line) + O(1) empty skip + branchless opaque path
 *   - 3-cycle __builtin_bswap32 + nibble-swap H-flip (frees 1 KB DTCM LUT)
 *   - Packed 32-bit DTCM scanline buffers: (prio<<28)|(1<<27)|(src<<24)|color16
 *   - Fused single-buffer RGB565 Mode 1 backdrop_sub_565 (0 below[], 0 color-math pass on SMW!)
 *   - Frame-cached pre-decoded OAM list + unrolled 8-px cached 4bpp sprite tile inner loop
 *   - Branchless 32-bit packed uncached framebuffer blit (halves uncached AXI writes)
 */

SNES_DTCM uint32_t g_planar_lut[256];
SNES_DTCM uint8_t  g_vram_tile_meta[2048]; /* 0=mixed, 1=empty, 2=opaque, 3=dirty */

static inline uint32_t rev_nibbles32(uint32_t v)
{
    v = __builtin_bswap32(v);
    return ((v & 0x0F0F0F0Fu) << 4) | ((v >> 4) & 0x0F0F0F0Fu);
}

/* Lazy 4bpp planar-to-chunky tile decoder (placed in cached AXI SRAM, 0 ITCM cost) */
SNES_NOINLINE static uint8_t ppu_decode_tile_4bpp(uint32_t tile_idx)
{
    const uint16_t *v16 = (const uint16_t *)(const void *)g_vram;
    uint32_t wbase  = tile_idx << 4;
    uint32_t *dst   = g_vram_4bpp[tile_idx];
    uint32_t any_nz = 0u;
    uint32_t all_op = 0xFFu;
    for (uint32_t r = 0; r < 8u; r++) {
        uint16_t bp01 = v16[wbase + r];
        uint16_t bp23 = v16[wbase + r + 8u];
        uint32_t m = bp01 | bp23;
        any_nz |= m;
        all_op &= (m | (m >> 8));
        dst[r] = g_planar_lut[bp01 & 0xFFu]
               | (g_planar_lut[bp01 >> 8] << 1)
               | (g_planar_lut[bp23 & 0xFFu] << 2)
               | (g_planar_lut[bp23 >> 8] << 3);
    }
    uint8_t meta = (any_nz == 0u) ? 1u : (((all_op & 0xFFu) == 0xFFu) ? 2u : 0u);
    g_vram_tile_meta[tile_idx] = meta;
    return meta;
}

typedef struct {
    int16_t sx;
    uint8_t y;
    uint8_t h;
    uint8_t tile;
    uint8_t attr;
    uint8_t w_tiles;
    uint8_t pad;
} snes_oam_fast_t;

static SNES_DTCM snes_oam_fast_t g_oam_fast[128];
static SNES_DTCM uint32_t        g_oam_line_mask[8]; /* 256-bit active-scanline mask (O(1) empty skip!) */
static SNES_DTCM uint8_t         g_oam_fast_cnt;
static SNES_DTCM uint8_t         g_oam_dirty;

#define PPU_TAG_CMP(prio)        ((uint32_t)(prio) << 28)
#define PPU_TAG_STORE(prio, src) (((uint32_t)(prio) << 28) | (1u << 27) | ((uint32_t)(src) << 24))
#define PPU_FLAG_565             (1u << 23)

/* Layer source IDs for CGADSUB color math mask */
enum {
    SRC_BG1        = 0,
    SRC_BG2        = 1,
    SRC_BG3        = 2,
    SRC_BG4        = 3,
    SRC_OBJ        = 4, /* OAM palettes 4..7 participate in color math */
    SRC_BACK       = 5,
    SRC_OBJ_NOMATH = 6  /* OAM palettes 0..3 exempt from color math */
};

/* Sprite size table indexed by (objsel >> 5) & 7 */
static const uint8_t obj_w_tbl[8][2] = {
    {  8, 16 }, {  8, 32 }, {  8, 64 }, { 16, 32 },
    { 16, 64 }, { 32, 64 }, { 16, 32 }, { 16, 32 }
};
static const uint8_t obj_h_tbl[8][2] = {
    {  8, 16 }, {  8, 32 }, {  8, 64 }, { 16, 32 },
    { 16, 64 }, { 32, 64 }, { 32, 64 }, { 32, 32 }
};

void snes_ppu_init_luts(void)
{
    /* g_planar_lut[b]: MSB (pixel 0) -> nibble 0, LSB (pixel 7) -> nibble 7 */
    for (uint32_t b = 0; b < 256u; b++) {
        uint32_t v = 0;
        for (int p = 0; p < 8; p++) {
            if (b & (0x80u >> p)) v |= (1u << (p * 4));
        }
        g_planar_lut[b] = v;
    }
}

static inline uint16_t bgr555_to_rgb565_bright(uint16_t bgr)
{
    uint32_t r = g_ppu.bright_tbl[bgr & 0x1Fu];
    uint32_t g = g_ppu.bright_tbl[(bgr >> 5) & 0x1Fu];
    uint32_t b = g_ppu.bright_tbl[(bgr >> 10) & 0x1Fu];
    return (uint16_t)((r << 11) | (g << 6) | ((g >> 4) << 5) | b);
}

/* 4-cycle register-only exact BGR555->RGB565 when full brightness (INIDISP & 0x0F == 15) */
static inline uint16_t bgr555_to_rgb565_full(uint16_t c)
{
    return (uint16_t)(((c & 0x001Fu) << 11) |
                      ((c & 0x03E0u) << 1)  |
                      ((c & 0x0200u) >> 4)  |
                      ((c & 0x7C00u) >> 10));
}

static void ppu_rebuild_brightness_luts(void)
{
    uint32_t br = (g_ppu.inidisp & 0x80u) ? 0u : (g_ppu.inidisp & 0x0Fu);
    for (uint32_t c = 0; c < 32u; c++) {
        g_ppu.bright_tbl[c] = (uint8_t)((c * br) / 15u);
    }
    for (uint32_t i = 0; i < 256u; i++) {
        g_ppu.cgram565[i] = bgr555_to_rgb565_bright(g_ppu.cgram[i]);
    }
    g_ppu.cgram_dirty = 0u;
}

void snes_ppu_invalidate_oam(void)
{
    g_oam_dirty = 1u;
}

void snes_ppu_invalidate_vram(void)
{
    memset(g_vram_tile_meta, 3, sizeof(g_vram_tile_meta));
}

void snes_ppu_reset(void)
{
    memset(&g_ppu, 0, sizeof(g_ppu));
    g_ppu.inidisp = 0x80u; /* Forced blank */
    g_ppu.stat77  = 0x01u; /* PPU1 version 1 */
    g_ppu.stat78  = g_snes.is_pal ? 0x13u : 0x03u; /* PPU2 version 3 + PAL bit */
    g_ppu.vdisp   = 224u;
    g_ppu.ophct   = 0x1FFu;
    g_ppu.opvct   = 0x1FFu;
    g_ppu.cgram_dirty = 1u;
    g_oam_dirty   = 1u;
    g_oam_fast_cnt = 0u;
    snes_ppu_invalidate_vram();
    snes_ppu_init_luts();
    ppu_rebuild_brightness_luts();
}

static inline uint16_t vram_remap(uint16_t addr)
{
    switch ((g_ppu.vmain >> 2) & 3u) {
        case 1: return (uint16_t)((addr & 0xFF00u) | ((addr & 0x001Fu) << 3) | ((addr >> 5) & 7u));
        case 2: return (uint16_t)((addr & 0xFE00u) | ((addr & 0x003Fu) << 3) | ((addr >> 6) & 7u));
        case 3: return (uint16_t)((addr & 0xFC00u) | ((addr & 0x007Fu) << 3) | ((addr >> 7) & 7u));
        default: return addr;
    }
}

static inline uint16_t vram_step(void)
{
    static const uint16_t steps[4] = { 1, 32, 128, 128 };
    return steps[g_ppu.vmain & 3u];
}

static inline uint16_t vram_read_word(uint16_t waddr)
{
    const uint16_t *v16 = (const uint16_t *)(const void *)g_vram;
    return v16[waddr & 0x7FFFu];
}

static void ppu_sync_window_flags(void)
{
    uint8_t w12 = g_ppu.w12sel;
    uint8_t w34 = g_ppu.w34sel;
    uint8_t wo  = g_ppu.wobjsel;
    uint8_t wl  = g_ppu.wbglog;
    uint8_t wol = g_ppu.wobjlog;

    g_ppu.bg[0].win1_inv = (w12 >> 0) & 1u; g_ppu.bg[0].win1_en = (w12 >> 1) & 1u;
    g_ppu.bg[0].win2_inv = (w12 >> 2) & 1u; g_ppu.bg[0].win2_en = (w12 >> 3) & 1u;
    g_ppu.bg[1].win1_inv = (w12 >> 4) & 1u; g_ppu.bg[1].win1_en = (w12 >> 5) & 1u;
    g_ppu.bg[1].win2_inv = (w12 >> 6) & 1u; g_ppu.bg[1].win2_en = (w12 >> 7) & 1u;

    g_ppu.bg[2].win1_inv = (w34 >> 0) & 1u; g_ppu.bg[2].win1_en = (w34 >> 1) & 1u;
    g_ppu.bg[2].win2_inv = (w34 >> 2) & 1u; g_ppu.bg[2].win2_en = (w34 >> 3) & 1u;
    g_ppu.bg[3].win1_inv = (w34 >> 4) & 1u; g_ppu.bg[3].win1_en = (w34 >> 5) & 1u;
    g_ppu.bg[3].win2_inv = (w34 >> 6) & 1u; g_ppu.bg[3].win2_en = (w34 >> 7) & 1u;

    g_ppu.obj_cfg.win1_inv = (wo >> 0) & 1u; g_ppu.obj_cfg.win1_en = (wo >> 1) & 1u;
    g_ppu.obj_cfg.win2_inv = (wo >> 2) & 1u; g_ppu.obj_cfg.win2_en = (wo >> 3) & 1u;

    g_ppu.col_win1_inv = (wo >> 4) & 1u; g_ppu.col_win1_en = (wo >> 5) & 1u;
    g_ppu.col_win2_inv = (wo >> 6) & 1u; g_ppu.col_win2_en = (wo >> 7) & 1u;

    g_ppu.bg[0].win_mask_logic = (wl >> 0) & 3u;
    g_ppu.bg[1].win_mask_logic = (wl >> 2) & 3u;
    g_ppu.bg[2].win_mask_logic = (wl >> 4) & 3u;
    g_ppu.bg[3].win_mask_logic = (wl >> 6) & 3u;
    g_ppu.obj_cfg.win_mask_logic = (wol >> 0) & 3u;
    g_ppu.col_win_logic          = (wol >> 2) & 3u;
}

void snes_ppu_write(uint16_t addr, uint8_t val)
{
    switch (addr) {
        case 0x2100u:
            if (g_ppu.inidisp != val) {
                g_ppu.inidisp = val;
                g_ppu.cgram_dirty = 1u;
            }
            break;
        case 0x2101u: g_ppu.objsel = val; g_oam_dirty = 1u; break;
        case 0x2102u:
            g_ppu.oam_addr = (uint16_t)((g_ppu.oam_addr & 0x0100u) | val);
            g_ppu.oam_cur  = (uint16_t)(g_ppu.oam_addr << 1);
            if (g_ppu.oam_prio) g_oam_dirty = 1u;
            break;
        case 0x2103u:
            g_ppu.oam_addr = (uint16_t)((g_ppu.oam_addr & 0x00FFu) | (((uint16_t)val & 1u) << 8));
            g_ppu.oam_prio = (val >> 7) & 1u;
            g_ppu.oam_cur  = (uint16_t)(g_ppu.oam_addr << 1);
            g_oam_dirty    = 1u;
            break;
        case 0x2104u: {
            uint16_t a = g_ppu.oam_cur;
            if (a < 512u) {
                if ((a & 1u) == 0u) {
                    g_ppu.oam_latch = val;
                } else {
                    g_ppu.oam_raw[a - 1u] = g_ppu.oam_latch;
                    g_ppu.oam_raw[a]      = val;
                    g_oam_dirty = 1u;
                }
            } else {
                g_ppu.oam_raw[512u + (a & 31u)] = val;
                g_oam_dirty = 1u;
            }
            g_ppu.oam_cur = (uint16_t)((a + 1u) & 0x3FFu);
            break;
        }
        case 0x2105u:
            g_ppu.bgmode = val;
            g_ppu.bg[0].tile_size = (val >> 4) & 1u;
            g_ppu.bg[1].tile_size = (val >> 5) & 1u;
            g_ppu.bg[2].tile_size = (val >> 6) & 1u;
            g_ppu.bg[3].tile_size = (val >> 7) & 1u;
            break;
        case 0x2106u:
            g_ppu.mosaic = val;
            g_ppu.bg[0].mosaic = (val >> 0) & 1u;
            g_ppu.bg[1].mosaic = (val >> 1) & 1u;
            g_ppu.bg[2].mosaic = (val >> 2) & 1u;
            g_ppu.bg[3].mosaic = (val >> 3) & 1u;
            break;
        case 0x2107u: case 0x2108u: case 0x2109u: case 0x210Au: {
            int i = addr - 0x2107u;
            g_ppu.bg[i].screen_addr = (uint16_t)((val & 0xFCu) << 8);
            g_ppu.bg[i].screen_size = val & 3u;
            break;
        }
        case 0x210Bu:
            g_ppu.bg[0].tiledata_addr = (uint16_t)((val & 0x0Fu) << 12);
            g_ppu.bg[1].tiledata_addr = (uint16_t)((val & 0xF0u) << 8);
            break;
        case 0x210Cu:
            g_ppu.bg[2].tiledata_addr = (uint16_t)((val & 0x0Fu) << 12);
            g_ppu.bg[3].tiledata_addr = (uint16_t)((val & 0xF0u) << 8);
            break;

        /* BG1-4 H/V Scroll */
        case 0x210Du:
            g_ppu.bg[0].hoffset = (uint16_t)(((uint16_t)val << 8) | (g_ppu.bgofs_latch & ~7u) | (g_ppu.bghofs_latch & 7u));
            g_ppu.bgofs_latch = val;
            g_ppu.bghofs_latch = val;
            {
                int32_t v13 = (int32_t)((((uint32_t)val << 8) | g_ppu.m7_latch) & 0x1FFFu);
                if (v13 & 0x1000) v13 |= ~0x1FFF;
                g_ppu.m7hofs = (int16_t)v13;
                g_ppu.m7_latch = val;
            }
            break;
        case 0x210Eu:
            g_ppu.bg[0].voffset = (uint16_t)(((uint16_t)val << 8) | g_ppu.bgofs_latch);
            g_ppu.bgofs_latch = val;
            {
                int32_t v13 = (int32_t)((((uint32_t)val << 8) | g_ppu.m7_latch) & 0x1FFFu);
                if (v13 & 0x1000) v13 |= ~0x1FFF;
                g_ppu.m7vofs = (int16_t)v13;
                g_ppu.m7_latch = val;
            }
            break;
        case 0x210Fu: case 0x2111u: case 0x2113u: {
            int i = (addr - 0x210Du) >> 1;
            g_ppu.bg[i].hoffset = (uint16_t)(((uint16_t)val << 8) | (g_ppu.bgofs_latch & ~7u) | (g_ppu.bghofs_latch & 7u));
            g_ppu.bgofs_latch = val;
            g_ppu.bghofs_latch = val;
            break;
        }
        case 0x2110u: case 0x2112u: case 0x2114u: {
            int i = (addr - 0x210Eu) >> 1;
            g_ppu.bg[i].voffset = (uint16_t)(((uint16_t)val << 8) | g_ppu.bgofs_latch);
            g_ppu.bgofs_latch = val;
            break;
        }

        /* VRAM control & write */
        case 0x2115u: g_ppu.vmain = val; break;
        case 0x2116u:
            g_ppu.vmaddr = (uint16_t)((g_ppu.vmaddr & 0xFF00u) | val);
            g_ppu.vram_prefetch = vram_read_word(vram_remap(g_ppu.vmaddr));
            break;
        case 0x2117u:
            g_ppu.vmaddr = (uint16_t)((g_ppu.vmaddr & 0x00FFu) | ((uint16_t)val << 8));
            g_ppu.vram_prefetch = vram_read_word(vram_remap(g_ppu.vmaddr));
            break;
        case 0x2118u: {
            uint16_t a = vram_remap(g_ppu.vmaddr) & 0x7FFFu;
            g_vram[((uint32_t)a) << 1] = val;
            g_vram_tile_meta[a >> 4] = 3u;
            if (!(g_ppu.vmain & 0x80u)) g_ppu.vmaddr = (uint16_t)(g_ppu.vmaddr + vram_step());
            break;
        }
        case 0x2119u: {
            uint16_t a = vram_remap(g_ppu.vmaddr) & 0x7FFFu;
            g_vram[(((uint32_t)a) << 1) + 1u] = val;
            g_vram_tile_meta[a >> 4] = 3u;
            if (g_ppu.vmain & 0x80u) g_ppu.vmaddr = (uint16_t)(g_ppu.vmaddr + vram_step());
            break;
        }

        /* Mode 7 registers */
        case 0x211Au: g_ppu.m7sel = val; break;
        case 0x211Bu:
            g_ppu.m7a = (int16_t)(((uint16_t)val << 8) | g_ppu.m7_latch);
            g_ppu.m7_latch = val;
            g_ppu.mpy_result = (int32_t)g_ppu.m7a * (int32_t)(int8_t)(g_ppu.m7b >> 8);
            break;
        case 0x211Cu:
            g_ppu.m7b = (int16_t)(((uint16_t)val << 8) | g_ppu.m7_latch);
            g_ppu.m7_latch = val;
            g_ppu.mpy_result = (int32_t)g_ppu.m7a * (int32_t)(int8_t)val;
            break;
        case 0x211Du: g_ppu.m7c = (int16_t)(((uint16_t)val << 8) | g_ppu.m7_latch); g_ppu.m7_latch = val; break;
        case 0x211Eu: g_ppu.m7d = (int16_t)(((uint16_t)val << 8) | g_ppu.m7_latch); g_ppu.m7_latch = val; break;
        case 0x211Fu: {
            int32_t v13 = (int32_t)((((uint32_t)val << 8) | g_ppu.m7_latch) & 0x1FFFu);
            if (v13 & 0x1000) v13 |= ~0x1FFF;
            g_ppu.m7x = (int16_t)v13;
            g_ppu.m7_latch = val;
            break;
        }
        case 0x2120u: {
            int32_t v13 = (int32_t)((((uint32_t)val << 8) | g_ppu.m7_latch) & 0x1FFFu);
            if (v13 & 0x1000) v13 |= ~0x1FFF;
            g_ppu.m7y = (int16_t)v13;
            g_ppu.m7_latch = val;
            break;
        }

        /* CGRAM */
        case 0x2121u: g_ppu.cgaddr = (uint16_t)(val << 1); break;
        case 0x2122u:
            if ((g_ppu.cgaddr & 1u) == 0u) {
                g_ppu.cg_latch = val;
            } else {
                uint8_t idx = (uint8_t)(g_ppu.cgaddr >> 1);
                uint16_t c = (uint16_t)(g_ppu.cg_latch | (((uint16_t)val & 0x7Fu) << 8));
                g_ppu.cgram[idx] = c;
                g_ppu.cgram565[idx] = bgr555_to_rgb565_bright(c);
            }
            g_ppu.cgaddr = (uint16_t)((g_ppu.cgaddr + 1u) & 0x1FFu);
            break;

        /* Windows & Layer enables */
        case 0x2123u: g_ppu.w12sel  = val; ppu_sync_window_flags(); break;
        case 0x2124u: g_ppu.w34sel  = val; ppu_sync_window_flags(); break;
        case 0x2125u: g_ppu.wobjsel = val; ppu_sync_window_flags(); break;
        case 0x2126u: g_ppu.wh0     = val; break;
        case 0x2127u: g_ppu.wh1     = val; break;
        case 0x2128u: g_ppu.wh2     = val; break;
        case 0x2129u: g_ppu.wh3     = val; break;
        case 0x212Au: g_ppu.wbglog  = val; ppu_sync_window_flags(); break;
        case 0x212Bu: g_ppu.wobjlog = val; ppu_sync_window_flags(); break;
        case 0x212Cu:
            g_ppu.tm = val;
            g_ppu.bg[0].above_en = (val >> 0) & 1u;
            g_ppu.bg[1].above_en = (val >> 1) & 1u;
            g_ppu.bg[2].above_en = (val >> 2) & 1u;
            g_ppu.bg[3].above_en = (val >> 3) & 1u;
            g_ppu.obj_cfg.above_en = (val >> 4) & 1u;
            break;
        case 0x212Du:
            g_ppu.ts = val;
            g_ppu.bg[0].below_en = (val >> 0) & 1u;
            g_ppu.bg[1].below_en = (val >> 1) & 1u;
            g_ppu.bg[2].below_en = (val >> 2) & 1u;
            g_ppu.bg[3].below_en = (val >> 3) & 1u;
            g_ppu.obj_cfg.below_en = (val >> 4) & 1u;
            break;
        case 0x212Eu:
            g_ppu.tmw = val;
            g_ppu.bg[0].win_above_en = (val >> 0) & 1u;
            g_ppu.bg[1].win_above_en = (val >> 1) & 1u;
            g_ppu.bg[2].win_above_en = (val >> 2) & 1u;
            g_ppu.bg[3].win_above_en = (val >> 3) & 1u;
            g_ppu.obj_cfg.win_above_en = (val >> 4) & 1u;
            break;
        case 0x212Fu:
            g_ppu.tsw = val;
            g_ppu.bg[0].win_below_en = (val >> 0) & 1u;
            g_ppu.bg[1].win_below_en = (val >> 1) & 1u;
            g_ppu.bg[2].win_below_en = (val >> 2) & 1u;
            g_ppu.bg[3].win_below_en = (val >> 3) & 1u;
            g_ppu.obj_cfg.win_below_en = (val >> 4) & 1u;
            break;

        /* Color math & Display mode */
        case 0x2130u: g_ppu.cgwsel  = val; break;
        case 0x2131u: g_ppu.cgadsub = val; break;
        case 0x2132u: {
            uint16_t intensity = val & 0x1Fu;
            if (val & 0x20u) g_ppu.fixed_color = (uint16_t)((g_ppu.fixed_color & ~0x001Fu) | intensity);
            if (val & 0x40u) g_ppu.fixed_color = (uint16_t)((g_ppu.fixed_color & ~0x03E0u) | (intensity << 5));
            if (val & 0x80u) g_ppu.fixed_color = (uint16_t)((g_ppu.fixed_color & ~0x7C00u) | (intensity << 10));
            break;
        }
        case 0x2133u:
            g_ppu.setini = val;
            g_ppu.vdisp = (val & 0x04u) ? 239u : 224u;
            break;
        default: break;
    }
}

uint8_t snes_ppu_read(uint16_t addr)
{
    uint8_t v;
    switch (addr) {
        case 0x2134u: v = (uint8_t)(g_ppu.mpy_result & 0xFF); g_ppu.ppu1_mdr = v; return v;
        case 0x2135u: v = (uint8_t)((g_ppu.mpy_result >> 8) & 0xFF); g_ppu.ppu1_mdr = v; return v;
        case 0x2136u: v = (uint8_t)((g_ppu.mpy_result >> 16) & 0xFF); g_ppu.ppu1_mdr = v; return v;
        case 0x2137u:
            if (g_cpu.wrio & 0x80u) {
                g_ppu.ophct = (uint16_t)((g_cpu.cycles >> 2) % 340);
                g_ppu.opvct = g_cpu.v_counter;
                g_ppu.stat78 |= 0x40u;
            }
            return g_cpu.mdr;
        case 0x2138u: {
            uint16_t a = g_ppu.oam_cur;
            v = (a < 512u) ? g_ppu.oam_raw[a] : g_ppu.oam_raw[512u + (a & 31u)];
            g_ppu.oam_cur = (uint16_t)((a + 1u) & 0x3FFu);
            g_ppu.ppu1_mdr = v;
            return v;
        }
        case 0x2139u:
            v = (uint8_t)(g_ppu.vram_prefetch & 0xFFu);
            if (!(g_ppu.vmain & 0x80u)) {
                g_ppu.vram_prefetch = vram_read_word(vram_remap(g_ppu.vmaddr));
                g_ppu.vmaddr = (uint16_t)(g_ppu.vmaddr + vram_step());
            }
            g_ppu.ppu1_mdr = v;
            return v;
        case 0x213Au:
            v = (uint8_t)(g_ppu.vram_prefetch >> 8);
            if (g_ppu.vmain & 0x80u) {
                g_ppu.vram_prefetch = vram_read_word(vram_remap(g_ppu.vmaddr));
                g_ppu.vmaddr = (uint16_t)(g_ppu.vmaddr + vram_step());
            }
            g_ppu.ppu1_mdr = v;
            return v;
        case 0x213Bu: {
            uint16_t c = g_ppu.cgram[g_ppu.cgaddr >> 1];
            if ((g_ppu.cgaddr & 1u) == 0u) {
                v = (uint8_t)(c & 0xFFu);
            } else {
                v = (uint8_t)((g_ppu.ppu2_mdr & 0x80u) | ((c >> 8) & 0x7Fu));
            }
            g_ppu.cgaddr = (uint16_t)((g_ppu.cgaddr + 1u) & 0x1FFu);
            g_ppu.ppu2_mdr = v;
            return v;
        }
        case 0x213Cu:
            if (!g_ppu.ophct_flip) v = (uint8_t)(g_ppu.ophct & 0xFFu);
            else                   v = (uint8_t)((g_ppu.ppu2_mdr & 0xFEu) | ((g_ppu.ophct >> 8) & 1u));
            g_ppu.ophct_flip ^= 1u;
            g_ppu.ppu2_mdr = v;
            return v;
        case 0x213Du:
            if (!g_ppu.opvct_flip) v = (uint8_t)(g_ppu.opvct & 0xFFu);
            else                   v = (uint8_t)((g_ppu.ppu2_mdr & 0xFEu) | ((g_ppu.opvct >> 8) & 1u));
            g_ppu.opvct_flip ^= 1u;
            g_ppu.ppu2_mdr = v;
            return v;
        case 0x213Eu:
            v = (uint8_t)((g_ppu.obj_time_over ? 0x80u : 0u) |
                          (g_ppu.obj_range_over ? 0x40u : 0u) |
                          (g_ppu.ppu1_mdr & 0x10u) | 0x01u);
            g_ppu.ppu1_mdr = v;
            return v;
        case 0x213Fu:
            v = (uint8_t)((g_ppu.interlace_field ? 0x80u : 0u) |
                          (g_ppu.stat78 & 0x40u) |
                          (g_ppu.ppu2_mdr & 0x20u) |
                          (g_snes.is_pal ? 0x10u : 0x00u) | 0x03u);
            g_ppu.stat78 &= (uint8_t)~0x40u;
            g_ppu.ophct_flip = 0u;
            g_ppu.opvct_flip = 0u;
            g_ppu.ppu2_mdr = v;
            return v;
        default:
            return g_cpu.mdr;
    }
}

void snes_ppu_frame_start(void)
{
    g_ppu.obj_range_over = 0u;
    g_ppu.obj_time_over  = 0u;
    g_ppu.mosaic_counter = 0u;
    g_ppu.mosaic_y       = 0u;
    g_ppu.interlace_field ^= 1u;
    g_oam_dirty = 1u;
}

void snes_ppu_vblank_start(void)
{
    if (!(g_ppu.inidisp & 0x80u)) {
        g_ppu.oam_cur = (uint16_t)(g_ppu.oam_addr << 1);
    }
}

/* ================= Smart Window Mask Builder =================
 * Returns:
 *   0 = all-0 (no pixel masked -> callers skip window checks completely!)
 *   1 = mixed (out[0..255] populated)
 *   2 = all-1 (every pixel masked -> callers skip layer completely!) */
static uint8_t build_single_win(uint32_t l, uint32_t r, uint8_t inv, uint8_t *out)
{
    if (l > r) return inv ? 2u : 0u;
    if (l == 0u && r >= 255u) return inv ? 0u : 2u;
    memset(out, inv, 256u);
    memset(out + l, inv ^ 1u, r - l + 1u);
    return 1u;
}

/* Cached-Flash fallback for complex multi-window masks (O(1) spans bypass this completely!) */
SNES_NOINLINE static uint8_t build_window_mask(uint8_t w1_en, uint8_t w1_inv,
                                           uint8_t w2_en, uint8_t w2_inv,
                                           uint8_t logic, uint8_t *out)
{
    if (!w1_en && !w2_en) return 0u;
    if (w1_en && !w2_en)  return build_single_win(g_ppu.wh0, g_ppu.wh1, w1_inv, out);
    if (!w1_en && w2_en)  return build_single_win(g_ppu.wh2, g_ppu.wh3, w2_inv, out);

    uint32_t l1 = g_ppu.wh0, r1 = g_ppu.wh1;
    uint32_t l2 = g_ppu.wh2, r2 = g_ppu.wh3;
    uint8_t any0 = 0u, any1 = 0u;

    for (uint32_t x = 0; x < 256u; x++) {
        uint8_t m1 = ((x >= l1 && x <= r1) ? 1u : 0u) ^ w1_inv;
        uint8_t m2 = ((x >= l2 && x <= r2) ? 1u : 0u) ^ w2_inv;
        uint8_t r;
        switch (logic) {
            case 0: r = m1 | m2; break;
            case 1: r = m1 & m2; break;
            case 2: r = m1 ^ m2; break;
            default: r = (m1 ^ m2) ^ 1u; break;
        }
        out[x] = r;
        any1 |= r;
        any0 |= (r ^ 1u);
    }
    if (!any1) return 0u;
    if (!any0) return 2u;
    return 1u;
}

static inline uint16_t direct_color(uint8_t pal, uint8_t idx)
{
    uint16_t r = (uint16_t)(((idx & 0x07u) << 2) | ((pal & 0x01u) << 1));
    uint16_t g = (uint16_t)(((idx & 0x38u) >> 1) | ((pal & 0x02u)));
    uint16_t b = (uint16_t)(((idx & 0xC0u) >> 3) | ((pal & 0x04u)));
    return (uint16_t)(r | (g << 5) | (b << 10));
}

static inline uint16_t fetch_tilemap(const snes_bg_t *bg, uint32_t tx, uint32_t ty)
{
    const uint16_t *v16 = (const uint16_t *)(const void *)g_vram;
    uint32_t base = bg->screen_addr;
    if (bg->screen_size & 1u) base += (tx & 32u) << 5;
    if (bg->screen_size & 2u) base += (ty & 32u) << (5 + (bg->screen_size & 1u));
    return v16[(base + ((ty & 31u) << 5) + (tx & 31u)) & 0x7FFFu];
}

/* ================= Ultra-Fast Single-Screen 4bpp / 2bpp BG Renderers =================
 * Split 4bpp / 2bpp with precomputed tm0/tm1 row pointers & derived cmp=(st & 0xF0000000u)
 * to eliminate ARM Cortex-M7 register spills in the 21,500-tile/frame hot loop! */
SNES_ITCM SNES_NOINLINE static void render_bg_fast_4bpp(const snes_bg_t *bg, uint32_t line_y,
                                                        uint32_t tag0_st, uint32_t tag1_st,
                                                        uint32_t x_start, uint32_t x_end,
                                                        uint32_t *dst_buf, bool *virgin_io,
                                                        const uint16_t *pal_tbl)
{
    const uint16_t *v16 = (const uint16_t *)(const void *)g_vram;
    uint32_t tile16     = bg->tile_size;
    uint32_t tile_shift = tile16 ? 4u : 3u;
    uint32_t tile_mask  = tile16 ? 15u : 7u;
    uint32_t sy         = line_y + bg->voffset;
    uint32_t ty         = sy >> tile_shift;
    uint32_t fine_y     = sy & tile_mask;

    uint32_t tm_y_base = bg->screen_addr + ((ty & 31u) << 5);
    if (bg->screen_size & 2u) {
        tm_y_base += (ty & 32u) << (5u + (bg->screen_size & 1u));
    }
    const uint16_t *tm0 = &v16[tm_y_base & 0x7FFFu];
    const uint16_t *tm1 = (bg->screen_size & 1u) ? &v16[(tm_y_base + 1024u) & 0x7FFFu] : tm0;

    uint32_t td_tile_base = bg->tiledata_addr >> 4;
    bool virgin = *virgin_io;
    bool wrote_any = false;
    uint32_t sx = bg->hoffset + x_start;
    uint32_t x  = x_start;

    while (x < x_end) {
        uint32_t tx     = sx >> tile_shift;
        uint32_t fine_x = sx & tile_mask;
        uint32_t px_in  = fine_x & 7u;
        uint32_t run    = 8u - px_in;
        if (x + run > x_end) run = x_end - x;

        uint16_t entry   = ((tx & 32u) ? tm1 : tm0)[tx & 31u];
        uint32_t tile_id = entry & 0x03FFu;
        uint32_t hflip   = entry & 0x4000u;
        uint32_t sub_y   = (entry & 0x8000u) ? (tile_mask - fine_y) : fine_y;
        if (__builtin_expect(tile16 != 0u, 0)) {
            uint32_t sub_x = hflip ? (tile_mask - fine_x) : fine_x;
            tile_id = (tile_id + (sub_x >> 3) + ((sub_y >> 3) << 4)) & 0x03FFu;
        }
        uint32_t tile_idx = (td_tile_base + tile_id) & 0x07FFu;
        uint8_t  meta     = g_vram_tile_meta[tile_idx];
        if (__builtin_expect(meta == 3u, 0)) meta = ppu_decode_tile_4bpp(tile_idx);

        if (meta != 1u) {
            uint32_t p01 = g_vram_4bpp[tile_idx][sub_y & 7u];
            if (p01 != 0u) {
                if (hflip) p01 = rev_nibbles32(p01);
                const uint16_t *pal = &pal_tbl[((entry >> 10) & 7u) << 4];
                uint32_t st  = (entry & 0x2000u) ? tag1_st : tag0_st;
                uint32_t *d  = &dst_buf[x];
                wrote_any    = true;

                if (run == 8u) {
                    if (virgin) {
                        if (meta == 2u) {
                            d[0] = st | pal[(p01      ) & 0xFu];
                            d[1] = st | pal[(p01 >>  4) & 0xFu];
                            d[2] = st | pal[(p01 >>  8) & 0xFu];
                            d[3] = st | pal[(p01 >> 12) & 0xFu];
                            d[4] = st | pal[(p01 >> 16) & 0xFu];
                            d[5] = st | pal[(p01 >> 20) & 0xFu];
                            d[6] = st | pal[(p01 >> 24) & 0xFu];
                            d[7] = st | pal[(p01 >> 28)       ];
                        } else {
                            uint32_t c;
                            if ((c = (p01      ) & 0xFu) != 0u) d[0] = st | pal[c];
                            if ((c = (p01 >>  4) & 0xFu) != 0u) d[1] = st | pal[c];
                            if ((c = (p01 >>  8) & 0xFu) != 0u) d[2] = st | pal[c];
                            if ((c = (p01 >> 12) & 0xFu) != 0u) d[3] = st | pal[c];
                            if ((c = (p01 >> 16) & 0xFu) != 0u) d[4] = st | pal[c];
                            if ((c = (p01 >> 20) & 0xFu) != 0u) d[5] = st | pal[c];
                            if ((c = (p01 >> 24) & 0xFu) != 0u) d[6] = st | pal[c];
                            if ((c = (p01 >> 28)       ) != 0u) d[7] = st | pal[c];
                        }
                    } else {
                        uint32_t cmp = st & 0xF0000000u;
                        if (meta == 2u) {
                            if (cmp > d[0]) d[0] = st | pal[(p01      ) & 0xFu];
                            if (cmp > d[1]) d[1] = st | pal[(p01 >>  4) & 0xFu];
                            if (cmp > d[2]) d[2] = st | pal[(p01 >>  8) & 0xFu];
                            if (cmp > d[3]) d[3] = st | pal[(p01 >> 12) & 0xFu];
                            if (cmp > d[4]) d[4] = st | pal[(p01 >> 16) & 0xFu];
                            if (cmp > d[5]) d[5] = st | pal[(p01 >> 20) & 0xFu];
                            if (cmp > d[6]) d[6] = st | pal[(p01 >> 24) & 0xFu];
                            if (cmp > d[7]) d[7] = st | pal[(p01 >> 28)       ];
                        } else {
                            uint32_t c;
                            if ((c = (p01      ) & 0xFu) != 0u && cmp > d[0]) d[0] = st | pal[c];
                            if ((c = (p01 >>  4) & 0xFu) != 0u && cmp > d[1]) d[1] = st | pal[c];
                            if ((c = (p01 >>  8) & 0xFu) != 0u && cmp > d[2]) d[2] = st | pal[c];
                            if ((c = (p01 >> 12) & 0xFu) != 0u && cmp > d[3]) d[3] = st | pal[c];
                            if ((c = (p01 >> 16) & 0xFu) != 0u && cmp > d[4]) d[4] = st | pal[c];
                            if ((c = (p01 >> 20) & 0xFu) != 0u && cmp > d[5]) d[5] = st | pal[c];
                            if ((c = (p01 >> 24) & 0xFu) != 0u && cmp > d[6]) d[6] = st | pal[c];
                            if ((c = (p01 >> 28)       ) != 0u && cmp > d[7]) d[7] = st | pal[c];
                        }
                    }
                } else {
                    uint32_t cmp = st & 0xF0000000u;
                    p01 >>= (px_in << 2);
                    for (uint32_t k = 0; k < run; k++, p01 >>= 4) {
                        uint32_t c = p01 & 0xFu;
                        if (c != 0u && (virgin || cmp > d[k])) d[k] = st | pal[c];
                    }
                }
            }
        }
        x  += run;
        sx += run;
    }

    if (wrote_any) *virgin_io = false;
}

/* Single-pass dual-screen 4bpp BG renderer when BG writes BOTH above[] and virgin below[]
 * (e.g. Gradius III Ship Select / Zelda ALttP / Contra III Mode 1 Color Math): halves tile fetches! */
SNES_ITCM SNES_NOINLINE static void render_bg_fast_4bpp_dual(const snes_bg_t *bg, uint32_t line_y,
                                                             uint32_t tag0_a, uint32_t tag1_a,
                                                             uint32_t tag0_b, uint32_t tag1_b,
                                                             bool *above_virgin_io, bool *below_virgin_io,
                                                             const uint16_t *pal_a_tbl, const uint16_t *pal_b_tbl)
{
    const uint16_t *v16 = (const uint16_t *)(const void *)g_vram;
    uint32_t sy     = line_y + bg->voffset;
    uint32_t ty     = sy >> 3;
    uint32_t fine_y = sy & 7u;

    uint32_t tm_y_base = bg->screen_addr + ((ty & 31u) << 5);
    if (bg->screen_size & 2u) {
        tm_y_base += (ty & 32u) << (5u + (bg->screen_size & 1u));
    }
    const uint16_t *tm0 = &v16[tm_y_base & 0x7FFFu];
    const uint16_t *tm1 = (bg->screen_size & 1u) ? &v16[(tm_y_base + 1024u) & 0x7FFFu] : tm0;

    uint32_t td_tile_base = bg->tiledata_addr >> 4;
    bool virgin_a = *above_virgin_io;
    bool wrote_any = false;
    uint32_t sx = bg->hoffset;
    uint32_t x  = 0u;

    while (x < 256u) {
        uint32_t tx    = sx >> 3;
        uint32_t px_in = sx & 7u;
        uint32_t run   = 8u - px_in;
        if (x + run > 256u) run = 256u - x;

        uint16_t entry    = ((tx & 32u) ? tm1 : tm0)[tx & 31u];
        uint32_t tile_idx = (td_tile_base + (entry & 0x03FFu)) & 0x07FFu;
        uint8_t  meta     = g_vram_tile_meta[tile_idx];
        if (__builtin_expect(meta == 3u, 0)) meta = ppu_decode_tile_4bpp(tile_idx);

        if (meta != 1u) {
            uint32_t sub_y = (entry & 0x8000u) ? (7u - fine_y) : fine_y;
            uint32_t p01   = g_vram_4bpp[tile_idx][sub_y];
            if (p01 != 0u) {
                if (entry & 0x4000u) p01 = rev_nibbles32(p01);
                uint32_t pofs   = ((entry >> 10) & 7u) << 4;
                const uint16_t *pa = &pal_a_tbl[pofs];
                const uint16_t *pb = &pal_b_tbl[pofs];
                bool hi_p   = (entry & 0x2000u) != 0u;
                uint32_t sta = hi_p ? tag1_a : tag0_a;
                uint32_t stb = hi_p ? tag1_b : tag0_b;
                uint32_t *da = &g_line.above[x];
                uint32_t *db = &g_line.below[x];
                wrote_any    = true;

                if (run == 8u) {
                    uint32_t cmp = virgin_a ? 0u : (sta & 0xF0000000u);
                    if (meta == 2u) {
                        uint32_t c;
                        c = (p01      ) & 0xFu; db[0] = stb | pb[c]; if (virgin_a || cmp > da[0]) da[0] = sta | pa[c];
                        c = (p01 >>  4) & 0xFu; db[1] = stb | pb[c]; if (virgin_a || cmp > da[1]) da[1] = sta | pa[c];
                        c = (p01 >>  8) & 0xFu; db[2] = stb | pb[c]; if (virgin_a || cmp > da[2]) da[2] = sta | pa[c];
                        c = (p01 >> 12) & 0xFu; db[3] = stb | pb[c]; if (virgin_a || cmp > da[3]) da[3] = sta | pa[c];
                        c = (p01 >> 16) & 0xFu; db[4] = stb | pb[c]; if (virgin_a || cmp > da[4]) da[4] = sta | pa[c];
                        c = (p01 >> 20) & 0xFu; db[5] = stb | pb[c]; if (virgin_a || cmp > da[5]) da[5] = sta | pa[c];
                        c = (p01 >> 24) & 0xFu; db[6] = stb | pb[c]; if (virgin_a || cmp > da[6]) da[6] = sta | pa[c];
                        c = (p01 >> 28)       ; db[7] = stb | pb[c]; if (virgin_a || cmp > da[7]) da[7] = sta | pa[c];
                    } else {
                        uint32_t c;
                        if ((c = (p01      ) & 0xFu) != 0u) { db[0] = stb | pb[c]; if (virgin_a || cmp > da[0]) da[0] = sta | pa[c]; }
                        if ((c = (p01 >>  4) & 0xFu) != 0u) { db[1] = stb | pb[c]; if (virgin_a || cmp > da[1]) da[1] = sta | pa[c]; }
                        if ((c = (p01 >>  8) & 0xFu) != 0u) { db[2] = stb | pb[c]; if (virgin_a || cmp > da[2]) da[2] = sta | pa[c]; }
                        if ((c = (p01 >> 12) & 0xFu) != 0u) { db[3] = stb | pb[c]; if (virgin_a || cmp > da[3]) da[3] = sta | pa[c]; }
                        if ((c = (p01 >> 16) & 0xFu) != 0u) { db[4] = stb | pb[c]; if (virgin_a || cmp > da[4]) da[4] = sta | pa[c]; }
                        if ((c = (p01 >> 20) & 0xFu) != 0u) { db[5] = stb | pb[c]; if (virgin_a || cmp > da[5]) da[5] = sta | pa[c]; }
                        if ((c = (p01 >> 24) & 0xFu) != 0u) { db[6] = stb | pb[c]; if (virgin_a || cmp > da[6]) da[6] = sta | pa[c]; }
                        if ((c = (p01 >> 28)       ) != 0u) { db[7] = stb | pb[c]; if (virgin_a || cmp > da[7]) da[7] = sta | pa[c]; }
                    }
                } else {
                    uint32_t cmp = sta & 0xF0000000u;
                    p01 >>= (px_in << 2);
                    for (uint32_t k = 0; k < run; k++, p01 >>= 4) {
                        uint32_t c = p01 & 0xFu;
                        if (c != 0u) {
                            db[k] = stb | pb[c];
                            if (virgin_a || cmp > da[k]) da[k] = sta | pa[c];
                        }
                    }
                }
            }
        }
        x  += run;
        sx += run;
    }

    if (wrote_any) {
        *above_virgin_io = false;
        *below_virgin_io = false;
    }
}

SNES_ITCM SNES_NOINLINE static void render_bg_fast_2bpp(const snes_bg_t *bg, int id, uint32_t line_y,
                                                        uint32_t tag0_st, uint32_t tag1_st,
                                                        uint32_t x_start, uint32_t x_end,
                                                        uint32_t *dst_buf, bool *virgin_io,
                                                        const uint16_t *pal_tbl)
{
    const uint16_t *v16 = (const uint16_t *)(const void *)g_vram;
    uint32_t tile16     = bg->tile_size;
    uint32_t tile_shift = tile16 ? 4u : 3u;
    uint32_t tile_mask  = tile16 ? 15u : 7u;
    uint32_t sy         = line_y + bg->voffset;
    uint32_t ty         = sy >> tile_shift;
    uint32_t fine_y     = sy & tile_mask;

    uint32_t tm_y_base = bg->screen_addr + ((ty & 31u) << 5);
    if (bg->screen_size & 2u) {
        tm_y_base += (ty & 32u) << (5u + (bg->screen_size & 1u));
    }
    const uint16_t *tm0 = &v16[tm_y_base & 0x7FFFu];
    const uint16_t *tm1 = (bg->screen_size & 1u) ? &v16[(tm_y_base + 1024u) & 0x7FFFu] : tm0;

    uint32_t td_word_base = bg->tiledata_addr;
    uint32_t pal_base_m0  = ((g_ppu.bgmode & 7u) == 0u) ? ((uint32_t)id << 5) : 0u;
    bool virgin = *virgin_io;
    bool wrote_any = false;
    uint32_t sx = bg->hoffset + x_start;
    uint32_t x  = x_start;

    while (x < x_end) {
        uint32_t tx     = sx >> tile_shift;
        uint32_t fine_x = sx & tile_mask;
        uint32_t px_in  = fine_x & 7u;
        uint32_t run    = 8u - px_in;
        if (x + run > x_end) run = x_end - x;

        uint16_t entry   = ((tx & 32u) ? tm1 : tm0)[tx & 31u];
        uint32_t tile_id = entry & 0x03FFu;
        uint32_t hflip   = entry & 0x4000u;
        uint32_t sub_y   = (entry & 0x8000u) ? (tile_mask - fine_y) : fine_y;
        if (__builtin_expect(tile16 != 0u, 0)) {
            uint32_t sub_x = hflip ? (tile_mask - fine_x) : fine_x;
            tile_id = (tile_id + (sub_x >> 3) + ((sub_y >> 3) << 4)) & 0x03FFu;
        }
        uint32_t row_w = (td_word_base + (tile_id << 3) + (sub_y & 7u)) & 0x7FFFu;
        uint16_t bp01  = v16[row_w];

        if (bp01 != 0u) {
            uint32_t p01 = g_planar_lut[bp01 & 0xFFu] | (g_planar_lut[bp01 >> 8] << 1);
            if (hflip) p01 = rev_nibbles32(p01);
            const uint16_t *pal = &pal_tbl[pal_base_m0 + (((entry >> 10) & 7u) << 2)];
            uint32_t st  = (entry & 0x2000u) ? tag1_st : tag0_st;
            uint32_t *d  = &dst_buf[x];
            wrote_any    = true;

            if (run == 8u) {
                uint32_t c;
                if (virgin) {
                    if ((c = (p01      ) & 3u) != 0u) d[0] = st | pal[c];
                    if ((c = (p01 >>  4) & 3u) != 0u) d[1] = st | pal[c];
                    if ((c = (p01 >>  8) & 3u) != 0u) d[2] = st | pal[c];
                    if ((c = (p01 >> 12) & 3u) != 0u) d[3] = st | pal[c];
                    if ((c = (p01 >> 16) & 3u) != 0u) d[4] = st | pal[c];
                    if ((c = (p01 >> 20) & 3u) != 0u) d[5] = st | pal[c];
                    if ((c = (p01 >> 24) & 3u) != 0u) d[6] = st | pal[c];
                    if ((c = (p01 >> 28) & 3u) != 0u) d[7] = st | pal[c];
                } else {
                    uint32_t cmp = st & 0xF0000000u;
                    if ((c = (p01      ) & 3u) != 0u && cmp > d[0]) d[0] = st | pal[c];
                    if ((c = (p01 >>  4) & 3u) != 0u && cmp > d[1]) d[1] = st | pal[c];
                    if ((c = (p01 >>  8) & 3u) != 0u && cmp > d[2]) d[2] = st | pal[c];
                    if ((c = (p01 >> 12) & 3u) != 0u && cmp > d[3]) d[3] = st | pal[c];
                    if ((c = (p01 >> 16) & 3u) != 0u && cmp > d[4]) d[4] = st | pal[c];
                    if ((c = (p01 >> 20) & 3u) != 0u && cmp > d[5]) d[5] = st | pal[c];
                    if ((c = (p01 >> 24) & 3u) != 0u && cmp > d[6]) d[6] = st | pal[c];
                    if ((c = (p01 >> 28) & 3u) != 0u && cmp > d[7]) d[7] = st | pal[c];
                }
            } else {
                uint32_t cmp = st & 0xF0000000u;
                p01 >>= (px_in << 2);
                for (uint32_t k = 0; k < run; k++, p01 >>= 4) {
                    uint32_t c = p01 & 3u;
                    if (c != 0u && (virgin || cmp > d[k])) d[k] = st | pal[c];
                }
            }
        }
        x  += run;
        sx += run;
    }

    if (wrote_any) *virgin_io = false;
}

static inline void render_bg_fast_single(const snes_bg_t *bg, int id, uint32_t line_y,
                                         uint8_t bpp, uint8_t prio0, uint8_t prio1,
                                         uint32_t x_start, uint32_t x_end,
                                         uint32_t *dst_buf, bool *virgin_io,
                                         const uint16_t *pal_tbl, uint32_t extra_flags)
{
    if (x_start >= x_end) return;
    uint32_t tag0_st = PPU_TAG_STORE(prio0, id) | extra_flags;
    uint32_t tag1_st = PPU_TAG_STORE(prio1, id) | extra_flags;
    if (bpp == 4u) {
        render_bg_fast_4bpp(bg, line_y, tag0_st, tag1_st, x_start, x_end, dst_buf, virgin_io, pal_tbl);
    } else {
        render_bg_fast_2bpp(bg, id, line_y, tag0_st, tag1_st, x_start, x_end, dst_buf, virgin_io, pal_tbl);
    }
}

/* ================= General Background Layer Renderer (Dual/Window/8bpp/OPT/HiRes/Mosaic) ================= */
SNES_NOINLINE static void render_bg_general(const snes_bg_t *bg, int id, uint32_t line_y, uint8_t bpp,
                              uint8_t prio0, uint8_t prio1,
                              bool do_above, bool do_below, bool win_a, bool win_b,
                              bool opt_mode, bool hires_mode, uint32_t mosaic_sz,
                              bool *above_virgin, bool *below_virgin,
                              const uint16_t *pal_tbl)
{
    const uint16_t *v16 = (const uint16_t *)(const void *)g_vram;
    uint32_t tile_shift = bg->tile_size ? 4u : 3u;
    uint32_t tile_mask  = bg->tile_size ? 15u : 7u;
    uint32_t bg_mode    = g_ppu.bgmode & 7u;
    uint32_t pal_base_m0 = (bg_mode == 0u) ? ((uint32_t)id << 5) : 0u;
    bool use_direct     = (bpp == 8u) && ((g_ppu.cgwsel & 0x01u) != 0u);
    uint32_t td_word_base = bg->tiledata_addr;
    uint32_t tile_words = (bpp == 2u) ? 8u : ((bpp == 4u) ? 16u : 32u);
    uint32_t hofs_base  = bg->hoffset;
    uint32_t vofs_base  = bg->voffset;
    uint32_t opt_bit    = (id == 0) ? 0x2000u : 0x4000u;

    uint32_t tag0_cmp = PPU_TAG_CMP(prio0), tag1_cmp = PPU_TAG_CMP(prio1);
    uint32_t tag0_st  = PPU_TAG_STORE(prio0, id), tag1_st = PPU_TAG_STORE(prio1, id);

    if (!opt_mode && !hires_mode && mosaic_sz == 1u) {
        uint32_t sy     = line_y + vofs_base;
        uint32_t ty     = sy >> tile_shift;
        uint32_t fine_y = sy & tile_mask;
        uint32_t sx     = hofs_base;
        uint32_t x      = 0u;

        while (x < 256u) {
            uint32_t tx     = sx >> tile_shift;
            uint32_t fine_x = sx & tile_mask;
            uint32_t px_in  = fine_x & 7u;
            uint32_t run    = 8u - px_in;
            if (x + run > 256u) run = 256u - x;

            uint16_t entry   = fetch_tilemap(bg, tx, ty);
            uint32_t tile_id = entry & 0x03FFu;
            uint32_t pal_num = (entry >> 10) & 7u;
            uint32_t cmp     = (entry & 0x2000u) ? tag1_cmp : tag0_cmp;
            uint32_t st      = (entry & 0x2000u) ? tag1_st  : tag0_st;
            uint32_t hflip   = entry & 0x4000u;
            uint32_t sub_y   = (entry & 0x8000u) ? (tile_mask - fine_y) : fine_y;
            if (bg->tile_size) {
                uint32_t sub_x = hflip ? (tile_mask - fine_x) : fine_x;
                tile_id = (tile_id + (sub_x >> 3) + ((sub_y >> 3) << 4)) & 0x03FFu;
            }
            uint32_t row_w = (td_word_base + tile_id * tile_words + (sub_y & 7u)) & 0x7FFFu;

            if (bpp == 4u) {
                uint32_t tile_idx = ((td_word_base >> 4) + tile_id) & 0x07FFu;
                uint8_t  meta = g_vram_tile_meta[tile_idx];
                if (__builtin_expect(meta == 3u, 0)) meta = ppu_decode_tile_4bpp(tile_idx);
                if (meta != 1u) {
                    uint32_t p01 = g_vram_4bpp[tile_idx][sub_y & 7u];
                    if (p01 != 0u) {
                        if (hflip) p01 = rev_nibbles32(p01);
                        p01 >>= (px_in << 2);
                        const uint16_t *pal = &pal_tbl[pal_num << 4];
                        for (uint32_t k = 0; k < run; k++, x++, p01 >>= 4) {
                            uint32_t c = p01 & 0xFu;
                            if (c != 0u) {
                                uint32_t px = st | pal[c];
                                if (do_above && (!win_a || !g_line.win_buf[x]) && cmp > g_line.above[x]) { g_line.above[x] = px; *above_virgin = false; }
                                if (do_below && (!win_b || !g_line.win_buf[x]) && cmp > g_line.below[x]) { g_line.below[x] = px; *below_virgin = false; }
                            }
                        }
                        sx += run;
                        continue;
                    }
                }
            } else if (bpp == 2u) {
                uint16_t bp01 = v16[row_w];
                if (bp01 != 0u) {
                    uint32_t p01 = g_planar_lut[bp01 & 0xFFu] | (g_planar_lut[bp01 >> 8] << 1);
                    if (hflip) p01 = rev_nibbles32(p01);
                    p01 >>= (px_in << 2);
                    const uint16_t *pal = &pal_tbl[pal_base_m0 + (pal_num << 2)];
                    for (uint32_t k = 0; k < run; k++, x++, p01 >>= 4) {
                        uint32_t c = p01 & 3u;
                        if (c != 0u) {
                            uint32_t px = st | pal[c];
                            if (do_above && (!win_a || !g_line.win_buf[x]) && cmp > g_line.above[x]) { g_line.above[x] = px; *above_virgin = false; }
                            if (do_below && (!win_b || !g_line.win_buf[x]) && cmp > g_line.below[x]) { g_line.below[x] = px; *below_virgin = false; }
                        }
                    }
                    sx += run;
                    continue;
                }
            } else { /* 8bpp */
                uint16_t b0 = v16[row_w], b1 = v16[(row_w + 8u) & 0x7FFFu];
                uint16_t b2 = v16[(row_w + 16u) & 0x7FFFu], b3 = v16[(row_w + 24u) & 0x7FFFu];
                if ((b0 | b1 | b2 | b3) != 0u) {
                    uint32_t lo4 = g_planar_lut[b0 & 0xFFu] | (g_planar_lut[b0 >> 8] << 1)
                                 | (g_planar_lut[b1 & 0xFFu] << 2) | (g_planar_lut[b1 >> 8] << 3);
                    uint32_t hi4 = g_planar_lut[b2 & 0xFFu] | (g_planar_lut[b2 >> 8] << 1)
                                 | (g_planar_lut[b3 & 0xFFu] << 2) | (g_planar_lut[b3 >> 8] << 3);
                    if (hflip) { lo4 = rev_nibbles32(lo4); hi4 = rev_nibbles32(hi4); }
                    lo4 >>= (px_in << 2);
                    hi4 >>= (px_in << 2);
                    for (uint32_t k = 0; k < run; k++, x++, lo4 >>= 4, hi4 >>= 4) {
                        uint32_t c = (lo4 & 0xFu) | ((hi4 & 0xFu) << 4);
                        if (c != 0u) {
                            uint16_t col = use_direct ? direct_color((uint8_t)pal_num, (uint8_t)c) : pal_tbl[c];
                            uint32_t px = st | col;
                            if (do_above && (!win_a || !g_line.win_buf[x]) && cmp > g_line.above[x]) { g_line.above[x] = px; *above_virgin = false; }
                            if (do_below && (!win_b || !g_line.win_buf[x]) && cmp > g_line.below[x]) { g_line.below[x] = px; *below_virgin = false; }
                        }
                    }
                    sx += run;
                    continue;
                }
            }
            x  += run;
            sx += run;
        }
        return;
    }

    /* Offset-per-Tile (Modes 2/4/6), Hi-Res (Modes 5/6), or Mosaic */
    const snes_bg_t *opt_bg = &g_ppu.bg[2];
    uint32_t mosaic_cnt = 0;
    uint32_t mosaic_px = 0, mosaic_cmp = 0;
    bool     mosaic_opaque = false;

    for (uint32_t x = 0; x < 256u; x++) {
        if (mosaic_sz > 1u && mosaic_cnt > 0u) {
            mosaic_cnt--;
            if (mosaic_opaque) {
                if (do_above && (!win_a || !g_line.win_buf[x]) && mosaic_cmp > g_line.above[x]) { g_line.above[x] = mosaic_px; *above_virgin = false; }
                if (do_below && (!win_b || !g_line.win_buf[x]) && mosaic_cmp > g_line.below[x]) { g_line.below[x] = mosaic_px; *below_virgin = false; }
            }
            continue;
        }

        uint32_t eff_hofs = hofs_base, eff_vofs = vofs_base;
        uint32_t x_in_hires = hires_mode ? (x << 1) : x;

        if (opt_mode) {
            uint32_t col_idx = ((x + (hofs_base & 7u)) >> 3);
            if (col_idx > 0u) {
                uint32_t opt_tx = (col_idx - 1u) + (opt_bg->hoffset >> 3);
                uint32_t opt_ty = opt_bg->voffset >> 3;
                uint16_t hval = fetch_tilemap(opt_bg, opt_tx, opt_ty);
                if (bg_mode == 4u) {
                    if (hval & opt_bit) {
                        if (hval & 0x8000u) eff_vofs = hval & 0x03FFu;
                        else                eff_hofs = (hval & 0x03F8u) | (hofs_base & 7u);
                    }
                } else {
                    uint16_t vval = fetch_tilemap(opt_bg, opt_tx, opt_ty + 1u);
                    if (hval & opt_bit) eff_hofs = (hval & 0x03F8u) | (hofs_base & 7u);
                    if (vval & opt_bit) eff_vofs = vval & 0x03FFu;
                }
            }
        }

        uint32_t sx = x_in_hires + (hires_mode ? (eff_hofs << 1) : eff_hofs);
        uint32_t sy = line_y + eff_vofs;
        uint32_t eff_w_shift = hires_mode ? 4u : tile_shift;
        uint32_t eff_w_mask  = hires_mode ? 15u : tile_mask;

        uint16_t entry   = fetch_tilemap(bg, sx >> eff_w_shift, sy >> tile_shift);
        uint32_t tile_id = entry & 0x03FFu;
        uint32_t pal_num = (entry >> 10) & 7u;
        uint32_t cmp     = (entry & 0x2000u) ? tag1_cmp : tag0_cmp;
        uint32_t st      = (entry & 0x2000u) ? tag1_st  : tag0_st;
        uint32_t sub_x   = (entry & 0x4000u) ? (eff_w_mask - (sx & eff_w_mask)) : (sx & eff_w_mask);
        uint32_t sub_y   = (entry & 0x8000u) ? (tile_mask  - (sy & tile_mask))  : (sy & tile_mask);
        if (bg->tile_size || hires_mode) {
            tile_id = (tile_id + (sub_x >> 3) + ((sub_y >> 3) << 4)) & 0x03FFu;
        }
        uint32_t row_w = (td_word_base + tile_id * tile_words + (sub_y & 7u)) & 0x7FFFu;
        uint32_t bit_shift = (sub_x & 7u) << 2;

        uint32_t cidx = 0;
        if (bpp == 2u) {
            uint16_t b0 = v16[row_w];
            cidx = ((g_planar_lut[b0 & 0xFFu] | (g_planar_lut[b0 >> 8] << 1)) >> bit_shift) & 3u;
        } else if (bpp == 4u) {
            uint16_t b0 = v16[row_w], b1 = v16[(row_w + 8u) & 0x7FFFu];
            uint32_t p = g_planar_lut[b0 & 0xFFu] | (g_planar_lut[b0 >> 8] << 1)
                       | (g_planar_lut[b1 & 0xFFu] << 2) | (g_planar_lut[b1 >> 8] << 3);
            cidx = (p >> bit_shift) & 15u;
        } else {
            uint16_t b0 = v16[row_w], b1 = v16[(row_w + 8u) & 0x7FFFu];
            uint16_t b2 = v16[(row_w + 16u) & 0x7FFFu], b3 = v16[(row_w + 24u) & 0x7FFFu];
            uint32_t lo = g_planar_lut[b0 & 0xFFu] | (g_planar_lut[b0 >> 8] << 1)
                        | (g_planar_lut[b1 & 0xFFu] << 2) | (g_planar_lut[b1 >> 8] << 3);
            uint32_t hi = g_planar_lut[b2 & 0xFFu] | (g_planar_lut[b2 >> 8] << 1)
                        | (g_planar_lut[b3 & 0xFFu] << 2) | (g_planar_lut[b3 >> 8] << 3);
            cidx = ((lo >> bit_shift) & 15u) | (((hi >> bit_shift) & 15u) << 4);
        }

        mosaic_opaque = (cidx != 0u);
        if (mosaic_opaque) {
            uint32_t cgram_i = (bpp == 2u) ? (pal_base_m0 + (pal_num << 2) + cidx)
                             : (bpp == 4u) ? ((pal_num << 4) + cidx)
                             : cidx;
            uint16_t col = use_direct ? direct_color(0, (uint8_t)cidx) : pal_tbl[cgram_i];
            mosaic_px  = st | col;
            mosaic_cmp = cmp;
            if (do_above && (!win_a || !g_line.win_buf[x]) && cmp > g_line.above[x]) { g_line.above[x] = mosaic_px; *above_virgin = false; }
            if (do_below && (!win_b || !g_line.win_buf[x]) && cmp > g_line.below[x]) { g_line.below[x] = mosaic_px; *below_virgin = false; }
        }
        mosaic_cnt = mosaic_sz - 1u;
    }
}

/* Cached-Flash fallback: build win_buf and optionally extract 1 or 2 contiguous visible spans */
SNES_NOINLINE static uint8_t ppu_extract_win_spans(const snes_bg_t *bg, bool allow_two,
                                                   uint32_t *span_l, uint32_t *span_r,
                                                   uint32_t *span2_l, uint32_t *span2_r)
{
    uint8_t ws = build_window_mask(bg->win1_en, bg->win1_inv, bg->win2_en, bg->win2_inv,
                                   bg->win_mask_logic, g_line.win_buf);
    if (ws != 1u) return ws; /* 0 = all visible, 2 = all masked */
    uint32_t x = 0u;
    while (x < 256u && g_line.win_buf[x]) x++;
    *span_l = x;
    while (x < 256u && !g_line.win_buf[x]) x++;
    *span_r = x;
    while (x < 256u && g_line.win_buf[x]) x++;
    if (x == 256u) return 3u; /* 1-span ok */
    if (!allow_two) return 1u;
    *span2_l = x;
    while (x < 256u && !g_line.win_buf[x]) x++;
    *span2_r = x;
    while (x < 256u && g_line.win_buf[x]) x++;
    return (x == 256u) ? 3u : 1u; /* 3 = 2-span ok, 1 = complex fallback */
}

/* Shared O(1) + 2-span window classifier (saves ~1 KB ITCM vs duplicating in BG & OBJ!).
 * Returns: 0=all visible, 2=all masked, 3=1/2 spans extracted, 1=per-pixel win_buf populated */
SNES_ITCM SNES_NOINLINE static uint8_t ppu_eval_win_spans(const snes_bg_t *bg, bool allow_two,
                                                          uint32_t *span_l, uint32_t *span_r,
                                                          uint32_t *span2_l, uint32_t *span2_r)
{
    *span2_l = 0u; *span2_r = 0u;
    if (bg->win1_en && bg->win2_en && bg->win1_inv && bg->win2_inv && bg->win_mask_logic == 0u) {
        uint32_t l = (g_ppu.wh0 > g_ppu.wh2) ? g_ppu.wh0 : g_ppu.wh2;
        uint32_t r = (g_ppu.wh1 < g_ppu.wh3) ? g_ppu.wh1 : g_ppu.wh3;
        if (g_ppu.wh0 > g_ppu.wh1 || g_ppu.wh2 > g_ppu.wh3 || l > r) return 2u;
        if (l == 0u && r >= 255u) return 0u;
        *span_l = l; *span_r = r + 1u;
        return 3u;
    }
    if (bg->win1_en != bg->win2_en) {
        uint32_t wl = bg->win1_en ? g_ppu.wh0 : g_ppu.wh2;
        uint32_t wr = bg->win1_en ? g_ppu.wh1 : g_ppu.wh3;
        uint8_t  wi = bg->win1_en ? bg->win1_inv : bg->win2_inv;
        if (wl > wr) return wi ? 2u : 0u;
        if (wl == 0u && wr >= 255u) return wi ? 0u : 2u;
        if (wi)        { *span_l = wl;      *span_r = wr + 1u; return 3u; }
        if (wl == 0u)  { *span_l = wr + 1u; *span_r = 256u;    return 3u; }
        if (wr >= 255u){ *span_l = 0u;      *span_r = wl;      return 3u; }
        if (allow_two) { *span_l = 0u; *span_r = wl; *span2_l = wr + 1u; *span2_r = 256u; return 3u; }
    }
    return ppu_extract_win_spans(bg, allow_two, span_l, span_r, span2_l, span2_r);
}

SNES_ITCM static void render_bg_layer(int id, uint16_t y, uint8_t bpp,
                                      uint8_t prio0, uint8_t prio1,
                                      bool opt_mode, bool hires_mode,
                                      bool need_sub, bool *above_virgin, bool *below_virgin,
                                      const uint16_t *pal_tbl, bool allow_direct_565)
{
    const snes_bg_t *bg = &g_ppu.bg[id];
    bool do_above = (bg->above_en != 0u);
    bool do_below = need_sub && (bg->below_en != 0u);
    if (!do_above && !do_below) return;

    bool win_a = do_above && bg->win_above_en && (bg->win1_en || bg->win2_en);
    bool win_b = do_below && bg->win_below_en && (bg->win1_en || bg->win2_en);
    uint32_t span_l = 0u, span_r = 256u;
    uint32_t span2_l = 0u, span2_r = 0u;
    bool span_ok = false;

    if (win_a || win_b) {
        uint8_t ws = ppu_eval_win_spans(bg, true, &span_l, &span_r, &span2_l, &span2_r);
        if (ws == 0u) {
            win_a = win_b = false;
        } else if (ws == 2u) {
            if (win_a) do_above = false;
            if (win_b) do_below = false;
            win_a = win_b = false;
            if (!do_above && !do_below) return;
        } else if (ws == 3u) {
            span_ok = true;
        }
    }

    uint32_t mosaic_sz = (bg->mosaic && (g_ppu.mosaic >> 4)) ? ((g_ppu.mosaic >> 4) + 1u) : 1u;
    uint32_t line_y    = (mosaic_sz > 1u) ? g_ppu.mosaic_y : (uint32_t)y;

    /* Ultra-fast cached tile path (dual-buffer 4bpp, single-buffer, 1-span or 2-span windows!) */
    if (!opt_mode && !hires_mode && mosaic_sz == 1u && bpp <= 4u &&
        ((!win_a && !win_b) || span_ok)) {
        if (do_above && do_below && !win_a && !win_b && bpp == 4u && *below_virgin && !bg->tile_size) {
            const uint16_t *pa = allow_direct_565 ? g_ppu.cgram565 : pal_tbl;
            uint32_t ef = allow_direct_565 ? PPU_FLAG_565 : 0u;
            uint32_t t0b = PPU_TAG_STORE(prio0, (uint32_t)id);
            uint32_t t1b = PPU_TAG_STORE(prio1, (uint32_t)id);
            render_bg_fast_4bpp_dual(bg, line_y, t0b | ef, t1b | ef, t0b, t1b,
                                     above_virgin, below_virgin, pa, pal_tbl);
            return;
        }
        if (do_above) {
            const uint16_t *pt = allow_direct_565 ? g_ppu.cgram565 : pal_tbl;
            uint32_t ef = allow_direct_565 ? PPU_FLAG_565 : 0u;
            render_bg_fast_single(bg, id, line_y, bpp, prio0, prio1,
                                  win_a ? span_l : 0u, win_a ? span_r : 256u,
                                  g_line.above, above_virgin, pt, ef);
            if (win_a && span2_r > span2_l) {
                render_bg_fast_single(bg, id, line_y, bpp, prio0, prio1,
                                      span2_l, span2_r, g_line.above, above_virgin, pt, ef);
            }
        }
        if (do_below) {
            render_bg_fast_single(bg, id, line_y, bpp, prio0, prio1,
                                  win_b ? span_l : 0u, win_b ? span_r : 256u,
                                  g_line.below, below_virgin, pal_tbl, 0u);
            if (win_b && span2_r > span2_l) {
                render_bg_fast_single(bg, id, line_y, bpp, prio0, prio1,
                                      span2_l, span2_r, g_line.below, below_virgin, pal_tbl, 0u);
            }
        }
        return;
    }

    if (span_ok && (win_a || win_b)) {
        build_window_mask(bg->win1_en, bg->win1_inv, bg->win2_en, bg->win2_inv,
                          bg->win_mask_logic, g_line.win_buf);
    }
    render_bg_general(bg, id, line_y, bpp, prio0, prio1,
                      do_above, do_below, win_a, win_b,
                      opt_mode, hires_mode, mosaic_sz,
                      above_virgin, below_virgin, pal_tbl);
}

/* ================= Mode 7 Affine Renderer (Cached AXI SRAM, Integer Fixed-Point) ================= */
static inline int32_t m7_clip13(int32_t v)
{
    return (v & 0x2000) ? (v | ~0x03FF) : (v & 0x03FF);
}

SNES_NOINLINE static void render_mode7(int id, uint16_t y, uint8_t prio0, uint8_t prio1,
                         bool need_sub, bool *above_virgin, bool *below_virgin,
                         const uint16_t *pal_tbl)
{
    const snes_bg_t *bg = &g_ppu.bg[id];
    bool do_above = (bg->above_en != 0u);
    bool do_below = need_sub && (bg->below_en != 0u);
    if (!do_above && !do_below) return;

    bool win_a = do_above && bg->win_above_en && (bg->win1_en || bg->win2_en);
    bool win_b = do_below && bg->win_below_en && (bg->win1_en || bg->win2_en);
    if (win_a || win_b) {
        uint8_t ws = build_window_mask(bg->win1_en, bg->win1_inv, bg->win2_en, bg->win2_inv,
                                       bg->win_mask_logic, g_line.win_buf);
        if (ws == 0u) { win_a = win_b = false; }
        else if (ws == 2u) {
            if (win_a) do_above = false;
            if (win_b) do_below = false;
            win_a = win_b = false;
            if (!do_above && !do_below) return;
        }
    }

    int32_t a = g_ppu.m7a, b = g_ppu.m7b, c = g_ppu.m7c, d = g_ppu.m7d;
    int32_t cx = g_ppu.m7x, cy = g_ppu.m7y;
    int32_t hofs = g_ppu.m7hofs, vofs = g_ppu.m7vofs;
    bool hflip = (g_ppu.m7sel & 0x01u) != 0u;
    bool vflip = (g_ppu.m7sel & 0x02u) != 0u;
    uint8_t repeat = (g_ppu.m7sel >> 6) & 3u;
    bool use_direct = (id == 0) && ((g_ppu.cgwsel & 0x01u) != 0u);

    int32_t ly = vflip ? (255 - (int32_t)y) : (int32_t)y;
    int32_t org_x = ((a * m7_clip13(hofs - cx)) & ~63)
                  + ((b * m7_clip13(vofs - cy)) & ~63)
                  + ((b * ly) & ~63)
                  + (cx << 8);
    int32_t org_y = ((c * m7_clip13(hofs - cx)) & ~63)
                  + ((d * m7_clip13(vofs - cy)) & ~63)
                  + ((d * ly) & ~63)
                  + (cy << 8);

    int32_t px = hflip ? (org_x + a * 255) : org_x;
    int32_t py = hflip ? (org_y + c * 255) : org_y;
    int32_t step_x = hflip ? -a : a;
    int32_t step_y = hflip ? -c : c;

    uint32_t cmp0 = PPU_TAG_CMP(prio0), cmp1 = PPU_TAG_CMP(prio1);
    uint32_t st0  = PPU_TAG_STORE(prio0, (id == 1) ? SRC_BG2 : SRC_BG1);
    uint32_t st1  = PPU_TAG_STORE(prio1, SRC_BG2);

    /* Hoisted fast-path for standard BG1 Mode 7 (Contra III Title/Stage 2/5, F-Zero, Mario Kart) */
    if (id == 0 && do_above && !do_below && !win_a && !use_direct) {
        uint32_t *ab = g_line.above;
        bool virgin = *above_virgin;
        bool wrote = false;
        if (repeat <= 1u) {
            for (uint32_t x = 0; x < 256u; x++, px += step_x, py += step_y) {
                uint32_t tx = ((uint32_t)(px >> 8)) & 1023u;
                uint32_t ty = ((uint32_t)(py >> 8)) & 1023u;
                uint8_t tile = g_vram[(((ty >> 3) << 7) | (tx >> 3)) << 1];
                uint8_t cidx = g_vram[((((uint32_t)tile << 6) | ((ty & 7u) << 3) | (tx & 7u)) << 1) + 1u];
                if (cidx != 0u && (virgin || cmp0 > ab[x])) { ab[x] = st0 | pal_tbl[cidx]; wrote = true; }
            }
            if (wrote) *above_virgin = false;
            return;
        }
        if (repeat == 2u) {
            for (uint32_t x = 0; x < 256u; x++, px += step_x, py += step_y) {
                int32_t tx = px >> 8;
                int32_t ty = py >> 8;
                if (((uint32_t)tx | (uint32_t)ty) & ~1023u) continue;
                uint8_t tile = g_vram[((((uint32_t)ty >> 3) << 7) | ((uint32_t)tx >> 3)) << 1];
                uint8_t cidx = g_vram[((((uint32_t)tile << 6) | (((uint32_t)ty & 7u) << 3) | ((uint32_t)tx & 7u)) << 1) + 1u];
                if (cidx != 0u && (virgin || cmp0 > ab[x])) { ab[x] = st0 | pal_tbl[cidx]; wrote = true; }
            }
            if (wrote) *above_virgin = false;
            return;
        }
    }

    for (uint32_t x = 0; x < 256u; x++, px += step_x, py += step_y) {
        int32_t tx = px >> 8;
        int32_t ty = py >> 8;
        uint8_t tile = 0;

        if (((uint32_t)tx | (uint32_t)ty) & ~1023u) {
            if (repeat == 3u) {
                tile = 0u;
            } else if (repeat == 2u) {
                continue;
            } else {
                tx &= 1023;
                ty &= 1023;
                tile = g_vram[(((uint32_t)(ty >> 3) << 7) | (uint32_t)(tx >> 3)) << 1];
            }
        } else {
            tile = g_vram[(((uint32_t)(ty >> 3) << 7) | (uint32_t)(tx >> 3)) << 1];
        }

        uint32_t pix_off = ((((uint32_t)tile << 6) | (((uint32_t)ty & 7u) << 3) | ((uint32_t)tx & 7u)) << 1) + 1u;
        uint8_t cidx = g_vram[pix_off & 0xFFFFu];
        if (id == 1) {
            uint32_t cmp = (cidx & 0x80u) ? cmp1 : cmp0;
            uint32_t st  = (cidx & 0x80u) ? st1  : st0;
            cidx &= 0x7Fu;
            if (cidx == 0u) continue;
            uint32_t p = st | pal_tbl[cidx];
            if (do_above && (!win_a || !g_line.win_buf[x]) && cmp > g_line.above[x]) { g_line.above[x] = p; *above_virgin = false; }
            if (do_below && (!win_b || !g_line.win_buf[x]) && cmp > g_line.below[x]) { g_line.below[x] = p; *below_virgin = false; }
        } else {
            if (cidx == 0u) continue;
            uint16_t col = use_direct ? direct_color(0, cidx) : pal_tbl[cidx];
            uint32_t p = st0 | col;
            if (do_above && (!win_a || !g_line.win_buf[x]) && cmp0 > g_line.above[x]) { g_line.above[x] = p; *above_virgin = false; }
            if (do_below && (!win_b || !g_line.win_buf[x]) && cmp0 > g_line.below[x]) { g_line.below[x] = p; *below_virgin = false; }
        }
    }
}

/* ================= Frame-Cached OAM Pre-Decoder ================= */
static void ppu_rebuild_oam_cache(void)
{
    uint32_t size_sel  = (g_ppu.objsel >> 5) & 7u;
    uint32_t first_obj = g_ppu.oam_prio ? ((g_ppu.oam_addr >> 1) & 127u) : 0u;
    uint8_t cnt = 0u;
    memset(g_oam_line_mask, 0, sizeof(g_oam_line_mask));

    for (uint32_t n = 0; n < 128u; n++) {
        uint32_t idx = (first_obj + n) & 127u;
        const uint8_t *o = &g_ppu.oam_raw[idx << 2];
        uint8_t hi = g_ppu.oam_raw[512u + (idx >> 2)];
        uint8_t shift = (uint8_t)((idx & 3u) << 1);
        int32_t sx = (int32_t)o[0] | (((hi >> shift) & 1u) ? -256 : 0);
        uint32_t sz_flag = (hi >> (shift + 1u)) & 1u;
        uint32_t w = obj_w_tbl[size_sel][sz_flag];
        uint32_t h = obj_h_tbl[size_sel][sz_flag];

        if ((sx <= -(int32_t)w || sx >= 256) && sx != -256) continue;
        /* Skip sprites parked permanently off-screen vertically (e.g. Y=240, h<=16) */
        uint32_t sy = o[1];
        if (sy >= 239u && (sy + h) <= 256u) continue;

        for (uint32_t d = 0; d < h; d++) {
            uint32_t ly = (sy + d) & 0xFFu;
            g_oam_line_mask[ly >> 5] |= 1u << (ly & 31u);
        }

        snes_oam_fast_t *dst = &g_oam_fast[cnt++];
        dst->sx      = (int16_t)sx;
        dst->y       = (uint8_t)sy;
        dst->h       = (uint8_t)h;
        dst->tile    = o[2];
        dst->attr    = o[3];
        dst->w_tiles = (uint8_t)(w >> 3);
        dst->pad     = 0u;
    }
    g_oam_fast_cnt = cnt;
    g_oam_dirty    = 0u;
}

/* ================= OAM Sprite Renderer (32 sprites / 34 tiles per line) ================= */
SNES_ITCM static void render_sprites(uint16_t y, const uint8_t prio_tbl[4],
                                     bool need_sub, const uint16_t *pal_tbl,
                                     bool allow_all_565, bool allow_nomath_565,
                                     bool sub_as_above)
{
    bool do_above = sub_as_above ? (g_ppu.obj_cfg.below_en != 0u) : (g_ppu.obj_cfg.above_en != 0u);
    bool do_below = (!sub_as_above) && need_sub && (g_ppu.obj_cfg.below_en != 0u);
    if (!do_above && !do_below) return;

    if (g_oam_dirty) ppu_rebuild_oam_cache();
    uint32_t oam_cnt = g_oam_fast_cnt;
    if (oam_cnt == 0u) return;

    uint32_t line_chk = (uint32_t)(y - 1u) & 0xFFu;
    if ((g_oam_line_mask[line_chk >> 5] & (1u << (line_chk & 31u))) == 0u) return;

    /* Pass 1: Evaluate up to 32 active sprites on scanline y & tight X-extent */
    uint8_t active_idx[32];
    uint8_t active_cnt = 0u;
    uint32_t clr_x0 = 256u, clr_x1 = 0u;

    for (uint32_t n = 0; n < oam_cnt; n++) {
        uint32_t dy = (line_chk - (uint32_t)g_oam_fast[n].y) & 0xFFu;
        if (dy >= g_oam_fast[n].h) continue;
        if (active_cnt < 32u) {
            active_idx[active_cnt++] = (uint8_t)n;
            int32_t sx0 = g_oam_fast[n].sx;
            int32_t sx1 = sx0 + ((int32_t)g_oam_fast[n].w_tiles << 3);
            if (sx0 < 0) sx0 = 0;
            if (sx1 > 256) sx1 = 256;
            if (sx0 < sx1) {
                if ((uint32_t)sx0 < clr_x0) clr_x0 = (uint32_t)sx0;
                if ((uint32_t)sx1 > clr_x1) clr_x1 = (uint32_t)sx1;
            }
        } else {
            g_ppu.obj_range_over = 1u;
            break;
        }
    }
    if (active_cnt == 0u || clr_x0 >= clr_x1) return;

    bool win_a = (!sub_as_above) && do_above && g_ppu.obj_cfg.win_above_en && (g_ppu.obj_cfg.win1_en || g_ppu.obj_cfg.win2_en);
    bool win_b = do_below && g_ppu.obj_cfg.win_below_en && (g_ppu.obj_cfg.win1_en || g_ppu.obj_cfg.win2_en);
    uint32_t wspan_l = 0u, wspan_r = 256u, wspan2_l = 0u, wspan2_r = 0u;
    bool wspan_ok = false;
    if (win_a || win_b) {
        uint8_t ws = ppu_eval_win_spans(&g_ppu.obj_cfg, false, &wspan_l, &wspan_r, &wspan2_l, &wspan2_r);
        if (ws == 0u) {
            win_a = win_b = false;
        } else if (ws == 2u) {
            if (win_a) do_above = false;
            if (win_b) do_below = false;
            win_a = win_b = false;
            if (!do_above && !do_below) return;
        } else if (ws == 3u) {
            wspan_ok = true;
        }
    }

    uint32_t base_tile = ((uint32_t)(g_ppu.objsel & 7u)) << 9;               /* 4bpp tile idx */
    uint32_t gap_tile  = (((uint32_t)((g_ppu.objsel >> 3) & 3u)) + 1u) << 8; /* 4bpp tile idx */

    uint8_t obj_px_prio[256];
    uint8_t obj_px_cidx[256];
    memset(&obj_px_cidx[clr_x0], 0, clr_x1 - clr_x0);

    uint32_t min_x = 256u, max_x = 0u;
    uint32_t tile_budget = 34u;

    /* Pass 2: First OAM entry always wins overlapping sprite pixels (hardware exact) */
    for (uint32_t k = 0; k < active_cnt; k++) {
        const snes_oam_fast_t *sp = &g_oam_fast[active_idx[k]];
        int32_t  sx       = sp->sx;
        uint32_t dy       = (line_chk - (uint32_t)sp->y) & 0xFFu;
        uint8_t  attr     = sp->attr;
        uint8_t  prio     = prio_tbl[(attr >> 4) & 3u];
        uint8_t  pal_hi   = (uint8_t)(0x80u | (((attr >> 1) & 7u) << 4));
        uint32_t hflip    = attr & 0x40u;
        uint32_t sy       = (attr & 0x80u) ? ((uint32_t)sp->h - 1u - dy) : dy;
        uint32_t ty       = (sp->tile >> 4) + (sy >> 3);
        uint32_t fine_y   = sy & 7u;
        uint32_t ntiles_x = sp->w_tiles;
        uint32_t name_t   = base_tile + ((attr & 1u) ? gap_tile : 0u);

        for (uint32_t tx_i = 0; tx_i < ntiles_x; tx_i++) {
            int32_t px0 = sx + (int32_t)(tx_i << 3);
            if (px0 <= -8 || px0 >= 256) continue;
            if (tile_budget == 0u) {
                g_ppu.obj_time_over = 1u;
                break;
            }
            tile_budget--;

            uint32_t src_tx   = hflip ? (ntiles_x - 1u - tx_i) : tx_i;
            uint32_t tile_num = (((ty & 0x0Fu) << 4) | (((sp->tile & 0x0Fu) + src_tx) & 0x0Fu));
            uint32_t tile_idx = (name_t + tile_num) & 0x07FFu;
            uint8_t  meta     = g_vram_tile_meta[tile_idx];
            if (__builtin_expect(meta == 3u, 0)) meta = ppu_decode_tile_4bpp(tile_idx);
            if (meta == 1u) continue;

            uint32_t p01 = g_vram_4bpp[tile_idx][fine_y];
            if (p01 == 0u) continue;
            if (hflip) p01 = rev_nibbles32(p01);

            if (__builtin_expect(px0 >= 0 && px0 <= 248, 1)) {
                uint32_t dx = (uint32_t)px0;
                if (dx < min_x) min_x = dx;
                if (dx + 8u > max_x) max_x = dx + 8u;
                uint8_t *oc = &obj_px_cidx[dx];
                uint8_t *op = &obj_px_prio[dx];
                uint32_t c;
                if ((c = (p01      ) & 0xFu) != 0u && oc[0] == 0u) { oc[0] = (uint8_t)(pal_hi | c); op[0] = prio; }
                if ((c = (p01 >>  4) & 0xFu) != 0u && oc[1] == 0u) { oc[1] = (uint8_t)(pal_hi | c); op[1] = prio; }
                if ((c = (p01 >>  8) & 0xFu) != 0u && oc[2] == 0u) { oc[2] = (uint8_t)(pal_hi | c); op[2] = prio; }
                if ((c = (p01 >> 12) & 0xFu) != 0u && oc[3] == 0u) { oc[3] = (uint8_t)(pal_hi | c); op[3] = prio; }
                if ((c = (p01 >> 16) & 0xFu) != 0u && oc[4] == 0u) { oc[4] = (uint8_t)(pal_hi | c); op[4] = prio; }
                if ((c = (p01 >> 20) & 0xFu) != 0u && oc[5] == 0u) { oc[5] = (uint8_t)(pal_hi | c); op[5] = prio; }
                if ((c = (p01 >> 24) & 0xFu) != 0u && oc[6] == 0u) { oc[6] = (uint8_t)(pal_hi | c); op[6] = prio; }
                if ((c = (p01 >> 28)       ) != 0u && oc[7] == 0u) { oc[7] = (uint8_t)(pal_hi | c); op[7] = prio; }
            } else {
                uint32_t bx0 = (px0 < 0) ? (uint32_t)(-px0) : 0u;
                uint32_t bx1 = (px0 + 8 > 256) ? (uint32_t)(256 - px0) : 8u;
                uint32_t dx  = (uint32_t)(px0 + (int32_t)bx0);
                if (dx < min_x) min_x = dx;
                if (dx + (bx1 - bx0) > max_x) max_x = dx + (bx1 - bx0);
                p01 >>= (bx0 << 2);
                for (uint32_t bx = bx0; bx < bx1; bx++, dx++, p01 >>= 4) {
                    uint32_t cidx = p01 & 0x0Fu;
                    if (cidx != 0u && obj_px_cidx[dx] == 0u) {
                        obj_px_cidx[dx] = (uint8_t)(pal_hi | cidx);
                        obj_px_prio[dx] = prio;
                    }
                }
            }
        }
        if (tile_budget == 0u) break;
    }

    if (min_x >= max_x) return;

    /* Pass 3: Composite winning sprite pixels only over visible [min_x..max_x) */
    if (do_above && !do_below && (!win_a || wspan_ok)) {
        uint32_t x0 = (win_a && wspan_l > min_x) ? wspan_l : min_x;
        uint32_t x1 = (win_a && wspan_r < max_x) ? wspan_r : max_x;
        uint32_t *ab = g_line.above;
        for (uint32_t x = x0; x < x1; x++) {
            uint8_t ci = obj_px_cidx[x];
            if (ci == 0u) continue;
            uint32_t p = obj_px_prio[x];
            if (PPU_TAG_CMP(p) > ab[x]) {
                bool is_math = (ci >= 0xC0u);
                uint32_t src = is_math ? SRC_OBJ : SRC_OBJ_NOMATH;
                if (allow_all_565 || (!is_math && allow_nomath_565)) {
                    ab[x] = PPU_TAG_STORE(p, src) | PPU_FLAG_565 | g_ppu.cgram565[ci];
                } else {
                    ab[x] = PPU_TAG_STORE(p, src) | pal_tbl[ci];
                }
            }
        }
    } else {
        if (wspan_ok && (win_a || win_b)) {
            build_window_mask(g_ppu.obj_cfg.win1_en, g_ppu.obj_cfg.win1_inv,
                              g_ppu.obj_cfg.win2_en, g_ppu.obj_cfg.win2_inv,
                              g_ppu.obj_cfg.win_mask_logic, g_line.win_buf);
        }
        for (uint32_t x = min_x; x < max_x; x++) {
            uint8_t ci = obj_px_cidx[x];
            if (ci == 0u) continue;
            uint32_t p   = obj_px_prio[x];
            uint32_t cmp = PPU_TAG_CMP(p);
            bool is_math = (ci >= 0xC0u);
            uint32_t src = is_math ? SRC_OBJ : SRC_OBJ_NOMATH;
            uint32_t px_a = (allow_all_565 || (!is_math && allow_nomath_565))
                            ? (PPU_TAG_STORE(p, src) | PPU_FLAG_565 | g_ppu.cgram565[ci])
                            : (PPU_TAG_STORE(p, src) | pal_tbl[ci]);
            uint32_t px_b = PPU_TAG_STORE(p, src) | pal_tbl[ci];
            if (do_above && (!win_a || !g_line.win_buf[x]) && cmp > g_line.above[x]) g_line.above[x] = px_a;
            if (do_below && (!win_b || !g_line.win_buf[x]) && cmp > g_line.below[x]) g_line.below[x] = px_b;
        }
    }
}

/* ================= Branchless SWAR RGB555 Color Math Helpers ================= */
static inline uint16_t color_add(uint16_t a, uint16_t b, bool half)
{
    if (half) {
        return (uint16_t)(((a + b) - ((a ^ b) & 0x0421u)) >> 1);
    }
    uint32_t rb = ((uint32_t)a & 0x7C1Fu) + ((uint32_t)b & 0x7C1Fu);
    uint32_t g  = ((uint32_t)a & 0x03E0u) + ((uint32_t)b & 0x03E0u);
    uint32_t c  = (rb & 0x8020u) | (g & 0x0400u);
    uint32_t sat = c - (c >> 5);
    return (uint16_t)((rb & 0x7C1Fu) | (g & 0x03E0u) | sat);
}

static inline uint16_t color_sub(uint16_t a, uint16_t b, bool half)
{
    int32_t r  = (int32_t)(a & 0x001Fu) - (int32_t)(b & 0x001Fu); if (r < 0) r = 0;
    int32_t g  = (int32_t)((a >> 5) & 0x1Fu) - (int32_t)((b >> 5) & 0x1Fu); if (g < 0) g = 0;
    int32_t bl = (int32_t)((a >> 10) & 0x1Fu) - (int32_t)((b >> 10) & 0x1Fu); if (bl < 0) bl = 0;
    if (half) { r >>= 1; g >>= 1; bl >>= 1; }
    return (uint16_t)(r | (g << 5) | (bl << 10));
}

/* ================= Branchless 32-bit Packed Uncached Framebuffer Blit ================= */
static inline uint16_t blend565(uint16_t a, uint16_t b)
{
    return (uint16_t)(((a & 0xF7DEu) >> 1) + ((b & 0xF7DEu) >> 1) + (a & b & 0x0821u));
}

static inline uint32_t pack2(uint16_t lo, uint16_t hi)
{
    return (uint32_t)lo | ((uint32_t)hi << 16);
}

/* Blit 256 RGB565 pixels (from uint16_t line565 OR low 16 bits of packed uint32_t above[])
 * using 32-bit STR writes to uncached LTDC SRAM (0 branches in inner loop!) */
#define DEFINE_BLIT_SCALED(FN_NAME, SRC_T)                                                        \
SNES_ITCM SNES_NOINLINE static void FN_NAME(uint16_t y, const SRC_T *src256)                      \
{                                                                                                 \
    if (!g_snes.fb) return;                                                                       \
    uint32_t y_off = (g_ppu.vdisp <= 224u) ? 8u : 0u;                                             \
    uint32_t dy = (uint32_t)y + y_off;                                                            \
    if (dy >= 240u) return;                                                                       \
                                                                                                  \
    uint16_t *dst = g_snes.fb + dy * g_snes.fb_stride;                                            \
    if (g_snes.fb_stride == 256u) {                                                               \
        uint32_t *d32 = (uint32_t *)(void *)dst;                                                  \
        for (int i = 0; i < 128; i++) {                                                           \
            d32[i] = pack2((uint16_t)src256[i * 2], (uint16_t)src256[i * 2 + 1]);                 \
        }                                                                                         \
        return;                                                                                   \
    }                                                                                             \
                                                                                                  \
    uint8_t mode = g_snes.scale_mode;                                                             \
    if (mode == SNES_SCALE_1_1) {                                                                 \
        uint32_t *d32 = (uint32_t *)(void *)dst;                                                  \
        for (int i = 0; i < 16; i++) d32[i] = 0u;                                                 \
        d32 += 16;                                                                                \
        for (int i = 0; i < 128; i++) {                                                           \
            d32[i] = pack2((uint16_t)src256[i * 2], (uint16_t)src256[i * 2 + 1]);                 \
        }                                                                                         \
        d32 += 128;                                                                               \
        for (int i = 0; i < 16; i++) d32[i] = 0u;                                                 \
    } else if (mode == SNES_SCALE_FULL) {                                                         \
        /* Exact 256 -> 320: 8 src px -> 10 dst px = 5 x 32-bit word writes (32 iterations) */    \
        uint32_t *d32 = (uint32_t *)(void *)dst;                                                  \
        const SRC_T *s = src256;                                                                  \
        for (int i = 0; i < 32; i++) {                                                            \
            uint16_t p0 = (uint16_t)s[0], p1 = (uint16_t)s[1];                                    \
            uint16_t p2 = (uint16_t)s[2], p3 = (uint16_t)s[3];                                    \
            uint16_t p4 = (uint16_t)s[4], p5 = (uint16_t)s[5];                                    \
            uint16_t p6 = (uint16_t)s[6], p7 = (uint16_t)s[7];                                    \
            uint16_t m1 = blend565(p1, p2);                                                       \
            uint16_t m5 = blend565(p5, p6);                                                       \
            d32[0] = pack2(p0, p1);                                                               \
            d32[1] = pack2(m1, p2);                                                               \
            d32[2] = pack2(p3, p4);                                                               \
            d32[3] = pack2(p5, m5);                                                               \
            d32[4] = pack2(p6, p7);                                                               \
            s += 8; d32 += 5;                                                                     \
        }                                                                                         \
    } else {                                                                                      \
        /* SNES_SCALE_4_3: 256 -> 304 (8px borders, exact 32 src -> 38 dst = 19 x 32-bit words) */\
        uint32_t *d32 = (uint32_t *)(void *)dst;                                                  \
        d32[0] = 0u; d32[1] = 0u; d32[2] = 0u; d32[3] = 0u;                                       \
        d32 += 4;                                                                                 \
        const SRC_T *s = src256;                                                                  \
        for (int i = 0; i < 8; i++) {                                                             \
            /* Group A: 16 src -> 19 dst (0..4, m45, 5..9, m9a, 10..14, mef, 15) */               \
            uint16_t a0  = (uint16_t)s[0],  a1  = (uint16_t)s[1];                                 \
            uint16_t a2  = (uint16_t)s[2],  a3  = (uint16_t)s[3];                                 \
            uint16_t a4  = (uint16_t)s[4],  a5  = (uint16_t)s[5];                                 \
            uint16_t a6  = (uint16_t)s[6],  a7  = (uint16_t)s[7];                                 \
            uint16_t a8  = (uint16_t)s[8],  a9  = (uint16_t)s[9];                                 \
            uint16_t a10 = (uint16_t)s[10], a11 = (uint16_t)s[11];                                \
            uint16_t a12 = (uint16_t)s[12], a13 = (uint16_t)s[13];                                \
            uint16_t a14 = (uint16_t)s[14], a15 = (uint16_t)s[15];                                \
            d32[0] = pack2(a0, a1);                                                               \
            d32[1] = pack2(a2, a3);                                                               \
            d32[2] = pack2(a4, blend565(a4, a5));                                                 \
            d32[3] = pack2(a5, a6);                                                               \
            d32[4] = pack2(a7, a8);                                                               \
            d32[5] = pack2(a9, blend565(a9, a10));                                                \
            d32[6] = pack2(a10, a11);                                                             \
            d32[7] = pack2(a12, a13);                                                             \
            d32[8] = pack2(a14, blend565(a14, a15));                                              \
            /* Group B: 16 src -> 19 dst, paired seamlessly with a15 */                           \
            uint16_t b0  = (uint16_t)s[16], b1  = (uint16_t)s[17];                                \
            uint16_t b2  = (uint16_t)s[18], b3  = (uint16_t)s[19];                                \
            uint16_t b4  = (uint16_t)s[20], b5  = (uint16_t)s[21];                                \
            uint16_t b6  = (uint16_t)s[22], b7  = (uint16_t)s[23];                                \
            uint16_t b8  = (uint16_t)s[24], b9  = (uint16_t)s[25];                                \
            uint16_t b10 = (uint16_t)s[26], b11 = (uint16_t)s[27];                                \
            uint16_t b12 = (uint16_t)s[28], b13 = (uint16_t)s[29];                                \
            uint16_t b14 = (uint16_t)s[30], b15 = (uint16_t)s[31];                                \
            d32[9]  = pack2(a15, b0);                                                             \
            d32[10] = pack2(b1, b2);                                                              \
            d32[11] = pack2(b3, b4);                                                              \
            d32[12] = pack2(blend565(b4, b5), b5);                                                \
            d32[13] = pack2(b6, b7);                                                              \
            d32[14] = pack2(b8, b9);                                                              \
            d32[15] = pack2(blend565(b9, b10), b10);                                              \
            d32[16] = pack2(b11, b12);                                                            \
            d32[17] = pack2(b13, b14);                                                            \
            d32[18] = pack2(blend565(b14, b15), b15);                                             \
            s += 32; d32 += 19;                                                                   \
        }                                                                                         \
        d32[0] = 0u; d32[1] = 0u; d32[2] = 0u; d32[3] = 0u;                                       \
    }                                                                                             \
}

DEFINE_BLIT_SCALED(blit_scanline_u32, uint32_t)
DEFINE_BLIT_SCALED(blit_scanline_u16, uint16_t)

static inline bool ppu_win_below_clear(const snes_bg_t *b)
{
    if (!b->win_below_en || (!b->win1_en && !b->win2_en)) return true;
    if (b->win1_en && !b->win2_en) {
        return (g_ppu.wh0 > g_ppu.wh1 && !b->win1_inv) ||
               (g_ppu.wh0 == 0u && g_ppu.wh1 >= 255u && b->win1_inv);
    }
    if (!b->win1_en && b->win2_en) {
        return (g_ppu.wh2 > g_ppu.wh3 && !b->win2_inv) ||
               (g_ppu.wh2 == 0u && g_ppu.wh3 >= 255u && b->win2_inv);
    }
    return false;
}

/* General Color Math + Per-Pixel Window Clipping + Arbitrary Brightness (cached Flash, saves ITCM) */
SNES_NOINLINE static void ppu_color_math_general(uint16_t *out565, bool per_px_col_win,
                                                 bool const_in_win, bool const_force_black,
                                                 bool const_allow_math, bool need_sub,
                                                 bool add_sub_en, bool is_sub, bool is_half,
                                                 uint8_t clip_mode, uint8_t prev_mode,
                                                 uint8_t math_mask, uint16_t fixed_col,
                                                 bool full_bright)
{
    const uint32_t *ab = g_line.above;
    const uint32_t *bl = g_line.below;
    /* Fast branchless path for fixed-color non-half additive glow (e.g. Contra III Stage 1 fire/fade!) */
    if (!need_sub && !is_sub && !is_half && clip_mode == 0u && math_mask == 0x3Fu &&
        per_px_col_win && (prev_mode == 1u || prev_mode == 2u)) {
        uint8_t match_win = (prev_mode == 1u) ? 1u : 0u;
        const uint8_t *wb = g_line.win_buf;
        if (full_bright) {
            for (uint32_t x = 0; x < 256u; x++) {
                uint32_t apx = ab[x];
                uint16_t mc  = (uint16_t)apx;
                uint16_t fc  = (wb[x] == match_win && ((apx >> 24) & 7u) < 6u) ? fixed_col : 0u;
                uint16_t res = color_add(mc, fc, false);
                out565[x]    = (apx & PPU_FLAG_565) ? mc : bgr555_to_rgb565_full(res);
            }
        } else {
            for (uint32_t x = 0; x < 256u; x++) {
                uint32_t apx = ab[x];
                uint16_t mc  = (uint16_t)apx;
                uint16_t fc  = (wb[x] == match_win && ((apx >> 24) & 7u) < 6u) ? fixed_col : 0u;
                uint16_t res = color_add(mc, fc, false);
                out565[x]    = (apx & PPU_FLAG_565) ? mc : bgr555_to_rgb565_bright(res);
            }
        }
        return;
    }
    for (uint32_t x = 0; x < 256u; x++) {
        uint32_t apx = ab[x];
        if (apx & PPU_FLAG_565) {
            out565[x] = (uint16_t)apx;
            continue;
        }
        uint8_t in_win   = per_px_col_win ? g_line.win_buf[x] : (uint8_t)const_in_win;
        bool force_black = per_px_col_win
                           ? ((clip_mode == 3u) || (clip_mode == 1u && !in_win) || (clip_mode == 2u && in_win))
                           : const_force_black;
        uint16_t mc      = force_black ? 0u : (uint16_t)apx;
        bool allow_math  = per_px_col_win
                           ? ((prev_mode == 0u) || (prev_mode == 1u && in_win) || (prev_mode == 2u && !in_win))
                           : const_allow_math;
        uint8_t src      = (uint8_t)((apx >> 24) & 7u);
        if (allow_math && src < 6u && (math_mask & (1u << src))) {
            uint32_t bpx = need_sub ? bl[x] : 0u;
            bool sub_valid = need_sub && (((bpx >> 24) & 7u) != SRC_BACK);
            uint16_t sc = sub_valid ? (uint16_t)bpx : fixed_col;
            bool do_half = is_half && !force_black && (!add_sub_en || sub_valid);
            mc = is_sub ? color_sub(mc, sc, do_half) : color_add(mc, sc, do_half);
        }
        out565[x] = full_bright ? bgr555_to_rgb565_full(mc) : bgr555_to_rgb565_bright(mc);
    }
}

/* ================= Main Per-Scanline Entry Point ================= */
SNES_ITCM void snes_ppu_render_scanline(uint16_t y)
{
    if (!g_snes.fb) return;
    if (y == 0 || y > g_ppu.vdisp) return;
    uint16_t line = y;

    if (g_ppu.cgram_dirty) {
        ppu_rebuild_brightness_luts();
    }

    /* Vertical mosaic tracker */
    if (line == 1u) {
        g_ppu.mosaic_y = 1u;
        g_ppu.mosaic_counter = (g_ppu.mosaic >> 4);
    } else if (g_ppu.mosaic_counter == 0u) {
        g_ppu.mosaic_y = line;
        g_ppu.mosaic_counter = (g_ppu.mosaic >> 4);
    } else {
        g_ppu.mosaic_counter--;
    }

    /* Forced blank -> solid black line */
    if (g_ppu.inidisp & 0x80u) {
        uint32_t y_off = (g_ppu.vdisp <= 224u) ? 8u : 0u;
        uint32_t dy = (uint32_t)(line - 1u) + y_off;
        if (dy < 240u) {
            memset(g_snes.fb + dy * g_snes.fb_stride, 0, g_snes.fb_stride * sizeof(uint16_t));
        }
        return;
    }

    /* Pre-evaluate Color Math & Color Window to maximize fast-path elision */
    uint8_t cgwsel    = g_ppu.cgwsel;
    uint8_t cgadsub   = g_ppu.cgadsub;
    uint8_t clip_mode = (cgwsel >> 6) & 3u;
    uint8_t prev_mode = (cgwsel >> 4) & 3u;
    bool add_sub_en   = (cgwsel & 0x02u) != 0u;
    bool is_sub       = (cgadsub & 0x80u) != 0u;
    bool is_half      = (cgadsub & 0x40u) != 0u;
    uint8_t math_mask = cgadsub & 0x3Fu;
    bool direct_col_en = (cgwsel & 0x01u) != 0u;

    /* Evaluate color window state early (0=all0, 1=mixed, 2=all1) */
    bool need_col_win = (clip_mode == 1u || clip_mode == 2u || prev_mode == 1u || prev_mode == 2u);
    uint8_t col_ws = 0u;
    if (need_col_win) {
        col_ws = build_window_mask(g_ppu.col_win1_en, g_ppu.col_win1_inv,
                                   g_ppu.col_win2_en, g_ppu.col_win2_inv,
                                   g_ppu.col_win_logic, g_line.win_buf);
    }

    bool per_px_col_win = (need_col_win && col_ws == 1u);
    bool const_in_win   = (col_ws == 2u);
    bool const_force_black = !per_px_col_win && (
        (clip_mode == 3u) ||
        (clip_mode == 1u && !const_in_win) ||
        (clip_mode == 2u &&  const_in_win));
    bool const_allow_math  = !per_px_col_win && (
        (prev_mode == 0u) ||
        (prev_mode == 1u &&  const_in_win) ||
        (prev_mode == 2u && !const_in_win));

    bool math_active = (math_mask != 0u) && (prev_mode != 3u) && (per_px_col_win || const_allow_math);
    if (math_active && !add_sub_en && !is_half && g_ppu.fixed_color == 0u) {
        math_active = false; /* Adding/subtracting 0 without half is a strict no-op */
    }
    bool need_clip = per_px_col_win ? (clip_mode == 1u || clip_mode == 2u || clip_mode == 3u) : const_force_black;
    bool need_sub  = math_active && add_sub_en && (g_ppu.ts != 0u);
    bool direct_565 = (!math_active && !need_clip && !direct_col_en);
    /* Special-case SMW/platformer backdrop sky addition: CGRAM[0]==0 + only SRC_BACK + non-half add
     * => 0 + sub_color == sub_color! Fuse into single-buffer RGB565 (0 below[], 0 color-math pass!) */
    bool backdrop_sub_565 = (!direct_565 && math_active && !per_px_col_win && !need_clip &&
                             !direct_col_en && !is_sub && !is_half &&
                             math_mask == (1u << SRC_BACK) && g_ppu.cgram[0] == 0u);

    uint8_t mode = g_ppu.bgmode & 7u;
    bool bg3_hi  = (g_ppu.bgmode & 0x08u) != 0u;

    int fused_sub_id = -1;
    bool fused_m1_bg3_main = false;
    if (backdrop_sub_565 && need_sub && mode == 1u) {
        uint8_t tsl = g_ppu.ts & 0x1Fu;
        bool mos_on = (g_ppu.mosaic >> 4) != 0u;
        if (tsl == 0x01u || tsl == 0x02u || tsl == 0x04u) {
            int sid = (tsl == 0x01u) ? 0 : ((tsl == 0x02u) ? 1 : 2);
            if (ppu_win_below_clear(&g_ppu.bg[sid]) && !(mos_on && g_ppu.bg[sid].mosaic)) {
                fused_sub_id = sid;
            }
        } else if (g_ppu.tm == 0x04u) {
            /* SMW Overworld Map: tm=BG3 only, ts=BG1+BG2+OBJ -> draw sub at prio 1..12, BG3 main at 13/14! */
            bool ok = true;
            if ((tsl & 1u) && (!ppu_win_below_clear(&g_ppu.bg[0]) || (mos_on && g_ppu.bg[0].mosaic))) ok = false;
            if ((tsl & 2u) && (!ppu_win_below_clear(&g_ppu.bg[1]) || (mos_on && g_ppu.bg[1].mosaic))) ok = false;
            if ((tsl & 4u) && (!ppu_win_below_clear(&g_ppu.bg[2]) || (mos_on && g_ppu.bg[2].mosaic))) ok = false;
            if ((tsl & 0x10u) && !ppu_win_below_clear(&g_ppu.obj_cfg)) ok = false;
            fused_m1_bg3_main = ok;
        }
    }
    bool fused_single_565 = (backdrop_sub_565 && !need_sub) || (fused_sub_id >= 0) || fused_m1_bg3_main;
    if (fused_single_565) {
        need_sub = false;
    }

    const uint16_t *pal_tbl = (direct_565 || backdrop_sub_565) ? g_ppu.cgram565 : g_ppu.cgram;

    /* Any BG/OBJ/Backdrop layer exempt from color math & clipping emits pre-scaled RGB565 directly! */
    uint8_t exempt_565 = (!need_clip && !direct_col_en) ? (uint8_t)(~math_mask) : 0u;
    bool back_565 = (!direct_565 && !fused_single_565 && !backdrop_sub_565 &&
                     ((exempt_565 & (1u << SRC_BACK)) != 0u));

    /* Clear packed 32-bit main scanline (and sub scanline ONLY if needed!) */
    uint16_t back_col = fused_single_565 ? bgr555_to_rgb565_bright(g_ppu.fixed_color)
                                         : (back_565 ? g_ppu.cgram565[0] : pal_tbl[0]);
    uint32_t back_px  = PPU_TAG_STORE(0u, SRC_BACK) | (back_565 ? PPU_FLAG_565 : 0u) | back_col;
    uint32_t *ab = g_line.above;
    for (uint32_t x = 0; x < 256u; x += 4u) {
        ab[x] = back_px; ab[x + 1u] = back_px; ab[x + 2u] = back_px; ab[x + 3u] = back_px;
    }
    /* Mode 1 BG1-only Color Math (e.g. Gradius III): defer subscreen clear & promote
     * scanlines where BG1 writes 0 pixels straight to direct_565 (skips subscreen + color math!) */
    bool defer_bg1_math = (!direct_565 && !fused_single_565 && !backdrop_sub_565 &&
                           mode == 1u && math_active && math_mask == 0x01u &&
                           !need_clip && !direct_col_en && !g_ppu.bg[0].below_en);
    if (need_sub && !defer_bg1_math) {
        uint16_t fcol = backdrop_sub_565 ? bgr555_to_rgb565_bright(g_ppu.fixed_color) : g_ppu.fixed_color;
        uint32_t fixed_px = PPU_TAG_STORE(0u, SRC_BACK) | fcol;
        uint32_t *bl = g_line.below;
        for (uint32_t x = 0; x < 256u; x += 4u) {
            bl[x] = fixed_px; bl[x + 1u] = fixed_px; bl[x + 2u] = fixed_px; bl[x + 3u] = fixed_px;
        }
    }

    bool above_virgin = true;
    bool below_virgin = true;
    bool spr_all_565    = direct_565 || fused_single_565 || ((exempt_565 & (1u << SRC_OBJ)) != 0u);
    bool spr_nomath_565 = (!need_clip && !direct_col_en);

    switch (mode) {
        case 0: {
            static const uint8_t obj_p[4] = { 3, 6, 9, 12 };
            render_bg_layer(0, line, 2, 8, 11, false, false, need_sub, &above_virgin, &below_virgin, pal_tbl, (exempt_565 & 1u) != 0u);
            render_bg_layer(1, line, 2, 7, 10, false, false, need_sub, &above_virgin, &below_virgin, pal_tbl, (exempt_565 & 2u) != 0u);
            render_bg_layer(2, line, 2, 2,  5, false, false, need_sub, &above_virgin, &below_virgin, pal_tbl, (exempt_565 & 4u) != 0u);
            render_bg_layer(3, line, 2, 1,  4, false, false, need_sub, &above_virgin, &below_virgin, pal_tbl, (exempt_565 & 8u) != 0u);
            render_sprites(line, obj_p, need_sub, pal_tbl, spr_all_565, spr_nomath_565, false);
            break;
        }
        case 1: {
            /* Hardware-exact S-PPU Mode 1 priorities (verified 1:1 against bsnes):
             *   bg3_hi=0: BG3_0(1)<OBJ0(2)<BG3_1(3)<OBJ1(4)<BG2_0(5)<BG1_0(6)<OBJ2(7)<BG2_1(8)<BG1_1(9)<OBJ3(10)
             *   bg3_hi=1: BG3_0(1)<OBJ0(2)<OBJ1(3)<BG2_0(4)<BG1_0(5)<OBJ2(6)<BG2_1(7)<BG1_1(8)<OBJ3(9)<BG3_1(10) */
            static const uint8_t m1_obj_p[2][4] = {
                { 2, 4, 7, 10 }, /* bg3_hi == 0 */
                { 2, 3, 6,  9 }, /* bg3_hi == 1 */
            };
            uint8_t hi = bg3_hi ? 1u : 0u;
            if (fused_sub_id >= 0) {
                /* Fused single-buffer SMW Mode 1: subscreen BG at prio 1/2, main layers at prio +2 (3..12).
                 * Since BG1 main min prio (7/8) > subscreen max prio (2), BG1 ALSO gets the 0-read virgin path! */
                static const uint8_t m1_obj_pf[2][4] = {
                    { 4, 6, 9, 12 }, /* bg3_hi == 0 */
                    { 4, 5, 8, 11 }, /* bg3_hi == 1 */
                };
                render_bg_fast_single(&g_ppu.bg[fused_sub_id], fused_sub_id, line,
                                      (fused_sub_id == 2) ? 2u : 4u, 1u, 2u,
                                      0u, 256u, g_line.above, &above_virgin, g_ppu.cgram565, 0u);
                bool bg1_virgin = true;
                render_bg_layer(0, line, 4, (uint8_t)(8u - hi), (uint8_t)(11u - hi), false, false, false, &bg1_virgin, &below_virgin, g_ppu.cgram565, true);
                if (!bg1_virgin) above_virgin = false;
                render_bg_layer(1, line, 4, (uint8_t)(7u - hi), (uint8_t)(10u - hi), false, false, false, &above_virgin, &below_virgin, g_ppu.cgram565, true);
                render_bg_layer(2, line, 2, 3u, bg3_hi ? 12u : 5u, false, false, false, &above_virgin, &below_virgin, g_ppu.cgram565, true);
                render_sprites(line, m1_obj_pf[hi], false, g_ppu.cgram565, true, true, false);
            } else if (fused_m1_bg3_main) {
                /* Fused SMW Overworld Map: subscreen BG1/BG2/BG3/OBJ at prio 1..10, main BG3 at 13/14! */
                if (g_ppu.ts & 1u) render_bg_fast_4bpp(&g_ppu.bg[0], line, PPU_TAG_STORE(6u - hi, SRC_BG1), PPU_TAG_STORE(9u - hi, SRC_BG1), 0u, 256u, g_line.above, &above_virgin, g_ppu.cgram565);
                if (g_ppu.ts & 2u) render_bg_fast_4bpp(&g_ppu.bg[1], line, PPU_TAG_STORE(5u - hi, SRC_BG2), PPU_TAG_STORE(8u - hi, SRC_BG2), 0u, 256u, g_line.above, &above_virgin, g_ppu.cgram565);
                if (g_ppu.ts & 4u) render_bg_fast_2bpp(&g_ppu.bg[2], 2, line, PPU_TAG_STORE(1u, SRC_BG3), PPU_TAG_STORE(bg3_hi ? 10u : 3u, SRC_BG3), 0u, 256u, g_line.above, &above_virgin, g_ppu.cgram565);
                if (g_ppu.ts & 0x10u) render_sprites(line, m1_obj_p[hi], false, g_ppu.cgram565, true, true, true);
                bool bg3_virgin = true;
                render_bg_layer(2, line, 2, 13u, 14u, false, false, false, &bg3_virgin, &below_virgin, g_ppu.cgram565, true);
            } else {
                render_bg_layer(0, line, 4, (uint8_t)(6u - hi), (uint8_t)(9u - hi), false, false, need_sub && !defer_bg1_math,
                                &above_virgin, &below_virgin, pal_tbl, (exempt_565 & 1u) != 0u);
                if (defer_bg1_math) {
                    if (above_virgin) {
                        need_sub   = false;
                        direct_565 = true;
                        pal_tbl    = g_ppu.cgram565;
                    } else if (need_sub) {
                        uint32_t fixed_px = PPU_TAG_STORE(0u, SRC_BACK) | g_ppu.fixed_color;
                        uint32_t *bl = g_line.below;
                        for (uint32_t x = 0; x < 256u; x += 4u) {
                            bl[x] = fixed_px; bl[x + 1u] = fixed_px; bl[x + 2u] = fixed_px; bl[x + 3u] = fixed_px;
                        }
                    }
                }
                render_bg_layer(1, line, 4, (uint8_t)(5u - hi), (uint8_t)(8u - hi), false, false, need_sub, &above_virgin, &below_virgin, pal_tbl, (exempt_565 & 2u) != 0u);
                render_bg_layer(2, line, 2, 1u, bg3_hi ? 10u : 3u, false, false, need_sub, &above_virgin, &below_virgin, pal_tbl, (exempt_565 & 4u) != 0u);
                render_sprites(line, m1_obj_p[hi], need_sub, pal_tbl, spr_all_565, spr_nomath_565, false);
            }
            break;
        }
        case 2: {
            static const uint8_t obj_p[4] = { 2, 4, 6, 8 };
            render_bg_layer(0, line, 4, 3, 7, true, false, need_sub, &above_virgin, &below_virgin, pal_tbl, false);
            render_bg_layer(1, line, 4, 1, 5, true, false, need_sub, &above_virgin, &below_virgin, pal_tbl, false);
            render_sprites(line, obj_p, need_sub, pal_tbl, spr_all_565, spr_nomath_565, false);
            break;
        }
        case 3: {
            static const uint8_t obj_p[4] = { 2, 4, 6, 8 };
            render_bg_layer(0, line, 8, 3, 7, false, false, need_sub, &above_virgin, &below_virgin, pal_tbl, false);
            render_bg_layer(1, line, 4, 1, 5, false, false, need_sub, &above_virgin, &below_virgin, pal_tbl, (exempt_565 & 2u) != 0u);
            render_sprites(line, obj_p, need_sub, pal_tbl, spr_all_565, spr_nomath_565, false);
            break;
        }
        case 4: {
            static const uint8_t obj_p[4] = { 2, 4, 6, 8 };
            render_bg_layer(0, line, 8, 3, 7, true, false, need_sub, &above_virgin, &below_virgin, pal_tbl, false);
            render_bg_layer(1, line, 2, 1, 5, true, false, need_sub, &above_virgin, &below_virgin, pal_tbl, false);
            render_sprites(line, obj_p, need_sub, pal_tbl, spr_all_565, spr_nomath_565, false);
            break;
        }
        case 5: {
            static const uint8_t obj_p[4] = { 2, 4, 6, 8 };
            render_bg_layer(0, line, 4, 3, 7, false, true, need_sub, &above_virgin, &below_virgin, pal_tbl, false);
            render_bg_layer(1, line, 2, 1, 5, false, true, need_sub, &above_virgin, &below_virgin, pal_tbl, false);
            render_sprites(line, obj_p, need_sub, pal_tbl, spr_all_565, spr_nomath_565, false);
            break;
        }
        case 6: {
            static const uint8_t obj_p[4] = { 2, 4, 6, 8 };
            render_bg_layer(0, line, 4, 3, 7, true, true, need_sub, &above_virgin, &below_virgin, pal_tbl, false);
            render_sprites(line, obj_p, need_sub, pal_tbl, spr_all_565, spr_nomath_565, false);
            break;
        }
        case 7: {
            static const uint8_t obj_p[4] = { 2, 4, 6, 8 };
            render_mode7(0, line, 3, 3, need_sub, &above_virgin, &below_virgin, pal_tbl);
            if (g_ppu.setini & 0x40u) {
                render_mode7(1, line, 1, 5, need_sub, &above_virgin, &below_virgin, pal_tbl);
            }
            render_sprites(line, obj_p, need_sub, pal_tbl, spr_all_565, spr_nomath_565, false);
            break;
        }
    }

    /* Fast path 1: already RGB565 in g_line.above[] (direct OR fused SMW backdrop!) -> blit directly! */
    if (direct_565 || fused_single_565) {
        blit_scanline_u32((uint16_t)(line - 1u), g_line.above);
        return;
    }

    /* Fast path 2: SMW-style backdrop-only non-half add onto black CGRAM[0] -> pure RGB565 select! */
    if (backdrop_sub_565) {
        uint16_t *out565 = g_line.line565;
        if (need_sub) {
            const uint32_t *bl = g_line.below;
            for (uint32_t x = 0; x < 256u; x++) {
                uint32_t apx = ab[x];
                out565[x] = (apx >= 0x10000000u) ? (uint16_t)apx : (uint16_t)bl[x];
            }
        } else {
            uint16_t f565 = bgr555_to_rgb565_bright(g_ppu.fixed_color);
            for (uint32_t x = 0; x < 256u; x++) {
                uint32_t apx = ab[x];
                out565[x] = (apx >= 0x10000000u) ? (uint16_t)apx : f565;
            }
        }
        blit_scanline_u16((uint16_t)(line - 1u), out565);
        return;
    }

    /* Rebuild color window if layers overwrote g_line.win_buf */
    if (per_px_col_win) {
        build_window_mask(g_ppu.col_win1_en, g_ppu.col_win1_inv,
                          g_ppu.col_win2_en, g_ppu.col_win2_inv,
                          g_ppu.col_win_logic, g_line.win_buf);
    }

    uint16_t fixed_col = g_ppu.fixed_color;
    bool full_bright   = ((g_ppu.inidisp & 0x0Fu) == 0x0Fu);
    uint16_t *out565   = g_line.line565;
    const uint32_t *bl = g_line.below;

    if (!per_px_col_win && !const_force_black && full_bright) {
        bool all_exempt_565 = (mode <= 1u) && (g_ppu.mosaic == 0u) &&
                              !g_ppu.bg[0].win_above_en && !g_ppu.bg[1].win_above_en &&
                              !g_ppu.bg[2].win_above_en && !g_ppu.bg[3].win_above_en;
        if (all_exempt_565 && math_active && need_sub && !is_sub && add_sub_en && fixed_col == 0u) {
            /* 100% branchless Color Math (eliminates 50/50 branch misprediction storm on Gradius III / Zelda!) */
            if (is_half) {
                for (uint32_t x = 0; x < 256u; x++) {
                    uint32_t apx = ab[x];
                    uint32_t bpx = bl[x];
                    uint16_t mc  = (uint16_t)apx;
                    /* sub_valid iff bpx >= 0x10000000u; half_add(mc, mc) == mc identically! */
                    uint16_t sc  = (bpx >= 0x10000000u) ? (uint16_t)bpx : mc;
                    uint16_t res = (uint16_t)(((mc + sc) - ((mc ^ sc) & 0x0421u)) >> 1);
                    out565[x]    = (apx & PPU_FLAG_565) ? mc : bgr555_to_rgb565_full(res);
                }
            } else {
                for (uint32_t x = 0; x < 256u; x++) {
                    uint32_t apx = ab[x];
                    uint32_t bpx = bl[x];
                    uint16_t mc  = (uint16_t)apx;
                    uint16_t sc  = (bpx >= 0x10000000u) ? (uint16_t)bpx : 0u;
                    uint16_t res = color_add(mc, sc, false);
                    out565[x]    = (apx & PPU_FLAG_565) ? mc : bgr555_to_rgb565_full(res);
                }
            }
        } else {
            /* Ultra-fast Color Math path (no per-pixel windowing, full brightness: SMW/Zelda/Castlevania!) */
            for (uint32_t x = 0; x < 256u; x++) {
                uint32_t apx = ab[x];
                if (apx & PPU_FLAG_565) {
                    out565[x] = (uint16_t)apx;
                    continue;
                }
                uint16_t mc  = (uint16_t)apx;
                uint8_t  src = (uint8_t)((apx >> 24) & 7u);
                if (math_active && (math_mask & (1u << src))) {
                    uint32_t bpx = need_sub ? bl[x] : 0u;
                    bool sub_valid = need_sub && (((bpx >> 24) & 7u) != SRC_BACK);
                    uint16_t sc = sub_valid ? (uint16_t)bpx : fixed_col;
                    bool do_half = is_half && (!add_sub_en || sub_valid);
                    mc = is_sub ? color_sub(mc, sc, do_half) : color_add(mc, sc, do_half);
                }
                out565[x] = bgr555_to_rgb565_full(mc);
            }
        }
    } else {
        ppu_color_math_general(out565, per_px_col_win, const_in_win, const_force_black,
                               const_allow_math, need_sub, add_sub_en, is_sub, is_half,
                               clip_mode, prev_mode, math_mask, fixed_col, full_bright);
    }

    blit_scanline_u16((uint16_t)(line - 1u), out565);
}
