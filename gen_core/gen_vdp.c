/*
 * gen_vdp.c — Sega Genesis / Mega Drive YM7101 VDP Core & High-Speed Scanline Renderer
 *
 * Distilled from PicoDrive's videoport.c & draw.c architecture, tuned for STM32H7B0:
 *   - 0-wait DTCM scanline buffer (336 B), HighCacheA/B (672 B), HighPal[256] (512 B),
 *     SAT cache (1 KB), and per-line sprite lists (5.2 KB).
 *   - Full H40 (320x224 native 1:1) & H32 (256x224 1:1 or 5:4 bilinear), V28/V30.
 *   - Full 2-bit Shadow & Highlight (incl. S/H operator sprites & color-14 quirk).
 *   - Window H/V split (left & right), all 4 H-scroll modes, 2-cell V-scroll, Interlace Mode 2.
 *   - Accurate sprite priority masking, X==0 sprite masking, dot/sprite overflow & collision.
 *   - Blocking 68K DMA (128 KB wrap + cycle stall), DMA Fill, DMA Copy (len==0 -> 0x10000).
 *   - Mid-frame lazy scanline catch-up with no-op write filtering.
 */

#include "gen_internal.h"

/* ================= Hot DTCM Scanline Scratch (1,008 B) ================= */
static GEN_DTCM uint8_t  s_high_col[8 + 320 + 8];
static GEN_DTCM uint32_t s_high_cache_a[84];
static GEN_DTCM uint32_t s_high_cache_b[84];

/* Authentic YM7101 non-linear 3-bit RGB DAC tables (Normal, Shadow, Highlight) */
static const uint8_t k_dac_norm[8] = {   0,  52,  87, 116, 144, 172, 206, 255 };
static const uint8_t k_dac_sh[8]   = {   0,  29,  52,  70,  87, 101, 116, 130 };
static const uint8_t k_dac_hi[8]   = { 130, 144, 158, 172, 187, 206, 228, 255 };

static inline uint16_t pack_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((uint16_t)(r >> 3) << 11) |
                      ((uint16_t)(g >> 2) << 5)  |
                      ((uint16_t)(b >> 3)));
}

static inline int vdp_active_lines(void)
{
    return (g_gen.is_pal && (g_vdp.reg[1] & 0x08u)) ? 240 : 224;
}

static inline int vdp_sync_line_before_write(void)
{
    uint32_t cyc = gen_m68k_cycles_now();
    int line = (int)(cyc / GEN_M68K_CYCLES_LINE);
    uint32_t line_cyc = cyc % GEN_M68K_CYCLES_LINE;
    /* Writes during HBlank (cycles 0..111, e.g. H-Int raster handlers) apply to the
     * current scanline, so only flush up to (line - 1)! */
    if (line_cyc < 112u) line--;
    int act = vdp_active_lines();
    if (line >= act) line = act - 1;
    return line;
}

/* ================= Palette Rebuild ================= */
void gen_vdp_rebuild_palette(void)
{
    for (int i = 0; i < 64; i++) {
        uint16_t c = g_vdp.cram[i];
        uint8_t r = (uint8_t)((c >> 1) & 7u);
        uint8_t g = (uint8_t)((c >> 5) & 7u);
        uint8_t b = (uint8_t)((c >> 9) & 7u);

        uint16_t norm = pack_rgb565(k_dac_norm[r], k_dac_norm[g], k_dac_norm[b]);
        uint16_t hi   = pack_rgb565(k_dac_hi[r],   k_dac_hi[g],   k_dac_hi[b]);
        uint16_t sh   = pack_rgb565(k_dac_sh[r],   k_dac_sh[g],   k_dac_sh[b]);

        g_vdp.high_pal[i]       = norm; /* 00: Normal */
        g_vdp.high_pal[i + 64]  = hi;   /* 01: Highlight */
        g_vdp.high_pal[i + 128] = sh;   /* 10: Shadow */
        g_vdp.high_pal[i + 192] = norm; /* 11: Highlight + Shadow = Normal */
    }
    g_vdp.dirty &= (uint8_t)~VDP_DIRTY_PAL;
}

/* ================= SAT Cache & Per-Line Sprite Parser ================= */
static inline uint32_t vdp_sat_base_bytes(void)
{
    if (g_vdp.reg[12] & 1u) {
        return (uint32_t)(g_vdp.reg[5] & 0x7Eu) << 9; /* H40: 1 KB aligned */
    }
    return (uint32_t)(g_vdp.reg[5] & 0x7Fu) << 9;     /* H32: 512 B aligned */
}

void gen_vdp_rebuild_sat_cache(void)
{
    uint32_t base = vdp_sat_base_bytes();
    uint32_t size = (g_vdp.reg[12] & 1u) ? 640u : 512u; /* 80 or 64 sprites * 8 B */
    memcpy(g_vdp.sat_cache, g_gen_vram + base, size);
    g_vdp.dirty |= VDP_DIRTY_SPRITES;
}

static void vdp_parse_sprites(void)
{
    const uint16_t *vram16 = (const uint16_t *)g_gen_vram;
    const uint32_t sat_w = vdp_sat_base_bytes() >> 1;
    const bool h40       = (g_vdp.reg[12] & 1u) != 0u;
    const bool interlace2 = (g_vdp.reg[12] & 6u) == 6u;
    const int  max_spr   = h40 ? 80 : 64;
    const int  max_line  = h40 ? 20 : 16;
    const int  max_dots  = h40 ? 320 : 256;
    const int  act_lines = vdp_active_lines();

    for (int y = 0; y < act_lines; y++) {
        g_vdp.line_spr[y][0] = 0u;
        g_vdp.line_spr[y][1] = 0u;
    }

    uint16_t line_dots[240];
    uint8_t  line_has_nonzero_x[240];
    uint8_t  line_masked[240];
    memset(line_dots, 0, sizeof(line_dots));
    memset(line_has_nonzero_x, 0, sizeof(line_has_nonzero_x));
    memset(line_masked, 0, sizeof(line_masked));

    int idx = 0;
    int count = 0;
    for (int i = 0; i < max_spr; i++) {
        uint32_t sw = sat_w + (uint32_t)(idx << 2);
        uint16_t w0 = g_vdp.sat_cache[(idx << 2) + 0];
        uint16_t w1 = g_vdp.sat_cache[(idx << 2) + 1];
        uint16_t w2 = vram16[(sw + 2u) & 0x7FFFu];
        uint16_t w3 = vram16[(sw + 3u) & 0x7FFFu];

        int sy = interlace2 ? ((int)(w0 & 0x3FFu) - 256) : ((int)(w0 & 0x1FFu) - 128);
        int sh_tiles = (int)((w1 >> 8) & 3u) + 1;
        int sw_tiles = (int)((w1 >> 10) & 3u) + 1;
        int link     = (int)(w1 & 0x7Fu);
        int sx       = (int)(w3 & 0x1FFu) - 128;
        int sh_px    = interlace2 ? (sh_tiles * 16) : (sh_tiles * 8);

        g_vdp.spr_y[count]    = (int16_t)sy;
        g_vdp.spr_x[count]    = (int16_t)sx;
        g_vdp.spr_attr[count] = w2;
        g_vdp.spr_w[count]    = (uint8_t)sw_tiles;
        g_vdp.spr_h[count]    = (uint8_t)sh_px;
        g_vdp.spr_x_lo[count] = (uint8_t)((w3 & 0x1FFu) == 0u ? 1u : 0u);

        int y0 = sy;
        int y1 = sy + sh_px;
        if (y0 < 0) y0 = 0;
        if (y1 > act_lines) y1 = act_lines;

        bool is_hi = (w2 & 0x8000u) != 0u;
        bool is_op = ((w2 & 0x6000u) == 0x6000u); /* Palette 3 may have S/H operators */

        for (int y = y0; y < y1; y++) {
            uint8_t *ls = g_vdp.line_spr[y];
            uint8_t cnt = ls[1];
            if (cnt >= max_line) {
                ls[0] |= SPRL_TILE_OVFL;
                continue;
            }
            if (line_masked[y]) continue;

            if ((w3 & 0x1FFu) == 0u) {
                /* X==0 sprite masks subsequent sprites if a non-zero X sprite appeared
                 * earlier on this line, or if dot overflow occurred on previous line */
                if (line_has_nonzero_x[y] || (y > 0 && (g_vdp.line_spr[y - 1][0] & SPRL_TILE_OVFL))) {
                    line_masked[y] = 1u;
                    continue;
                }
            } else {
                line_has_nonzero_x[y] = 1u;
            }

            line_dots[y] = (uint16_t)(line_dots[y] + sw_tiles * 8);
            if (line_dots[y] > max_dots) {
                ls[0] |= SPRL_TILE_OVFL;
            }

            if ((w3 & 0x1FFu) != 0u && sx > -(sw_tiles * 8) && sx < max_dots) {
                ls[2 + cnt] = (uint8_t)count;
                ls[1] = (uint8_t)(cnt + 1u);
                if (is_hi) {
                    ls[0] |= SPRL_HAVE_HI;
                } else {
                    ls[0] |= SPRL_HAVE_LO;
                    if (ls[0] & SPRL_HAVE_HI) {
                        /* Actually low after hi doesn't need AS, low BEFORE hi does! */
                    }
                }
                if (is_hi && (ls[0] & SPRL_HAVE_LO)) {
                    ls[0] |= SPRL_LO_ABOVE_HI;
                }
                if (is_op) ls[0] |= SPRL_MAY_HAVE_OP;
            }
        }

        count++;
        if (link == 0 || link >= max_spr) break;
        idx = link;
    }

    g_vdp.spr_count = (uint8_t)count;
    g_vdp.dirty &= (uint8_t)~VDP_DIRTY_SPRITES;
}

/* ================= ITCM Tile & Plane Drawing Primitives ================= */
static inline void draw_tile_norm(uint8_t *pd, uint32_t pack, uint8_t pal)
{
    uint32_t t;
    t = (pack >> 12) & 0xFu; if (t) pd[0] = (uint8_t)(pal | t);
    t = (pack >>  8) & 0xFu; if (t) pd[1] = (uint8_t)(pal | t);
    t = (pack >>  4) & 0xFu; if (t) pd[2] = (uint8_t)(pal | t);
    t = (pack      ) & 0xFu; if (t) pd[3] = (uint8_t)(pal | t);
    t = (pack >> 28) & 0xFu; if (t) pd[4] = (uint8_t)(pal | t);
    t = (pack >> 24) & 0xFu; if (t) pd[5] = (uint8_t)(pal | t);
    t = (pack >> 20) & 0xFu; if (t) pd[6] = (uint8_t)(pal | t);
    t = (pack >> 16) & 0xFu; if (t) pd[7] = (uint8_t)(pal | t);
}

static inline void draw_tile_flip(uint8_t *pd, uint32_t pack, uint8_t pal)
{
    uint32_t t;
    t = (pack >> 16) & 0xFu; if (t) pd[0] = (uint8_t)(pal | t);
    t = (pack >> 20) & 0xFu; if (t) pd[1] = (uint8_t)(pal | t);
    t = (pack >> 24) & 0xFu; if (t) pd[2] = (uint8_t)(pal | t);
    t = (pack >> 28) & 0xFu; if (t) pd[3] = (uint8_t)(pal | t);
    t = (pack      ) & 0xFu; if (t) pd[4] = (uint8_t)(pal | t);
    t = (pack >>  4) & 0xFu; if (t) pd[5] = (uint8_t)(pal | t);
    t = (pack >>  8) & 0xFu; if (t) pd[6] = (uint8_t)(pal | t);
    t = (pack >> 12) & 0xFu; if (t) pd[7] = (uint8_t)(pal | t);
}

static inline void draw_tile_norm_hi_sh(uint8_t *pd, uint32_t pack, uint8_t pal)
{
    /* High-priority tile in S/H mode clears shadow bit even on transparent pixels! */
    uint32_t t;
    t = (pack >> 12) & 0xFu; pd[0] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[0] & 0x7Fu);
    t = (pack >>  8) & 0xFu; pd[1] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[1] & 0x7Fu);
    t = (pack >>  4) & 0xFu; pd[2] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[2] & 0x7Fu);
    t = (pack      ) & 0xFu; pd[3] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[3] & 0x7Fu);
    t = (pack >> 28) & 0xFu; pd[4] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[4] & 0x7Fu);
    t = (pack >> 24) & 0xFu; pd[5] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[5] & 0x7Fu);
    t = (pack >> 20) & 0xFu; pd[6] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[6] & 0x7Fu);
    t = (pack >> 16) & 0xFu; pd[7] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[7] & 0x7Fu);
}

static inline void draw_tile_flip_hi_sh(uint8_t *pd, uint32_t pack, uint8_t pal)
{
    uint32_t t;
    t = (pack >> 16) & 0xFu; pd[0] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[0] & 0x7Fu);
    t = (pack >> 20) & 0xFu; pd[1] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[1] & 0x7Fu);
    t = (pack >> 24) & 0xFu; pd[2] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[2] & 0x7Fu);
    t = (pack >> 28) & 0xFu; pd[3] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[3] & 0x7Fu);
    t = (pack      ) & 0xFu; pd[4] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[4] & 0x7Fu);
    t = (pack >>  4) & 0xFu; pd[5] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[5] & 0x7Fu);
    t = (pack >>  8) & 0xFu; pd[6] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[6] & 0x7Fu);
    t = (pack >> 12) & 0xFu; pd[7] = t ? (uint8_t)(pal | t) : (uint8_t)(pd[7] & 0x7Fu);
}

static GEN_ITCM void vdp_draw_plane(int plane, int scanline, uint32_t *hcache,
                                    int cell_start, int cell_end, bool sh)
{
    static const uint8_t k_wshift[4] = { 5u, 6u, 5u, 7u };
    const uint16_t *vram16 = (const uint16_t *)g_gen_vram;
    const uint32_t *vram32 = (const uint32_t *)g_gen_vram;
    const uint8_t r11 = g_vdp.reg[11];
    const uint8_t r12 = g_vdp.reg[12];
    const uint8_t r16 = g_vdp.reg[16];

    const uint32_t widx   = r16 & 3u;
    const uint32_t hidx   = (r16 >> 4) & 3u;
    const uint32_t wshift = k_wshift[widx];
    const uint32_t xmask  = (1u << wshift) - 1u;
    uint32_t ymask = (hidx << 8) | 0xFFu;
    if (widx == 1u)      ymask &= 0x1FFu;
    else if (widx == 2u) ymask = 0x007u;
    else if (widx == 3u) ymask = 0x0FFu;

    const bool interlace2 = (r12 & 6u) == 6u;
    const uint32_t nt_base = plane
        ? ((uint32_t)(g_vdp.reg[4] & 0x07u) << 12)
        : ((uint32_t)(g_vdp.reg[2] & 0x38u) << 9);

    /* Horizontal scroll lookup */
    uint32_t htab = (uint32_t)(g_vdp.reg[13] & 0x3Fu) << 9;
    switch (r11 & 3u) {
    case 1u: htab += (uint32_t)((scanline << 1) & 0x0F);  break;
    case 2u: htab += (uint32_t)((scanline << 1) & ~0x0F); break;
    case 3u: htab += (uint32_t)(scanline << 1);           break;
    default: break;
    }
    int hscroll = (int)(vram16[(htab + (uint32_t)plane) & 0x7FFFu] & 0x3FFu);

    int fine_x  = hscroll & 7;
    int tile_x0 = -(hscroll >> 3);
    int dx_start = 8 + cell_start * 8 + fine_x - 8;
    int c_begin = cell_start - (fine_x ? 1 : 0);
    if (fine_x == 0) dx_start = 8 + cell_start * 8;

    const bool col_vscroll = (r11 & 4u) != 0u;
    const uint8_t sh_mask  = sh ? 0x80u : 0x00u;
    const int x_min = 8 + cell_start * 8;
    const int x_max = 8 + cell_end * 8;

    uint32_t *hc = hcache;
    int vscroll = g_vdp.vsram[plane] & 0x3FF;
    uint32_t row_nt = nt_base;
    uint32_t ty = 0u;
    if (!col_vscroll) {
        if (!interlace2) {
            uint32_t y = ((uint32_t)(scanline + vscroll)) & ymask;
            row_nt = nt_base + ((y >> 3) << wshift);
            ty = y & 7u;
        } else {
            uint32_t ym2 = (ymask << 1) | 1u;
            uint32_t y = ((uint32_t)((scanline << 1) + g_vdp.interlace_field + vscroll)) & ym2;
            row_nt = nt_base + ((y >> 4) << wshift);
            ty = y & 15u;
        }
    }

    int dx = dx_start;
    for (int cell = c_begin; cell < cell_end; cell++, dx += 8) {
        if (col_vscroll) {
            int col_pair = cell >> 1;
            if (col_pair < 0) {
                /* Column -1 wraparound hardware quirk */
                vscroll = g_vdp.vsram[((r12 & 1u) ? 0 : 32) + plane] & 0x3FF;
            } else {
                int vidx = ((col_pair << 1) + plane) & 0x3F;
                vscroll = (vidx < 40) ? (g_vdp.vsram[vidx] & 0x3FF) : 0;
            }
            if (!interlace2) {
                uint32_t y = ((uint32_t)(scanline + vscroll)) & ymask;
                row_nt = nt_base + ((y >> 3) << wshift);
                ty = y & 7u;
            } else {
                uint32_t ym2 = (ymask << 1) | 1u;
                uint32_t y = ((uint32_t)((scanline << 1) + g_vdp.interlace_field + vscroll)) & ym2;
                row_nt = nt_base + ((y >> 4) << wshift);
                ty = y & 15u;
            }
        }

        uint32_t tx   = (uint32_t)(tile_x0 + cell) & xmask;
        uint16_t code = vram16[(row_nt + tx) & 0x7FFFu];
        uint32_t tile_idx = code & 0x7FFu;
        uint32_t row = ty;
        if (code & 0x1000u) row = (interlace2 ? 15u : 7u) - row; /* V-flip */

        uint32_t addr32 = interlace2
            ? (((tile_idx << 4) + row) & 0x3FFFu)
            : (((tile_idx << 3) + row) & 0x3FFFu);
        uint32_t pack = vram32[addr32];

        if (code & 0x8000u) {
            /* Defer high-priority tile to HighCache (even if pack==0 in S/H mode!) */
            if (pack != 0u || sh) {
                /* Pack: [31:24]=dx, [23:16]=pal|flip, [15:0]=0? Store 2 words:
                 * word0 = (dx << 16) | code, word1 = pack! */
                *hc++ = ((uint32_t)(dx & 0xFFFF) << 16) | (uint32_t)code;
                *hc++ = pack;
            }
            continue;
        }

        if (pack == 0u) continue;
        uint8_t pal = (uint8_t)(((code >> 9) & 0x30u) | sh_mask);

        if (__builtin_expect(dx >= x_min && dx + 8 <= x_max, 1)) {
            if (code & 0x0800u) draw_tile_flip(&s_high_col[dx], pack, pal);
            else                draw_tile_norm(&s_high_col[dx], pack, pal);
        } else {
            uint8_t tmp[8];
            memset(tmp, 0, 8);
            if (code & 0x0800u) draw_tile_flip(tmp, pack, pal);
            else                draw_tile_norm(tmp, pack, pal);
            for (int p = 0; p < 8; p++) {
                int x = dx + p;
                if (x >= x_min && x < x_max && tmp[p]) s_high_col[x] = tmp[p];
            }
        }
    }
    *hc = 0u;
}

static GEN_ITCM void vdp_draw_cached_hi(const uint32_t *hcache, int cell_start,
                                        int cell_end, bool sh)
{
    const int x_min = 8 + cell_start * 8;
    const int x_max = 8 + cell_end * 8;
    const uint32_t *hc = hcache;

    while (*hc != 0u) {
        uint32_t meta = *hc++;
        uint32_t pack = *hc++;
        int      dx   = (int)(int16_t)(meta >> 16);
        uint16_t code = (uint16_t)(meta & 0xFFFFu);
        uint8_t  pal  = (uint8_t)((code >> 9) & 0x30u);

        if (__builtin_expect(dx >= x_min && dx + 8 <= x_max, 1)) {
            if (sh) {
                if (code & 0x0800u) draw_tile_flip_hi_sh(&s_high_col[dx], pack, pal);
                else                draw_tile_norm_hi_sh(&s_high_col[dx], pack, pal);
            } else {
                if (code & 0x0800u) draw_tile_flip(&s_high_col[dx], pack, pal);
                else                draw_tile_norm(&s_high_col[dx], pack, pal);
            }
        } else {
            for (int p = 0; p < 8; p++) {
                int x = dx + p;
                if (x < x_min || x >= x_max) continue;
                int sp = (code & 0x0800u) ? (7 - p) : p;
                uint32_t shift = (sp < 4) ? (uint32_t)((3 - sp) * 4) : (uint32_t)((7 - sp) * 4 + 16);
                uint32_t t = (pack >> shift) & 0xFu;
                if (t)      s_high_col[x] = (uint8_t)(pal | t);
                else if (sh) s_high_col[x] &= 0x7Fu;
            }
        }
    }
}

static GEN_ITCM void vdp_draw_window(int scanline, int c_start, int c_end,
                                     bool hi_pass, bool sh)
{
    if (c_start >= c_end) return;
    const uint16_t *vram16 = (const uint16_t *)g_gen_vram;
    const uint32_t *vram32 = (const uint32_t *)g_gen_vram;
    const bool h40         = (g_vdp.reg[12] & 1u) != 0u;
    const bool interlace2  = (g_vdp.reg[12] & 6u) == 6u;
    const uint8_t sh_mask  = (!hi_pass && sh) ? 0x80u : 0x00u;

    uint32_t nt = h40
        ? ((uint32_t)(g_vdp.reg[3] & 0x3Cu) << 9)
        : ((uint32_t)(g_vdp.reg[3] & 0x3Eu) << 9);
    uint32_t row_shift = h40 ? 6u : 5u;
    uint32_t y = interlace2 ? (uint32_t)((scanline << 1) + g_vdp.interlace_field) : (uint32_t)scanline;
    nt += (y >> (interlace2 ? 4u : 3u)) << row_shift;
    uint32_t ty = y & (interlace2 ? 15u : 7u);

    for (int cell = c_start; cell < c_end; cell++) {
        uint16_t code = vram16[(nt + (uint32_t)cell) & 0x7FFFu];
        bool is_hi = (code & 0x8000u) != 0u;
        if (is_hi != hi_pass) continue;

        uint32_t tile_idx = code & 0x7FFu;
        uint32_t row = (code & 0x1000u) ? ((interlace2 ? 15u : 7u) - ty) : ty;
        uint32_t addr32 = interlace2
            ? (((tile_idx << 4) + row) & 0x3FFFu)
            : (((tile_idx << 3) + row) & 0x3FFFu);
        uint32_t pack = vram32[addr32];
        if (pack == 0u && !(hi_pass && sh)) continue;

        uint8_t pal = (uint8_t)(((code >> 9) & 0x30u) | sh_mask);
        uint8_t *pd = &s_high_col[8 + cell * 8];
        if (hi_pass && sh) {
            if (code & 0x0800u) draw_tile_flip_hi_sh(pd, pack, pal);
            else                draw_tile_norm_hi_sh(pd, pack, pal);
        } else {
            if (code & 0x0800u) draw_tile_flip(pd, pack, pal);
            else                draw_tile_norm(pd, pack, pal);
        }
    }
}

/* ================= ITCM Sprite Renderer (Exact Dual-Bitmask Priority + S/H) ================= */
static GEN_ITCM void vdp_draw_sprites(int scanline, bool hi_pass, bool sh,
                                      uint32_t *occ_all, uint32_t *occ_lo)
{
    const uint8_t *ls = g_vdp.line_spr[scanline];
    uint8_t flags = ls[0];
    uint8_t count = ls[1];
    if (count == 0u) return;
    if (hi_pass && !(flags & SPRL_HAVE_HI)) return;
    if (!hi_pass && !(flags & SPRL_HAVE_LO)) return;

    const uint32_t *vram32 = (const uint32_t *)g_gen_vram;
    const bool h40         = (g_vdp.reg[12] & 1u) != 0u;
    const bool interlace2  = (g_vdp.reg[12] & 6u) == 6u;
    const int  width_px    = h40 ? 320 : 256;
    const uint8_t sh_mask  = (!hi_pass && sh) ? 0x80u : 0x00u;

    for (int i = 0; i < count; i++) {
        uint8_t  si   = ls[2 + i];
        uint16_t attr = g_vdp.spr_attr[si];
        bool     s_hi = (attr & 0x8000u) != 0u;

        /* Pass 2 (hi_pass): only process high-priority sprites (occ_lo already holds
         * pixels won by earlier low sprites!).
         * Pass 1 (!hi_pass): process both — high sprites only mark occ_all (so later
         * low sprites cannot steal their pixels); low sprites draw and mark occ_all & occ_lo. */
        if (hi_pass && !s_hi) continue;
        bool do_draw = (hi_pass == s_hi);

        int sx        = g_vdp.spr_x[si];
        int sy        = g_vdp.spr_y[si];
        int sw_tiles  = g_vdp.spr_w[si];
        int sh_px     = g_vdp.spr_h[si];
        int sh_tiles  = interlace2 ? (sh_px >> 4) : (sh_px >> 3);
        int row       = scanline - sy;
        if (interlace2) row = (row << 1) + g_vdp.interlace_field;
        if (attr & 0x1000u) row = (sh_px - 1) - row; /* V-flip */

        uint32_t tile_base = attr & 0x7FFu;
        uint32_t tile_y    = interlace2 ? (uint32_t)(row >> 4) : (uint32_t)(row >> 3);
        uint32_t sub_y     = interlace2 ? (uint32_t)(row & 15) : (uint32_t)(row & 7);
        bool     hflip     = (attr & 0x0800u) != 0u;
        uint8_t  pal_bits  = (uint8_t)((attr >> 9) & 0x30u);
        bool     is_sh_op  = sh && (pal_bits == 0x30u);

        for (int tx = 0; tx < sw_tiles; tx++) {
            int px0 = sx + tx * 8;
            if (px0 >= width_px || px0 + 8 <= 0) continue;

            int col_idx = hflip ? (sw_tiles - 1 - tx) : tx;
            uint32_t tidx = (tile_base + (uint32_t)(col_idx * sh_tiles) + tile_y) & 0x7FFu;
            uint32_t addr32 = interlace2
                ? (((tidx << 4) + sub_y) & 0x3FFFu)
                : (((tidx << 3) + sub_y) & 0x3FFFu);
            uint32_t pack = vram32[addr32];
            if (pack == 0u) continue;

            for (int p = 0; p < 8; p++) {
                int x = px0 + p;
                if (x < 0 || x >= width_px) continue;

                int sp = hflip ? (7 - p) : p;
                uint32_t shift = (sp < 4) ? (uint32_t)((3 - sp) * 4)
                                          : (uint32_t)((7 - sp) * 4 + 16);
                uint32_t t = (pack >> shift) & 0xFu;
                if (t == 0u) continue;

                uint32_t w_idx = (uint32_t)x >> 5;
                uint32_t bit   = 1u << ((uint32_t)x & 31u);

                if (!hi_pass) {
                    if (s_hi) {
                        occ_all[w_idx] |= bit;
                        continue;
                    }
                    if (occ_all[w_idx] & bit) {
                        g_vdp.status |= VDP_SR_COLL;
                        continue;
                    }
                    occ_all[w_idx] |= bit;
                    occ_lo[w_idx]  |= bit;
                } else {
                    if (occ_lo[w_idx] & bit) {
                        g_vdp.status |= VDP_SR_COLL;
                        continue;
                    }
                    occ_lo[w_idx] |= bit;
                }

                if (!do_draw) continue;

                uint8_t *dst = &s_high_col[8 + x];
                if (is_sh_op && t >= 0x0Eu) {
                    /* S/H operator pixel: 0x0E = Highlight, 0x0F = Shadow */
                    if (t == 0x0Eu) {
                        if (*dst & 0x80u) *dst &= 0x7Fu;      /* Shadow -> Normal */
                        else              *dst |= 0x40u;      /* Normal -> Highlight */
                    } else {
                        if (*dst & 0x40u) *dst &= 0xBFu;      /* Highlight -> Normal */
                        else              *dst |= 0x80u;      /* Normal -> Shadow */
                    }
                } else {
                    uint8_t px = (uint8_t)(pal_bits | t | sh_mask);
                    /* Color 14 on non-S/H low sprites disables shadow (YM7101 quirk) */
                    if (sh && !hi_pass && t == 0x0Eu) px &= 0x7Fu;
                    *dst = px;
                }
            }
        }
    }
}

/* ================= 32-Bit Burst RGB565 Line Blitters ================= */
static inline uint16_t blend565_50(uint16_t a, uint16_t b)
{
    return (uint16_t)(((a & 0xF7DEu) >> 1) + ((b & 0xF7DEu) >> 1) + (a & b & 0x0821u));
}

static inline uint16_t blend565_25(uint16_t a, uint16_t b)
{
    /* 75% a + 25% b */
    return blend565_50(a, blend565_50(a, b));
}

static GEN_ITCM void vdp_blit_line(int y, bool h40, bool blanked, uint8_t bg_idx)
{
    if (!g_gen.fb) return;
    int act_lines = vdp_active_lines();
    int fb_y = (act_lines == 224) ? (y + 8) : y;
    if (fb_y < 0 || fb_y >= 240) return;

    uint16_t *dst = g_gen.fb + (uint32_t)fb_y * g_gen.fb_stride;
    uint32_t *dst32 = (uint32_t *)dst;
    const uint16_t *pal = g_vdp.high_pal;

    if (blanked) {
        uint16_t bg = pal[bg_idx];
        uint32_t bg32 = (uint32_t)bg | ((uint32_t)bg << 16);
        for (int i = 0; i < 160; i++) dst32[i] = bg32;
        return;
    }

    const uint8_t *src = &s_high_col[8];
    if (h40) {
        /* 320 px native 1:1 — 160 x 32-bit burst stores */
        for (int x = 0; x < 320; x += 2) {
            uint32_t p0 = pal[src[x]];
            uint32_t p1 = pal[src[x + 1]];
            *dst32++ = p0 | (p1 << 16);
        }
    } else if (g_gen.scale_mode == GEN_SCALE_1_1) {
        /* H32 256 px centered with 32 px backdrop borders */
        uint16_t bg = pal[bg_idx];
        uint32_t bg32 = (uint32_t)bg | ((uint32_t)bg << 16);
        for (int i = 0; i < 16; i++) *dst32++ = bg32;
        for (int x = 0; x < 256; x += 2) {
            uint32_t p0 = pal[src[x]];
            uint32_t p1 = pal[src[x + 1]];
            *dst32++ = p0 | (p1 << 16);
        }
        for (int i = 0; i < 16; i++) *dst32++ = bg32;
    } else {
        /* H32 256 -> 320 exact 4->5 bilinear (64 groups of 4->5 px) */
        for (int g = 0; g < 64; g++) {
            uint16_t c0 = pal[src[0]];
            uint16_t c1 = pal[src[1]];
            uint16_t c2 = pal[src[2]];
            uint16_t c3 = pal[src[3]];
            src += 4;
            dst[0] = c0;
            dst[1] = blend565_25(c1, c0);
            dst[2] = blend565_50(c1, c2);
            dst[3] = blend565_25(c2, c3);
            dst[4] = c3;
            dst += 5;
        }
    }
}

/* ================= Main Scanline Renderer ================= */
GEN_ITCM void gen_vdp_render_line(int line)
{
    int act_lines = vdp_active_lines();
    if (line < 0 || line >= act_lines) return;

    if (g_vdp.dirty & VDP_DIRTY_PAL)     gen_vdp_rebuild_palette();
    if (g_vdp.dirty & VDP_DIRTY_SPRITES) vdp_parse_sprites();

    const bool h40 = (g_vdp.reg[12] & 1u) != 0u;
    const bool sh  = (g_vdp.reg[12] & 8u) != 0u;
    const uint8_t bg_idx = (uint8_t)((g_vdp.reg[7] & 0x3Fu) | (sh ? 0x80u : 0x00u));

    /* Display disabled? Fill line with backdrop */
    if (!(g_vdp.reg[1] & 0x40u)) {
        vdp_blit_line(line, h40, true, (uint8_t)(g_vdp.reg[7] & 0x3Fu));
        return;
    }

    const int cells = h40 ? 40 : 32;
    memset(&s_high_col[8], bg_idx, (size_t)(cells * 8));

    /* Compute Window vs Plane A cell ranges for this scanline */
    int win_start = 0, win_end = 0;
    int pa_start  = 0, pa_end  = cells;

    int win_vpos = (int)(g_vdp.reg[18] & 0x1Fu) * 8;
    bool win_full_line = (g_vdp.reg[18] & 0x80u) ? (line >= win_vpos) : (line < win_vpos);

    if (win_full_line) {
        win_start = 0;
        win_end   = cells;
        pa_start  = 0;
        pa_end    = 0;
    } else {
        int win_hpos = (int)(g_vdp.reg[17] & 0x1Fu) * 2;
        if (win_hpos > cells) win_hpos = cells;
        if (g_vdp.reg[17] & 0x80u) {
            /* Right-side Window: [win_hpos .. cells) */
            win_start = win_hpos;
            win_end   = cells;
            pa_start  = 0;
            pa_end    = win_hpos;
        } else if (win_hpos > 0) {
            /* Left-side Window: [0 .. win_hpos) */
            win_start = 0;
            win_end   = win_hpos;
            pa_start  = win_hpos;
            pa_end    = cells;
        }
    }

    /* 1. Low-priority Plane B (full width) */
    s_high_cache_b[0] = 0u;
    vdp_draw_plane(1, line, s_high_cache_b, 0, cells, sh);

    /* 2. Low-priority Plane A & Window */
    s_high_cache_a[0] = 0u;
    if (pa_start < pa_end) {
        vdp_draw_plane(0, line, s_high_cache_a, pa_start, pa_end, sh);
    }
    if (win_start < win_end) {
        vdp_draw_window(line, win_start, win_end, false, sh);
    }

    /* 3. Low-priority Sprites (marks occ_all & occ_lo for exact dual-bitmask masking) */
    uint32_t occ_all[10];
    uint32_t occ_lo[10];
    memset(occ_all, 0, sizeof(occ_all));
    memset(occ_lo,  0, sizeof(occ_lo));
    uint8_t sflags = g_vdp.line_spr[line][0];
    if (sflags & SPRL_TILE_OVFL) g_vdp.status |= VDP_SR_SOVR;

    if (sflags & SPRL_HAVE_LO) {
        vdp_draw_sprites(line, false, sh, occ_all, occ_lo);
    }

    /* 4. High-priority Plane B */
    if (s_high_cache_b[0] != 0u) {
        vdp_draw_cached_hi(s_high_cache_b, 0, cells, sh);
    }

    /* 5. High-priority Plane A & Window */
    if (s_high_cache_a[0] != 0u) {
        vdp_draw_cached_hi(s_high_cache_a, pa_start, pa_end, sh);
    }
    if (win_start < win_end) {
        vdp_draw_window(line, win_start, win_end, true, sh);
    }

    /* 6. High-priority Sprites */
    if (sflags & SPRL_HAVE_HI) {
        vdp_draw_sprites(line, true, sh, occ_all, occ_lo);
    }

    vdp_blit_line(line, h40, false, (uint8_t)(g_vdp.reg[7] & 0x3Fu));
}

void gen_vdp_sync(int target_line)
{
    if (!g_gen.fb) return;
    int act = vdp_active_lines();
    if (target_line >= act) target_line = act - 1;
    while (g_vdp.rendered_line < target_line) {
        g_vdp.rendered_line++;
        gen_vdp_render_line(g_vdp.rendered_line);
    }
}

/* Fill top/bottom 8-pixel letterbox borders for 224-line NTSC/PAL V28 frames */
static void vdp_fill_v28_borders(void)
{
    if (!g_gen.fb || vdp_active_lines() != 224) return;
    if (g_vdp.dirty & VDP_DIRTY_PAL) gen_vdp_rebuild_palette();
    uint16_t bg = g_vdp.high_pal[g_vdp.reg[7] & 0x3Fu];
    uint32_t bg32 = (uint32_t)bg | ((uint32_t)bg << 16);
    for (int y = 0; y < 8; y++) {
        uint32_t *top = (uint32_t *)(g_gen.fb + (uint32_t)y * g_gen.fb_stride);
        uint32_t *bot = (uint32_t *)(g_gen.fb + (uint32_t)(y + 232) * g_gen.fb_stride);
        for (int x = 0; x < 160; x++) {
            top[x] = bg32;
            bot[x] = bg32;
        }
    }
}

/* ================= VDP Interrupts & Scanline Events ================= */
void gen_vdp_update_irqs(void)
{
    int level = 0;
    if ((g_vdp.irq_pending & (1u << 6)) && (g_vdp.reg[1] & 0x20u)) {
        level = 6;
    } else if ((g_vdp.irq_pending & (1u << 4)) && (g_vdp.reg[0] & 0x10u)) {
        level = 4;
    }

    if (level > 0) {
        C68k_GEN_Set_IRQ(&C68K_GEN, level, ASSERT_LINE);
    } else {
        C68k_GEN_Set_IRQ(&C68K_GEN, 0, CLEAR_LINE);
    }
}

int32_t gen_vdp_irq_ack(int32_t level)
{
    if (level == 6) {
        g_vdp.irq_pending &= (uint8_t)~(1u << 6);
    } else if (level == 4) {
        g_vdp.irq_pending &= (uint8_t)~(1u << 4);
    }
    gen_vdp_update_irqs();
    return C68K_INTERRUPT_AUTOVECTOR_EX + level;
}

void gen_vdp_frame_start(void)
{
    g_vdp.rendered_line = -1;
    g_vdp.status &= (uint16_t)~(VDP_SR_VB | VDP_SR_F | VDP_SR_COLL | VDP_SR_SOVR);
    if (g_gen.is_pal) g_vdp.status |= VDP_SR_PAL;
    else              g_vdp.status &= (uint16_t)~VDP_SR_PAL;

    if ((g_vdp.reg[12] & 2u) != 0u) {
        g_vdp.interlace_field ^= 1u;
        if (g_vdp.interlace_field) g_vdp.status |= VDP_SR_ODD;
        else                       g_vdp.status &= (uint16_t)~VDP_SR_ODD;
        if ((g_vdp.reg[12] & 6u) == 6u) {
            g_vdp.dirty |= VDP_DIRTY_SPRITES;
        }
    } else {
        g_vdp.interlace_field = 0u;
        g_vdp.status &= (uint16_t)~VDP_SR_ODD;
    }

    g_vdp.hint_cnt = (int16_t)g_vdp.reg[10];
}

void gen_vdp_line_events(int line)
{
    int act = vdp_active_lines();
    if (line < act) {
        /* Render this active scanline if not already caught up by a mid-frame write */
        if (g_vdp.rendered_line < line) {
            gen_vdp_sync(line);
        }
        /* H-Int counter decrements on every active scanline (0..act-1) */
        if (--g_vdp.hint_cnt < 0) {
            g_vdp.hint_cnt = (int16_t)g_vdp.reg[10];
            g_vdp.irq_pending |= (1u << 4);
            gen_vdp_update_irqs();
        }
    } else if (line == act) {
        /* Entering VBlank! */
        vdp_fill_v28_borders();
        g_vdp.status |= (VDP_SR_VB | VDP_SR_F);
        g_vdp.hint_cnt = (int16_t)g_vdp.reg[10];
        g_vdp.irq_pending |= (1u << 6);
        gen_vdp_update_irqs();
    } else {
        /* VBlank lines reload H-Int counter */
        g_vdp.hint_cnt = (int16_t)g_vdp.reg[10];
    }
}

/* ================= VDP DMA Engine (68K, Fill, Copy) ================= */
static void vdp_write_vram_word(uint32_t addr, uint16_t val)
{
    addr &= 0xFFFFu;
    if (addr & 1u) val = (uint16_t)((val >> 8) | (val << 8));
    uint32_t widx = addr >> 1;
    uint16_t *vram16 = (uint16_t *)g_gen_vram;
    if (vram16[widx] != val) {
        vram16[widx] = val;
        uint32_t sat = vdp_sat_base_bytes();
        uint32_t sat_sz = (g_vdp.reg[12] & 1u) ? 640u : 512u;
        if (addr >= sat && addr < sat + sat_sz) {
            uint32_t off = (addr - sat) >> 1;
            if ((off & 3u) < 2u) {
                g_vdp.sat_cache[off] = val;
            }
            g_vdp.dirty |= VDP_DIRTY_SPRITES;
        }
    }
}

static void vdp_dma_68k(void)
{
    uint32_t len = (uint32_t)g_vdp.reg[19] | ((uint32_t)g_vdp.reg[20] << 8);
    if (len == 0u) len = 0x10000u;

    uint32_t src_hi = (uint32_t)(g_vdp.reg[23] & 0x7Fu) << 17;
    uint32_t src_lo = ((uint32_t)g_vdp.reg[22] << 9) | ((uint32_t)g_vdp.reg[21] << 1);
    uint32_t inc    = g_vdp.reg[15];
    uint32_t dst    = g_vdp.addr & 0xFFFFu;
    uint8_t  target = g_vdp.type & 0x0Fu;

    int cur_line = vdp_sync_line_before_write();
    if (cur_line >= 0) gen_vdp_sync(cur_line);

    uint32_t words_done = len;
    while (len--) {
        uint32_t saddr = src_hi | (src_lo & 0x1FFFEu);
        uint16_t val;
        if (saddr >= 0x00E00000u) {
            val = *(const uint16_t *)(g_gen_wram + (saddr & 0xFFFEu));
        } else if (saddr < 0x00400000u) {
            uintptr_t pg = C68K_GEN.Fetch[saddr >> GEN_PAGE_SHIFT];
            if (__builtin_expect(pg != 0u, 1)) {
                val = *(const uint16_t *)((const uint8_t *)pg + (saddr & GEN_PAGE_MASK));
            } else {
                val = gen_m68k_read16(saddr);
            }
        } else {
            val = gen_m68k_read16(saddr);
        }

        if (target == 1u) {
            vdp_write_vram_word(dst, val);
        } else if (target == 3u) {
            uint32_t cidx = (dst >> 1) & 0x3Fu;
            uint16_t cval = val & 0x0EEEu;
            if (g_vdp.cram[cidx] != cval) {
                g_vdp.cram[cidx] = cval;
                g_vdp.dirty |= VDP_DIRTY_PAL;
            }
        } else if (target == 5u) {
            uint32_t vidx = (dst >> 1) & 0x3Fu;
            if (vidx < 40u) g_vdp.vsram[vidx] = val & 0x03FFu;
        }

        dst = (dst + inc) & 0xFFFFu;
        src_lo = (src_lo + 2u) & 0x1FFFEu;
    }

    g_vdp.addr    = dst;
    g_vdp.reg[19] = 0u;
    g_vdp.reg[20] = 0u;
    g_vdp.reg[21] = (uint8_t)((src_lo >> 1) & 0xFFu);
    g_vdp.reg[22] = (uint8_t)((src_lo >> 9) & 0xFFu);

    /* Authentic 68K DMA bus-freeze cycle cost */
    int dma_line = (int)(gen_m68k_cycles_now() / GEN_M68K_CYCLES_LINE);
    bool active = (dma_line < vdp_active_lines()) && ((g_vdp.reg[1] & 0x40u) != 0u);
    uint32_t words_per_line = active
        ? ((g_vdp.reg[12] & 1u) ? 18u : 16u)
        : ((g_vdp.reg[12] & 1u) ? 205u : 167u);
    int32_t burn = (int32_t)((words_done * GEN_M68K_CYCLES_LINE) / words_per_line);
    if (burn > 16000) burn = 16000; /* Safety cap against malformed huge DMAs */
    C68K_GEN.ICount -= burn;
}

static void vdp_dma_fill(uint16_t val)
{
    uint32_t len = (uint32_t)g_vdp.reg[19] | ((uint32_t)g_vdp.reg[20] << 8);
    if (len == 0u) len = 0x10000u;

    uint32_t inc  = g_vdp.reg[15];
    uint32_t dst  = g_vdp.addr & 0xFFFFu;
    uint8_t  fill = (uint8_t)(val >> 8);
    uint32_t sat  = vdp_sat_base_bytes();
    uint32_t sat_sz = (g_vdp.reg[12] & 1u) ? 640u : 512u;

    int cur_line = vdp_sync_line_before_write();
    if (cur_line >= 0) gen_vdp_sync(cur_line);

    /* Initial word write to VRAM, then byte fill of high byte */
    vdp_write_vram_word(dst, val);
    dst = (dst + inc) & 0xFFFFu;

    uint32_t n = len;
    while (n--) {
        /* YM7101 DMA Fill writes upper byte to (dst ^ 1) in big-endian VRAM,
         * which is directly g_gen_vram[dst] in our pre-byteswapped little-endian VRAM! */
        g_gen_vram[dst & 0xFFFFu] = fill;
        if (dst >= sat && dst < sat + sat_sz) {
            uint32_t off = (dst - sat) >> 1;
            if ((off & 3u) < 2u) {
                g_vdp.sat_cache[off] = ((const uint16_t *)g_gen_vram)[dst >> 1];
            }
            g_vdp.dirty |= VDP_DIRTY_SPRITES;
        }
        dst = (dst + inc) & 0xFFFFu;
    }

    g_vdp.addr    = dst;
    g_vdp.reg[19] = 0u;
    g_vdp.reg[20] = 0u;
    g_vdp.dma_fill_pending = 0u;
    g_vdp.dma_end_cyc = (int32_t)gen_m68k_cycles_now() + (int32_t)(len * 2u);
}

static void vdp_dma_copy(void)
{
    uint32_t len = (uint32_t)g_vdp.reg[19] | ((uint32_t)g_vdp.reg[20] << 8);
    if (len == 0u) len = 0x10000u;

    uint32_t src = (uint32_t)g_vdp.reg[21] | ((uint32_t)g_vdp.reg[22] << 8);
    uint32_t dst = g_vdp.addr & 0xFFFFu;
    uint32_t inc = g_vdp.reg[15];
    uint32_t sat = vdp_sat_base_bytes();
    uint32_t sat_sz = (g_vdp.reg[12] & 1u) ? 640u : 512u;

    int cur_line = vdp_sync_line_before_write();
    if (cur_line >= 0) gen_vdp_sync(cur_line);

    uint32_t n = len;
    while (n--) {
        /* YM7101 VRAM-to-VRAM DMA Copy uses (addr ^ 1) in big-endian VRAM,
         * which maps directly to g_gen_vram[addr] in our pre-byteswapped VRAM! */
        uint8_t b = g_gen_vram[src & 0xFFFFu];
        g_gen_vram[dst & 0xFFFFu] = b;
        if (dst >= sat && dst < sat + sat_sz) {
            uint32_t off = (dst - sat) >> 1;
            if ((off & 3u) < 2u) {
                g_vdp.sat_cache[off] = ((const uint16_t *)g_gen_vram)[dst >> 1];
            }
            g_vdp.dirty |= VDP_DIRTY_SPRITES;
        }
        src = (src + 1u) & 0xFFFFu;
        dst = (dst + inc) & 0xFFFFu;
    }

    g_vdp.addr    = dst;
    g_vdp.reg[19] = 0u;
    g_vdp.reg[20] = 0u;
    g_vdp.reg[21] = (uint8_t)(src & 0xFFu);
    g_vdp.reg[22] = (uint8_t)((src >> 8) & 0xFFu);
    g_vdp.dma_end_cyc = (int32_t)gen_m68k_cycles_now() + (int32_t)(len * 4u);
}

/* ================= VDP Port Reads & Writes ================= */
uint16_t gen_vdp_ctrl_read(void)
{
    g_vdp.pending = 0u;

    uint32_t cyc = gen_m68k_cycles_now();
    uint32_t line_cyc = cyc % GEN_M68K_CYCLES_LINE;
    int line = (int)(cyc / GEN_M68K_CYCLES_LINE);
    int act  = vdp_active_lines();

    uint16_t st = g_vdp.status;
    st |= VDP_SR_FIFO_EMPTY;
    st &= (uint16_t)~(VDP_SR_HB | VDP_SR_DMA | VDP_SR_VB);

    if (line >= act || !(g_vdp.reg[1] & 0x40u)) st |= VDP_SR_VB;
    /* HBlank lasts ~86 68K cycles per 488-cycle line */
    if (line_cyc >= 402u || line_cyc < 24u) st |= VDP_SR_HB;
    if ((int32_t)cyc < g_vdp.dma_end_cyc) st |= VDP_SR_DMA;

    /* Reading status clears F, COLL, SOVR latch flags */
    g_vdp.status &= (uint16_t)~(VDP_SR_F | VDP_SR_COLL | VDP_SR_SOVR);
    return st;
}

uint16_t gen_vdp_hv_read(void)
{
    if (g_vdp.reg[0] & 0x02u) {
        return g_vdp.hv_latch;
    }
    uint32_t cyc = gen_m68k_cycles_now();
    int line = (int)(cyc / GEN_M68K_CYCLES_LINE);
    int line_cyc = (int)(cyc % GEN_M68K_CYCLES_LINE);
    bool h40 = (g_vdp.reg[12] & 1u) != 0u;

    /* V-counter jump (NTSC: 0x00..0xEA -> 0xE5..0xFF; PAL: 0x00..0x102 -> 0xBA..0xFF) */
    uint32_t v;
    if (!g_gen.is_pal) {
        v = (line <= 0xEA) ? (uint32_t)line : (uint32_t)(line - 6);
    } else if (g_vdp.reg[1] & 0x08u) {
        v = (line <= 0x10A) ? (uint32_t)line : (uint32_t)(line - 57);
    } else {
        v = (line <= 0x102) ? (uint32_t)line : (uint32_t)(line - 57);
    }
    if ((g_vdp.reg[12] & 6u) == 6u) {
        v = ((v << 1) & 0xFEu) | ((v >> 7) & 1u);
    } else if ((g_vdp.reg[12] & 2u) != 0u) {
        v = (v & 0xFEu) | ((v >> 8) & 1u);
    }

    /* H-counter exact H32/H40 slot geometry (PicoDrive Kabuto notes) */
    uint32_t h;
    if (h40) {
        uint32_t slot = (uint32_t)((line_cyc * 210) / GEN_M68K_CYCLES_LINE);
        uint32_t n = 0xA5u + slot;
        if (n >= 0xB7u) n += (0xE5u - 0xB7u);
        h = n & 0xFFu;
    } else {
        uint32_t slot = (uint32_t)((line_cyc * 171) / GEN_M68K_CYCLES_LINE);
        uint32_t n = 0x85u + slot;
        if (n >= 0x94u) n += (0xE9u - 0x94u);
        h = n & 0xFFu;
    }

    return (uint16_t)(((v & 0xFFu) << 8) | (h & 0xFFu));
}

void gen_vdp_ctrl_write(uint16_t val)
{
    if (g_vdp.pending) {
        /* Second word of 32-bit VDP address/DMA command */
        g_vdp.pending = 0u;
        uint16_t hi = g_vdp.pending_hi;
        g_vdp.addr = ((uint32_t)(hi & 0x3FFFu)) | ((uint32_t)(val & 0x0003u) << 14);
        g_vdp.type = (uint8_t)(((hi >> 14) & 0x03u) | ((val >> 2) & 0x3Cu));

        if ((g_vdp.type & 0x20u) && (g_vdp.reg[1] & 0x10u)) {
            /* DMA trigger */
            uint8_t mode = (uint8_t)(g_vdp.reg[23] >> 6);
            if (mode < 2u) {
                vdp_dma_68k();
            } else if (mode == 2u) {
                g_vdp.dma_fill_pending = 1u;
            } else {
                vdp_dma_copy();
            }
        }
        return;
    }

    if ((val & 0xC000u) == 0x8000u) {
        /* Direct VDP register write: 100r rrrr dddd dddd */
        uint8_t r = (uint8_t)((val >> 8) & 0x1Fu);
        uint8_t d = (uint8_t)(val & 0xFFu);
        g_vdp.type = 0u; /* Clears pending code per hardware */
        if (r < 24u && g_vdp.reg[r] != d) {
            /* Mid-frame lazy sync only for visually affecting registers during active display */
            if (r <= 7u || r == 11u || r == 12u || r == 13u || r == 16u || r == 17u || r == 18u) {
                int line = vdp_sync_line_before_write();
                if (line >= 0) gen_vdp_sync(line);
            }
            if (r == 0u && !(g_vdp.reg[0] & 0x02u) && (d & 0x02u)) {
                g_vdp.hv_latch = gen_vdp_hv_read();
            }
            g_vdp.reg[r] = d;
            if (r == 5u || r == 12u) {
                gen_vdp_rebuild_sat_cache();
            }
            if (r == 0u || r == 1u) {
                gen_vdp_update_irqs();
            }
        }
        return;
    }

    /* First word of 32-bit VDP address command */
    g_vdp.pending    = 1u;
    g_vdp.pending_hi = val;
    g_vdp.addr = (g_vdp.addr & 0xC000u) | (val & 0x3FFFu);
    g_vdp.type = (uint8_t)((g_vdp.type & 0x3Cu) | ((val >> 14) & 0x03u));
}

uint16_t gen_vdp_data_read(void)
{
    g_vdp.pending = 0u;
    uint16_t ret = 0u;
    uint32_t addr = g_vdp.addr & 0xFFFFu;
    uint8_t  cmd  = g_vdp.type & 0x0Fu;

    if (cmd == 0u) {
        /* VRAM read */
        ret = ((const uint16_t *)g_gen_vram)[addr >> 1];
    } else if (cmd == 8u) {
        /* CRAM read */
        ret = g_vdp.cram[(addr >> 1) & 0x3Fu];
    } else if (cmd == 4u) {
        /* VSRAM read */
        uint32_t idx = (addr >> 1) & 0x3Fu;
        ret = (idx < 40u) ? g_vdp.vsram[idx] : 0u;
    }
    g_vdp.addr = (addr + g_vdp.reg[15]) & 0xFFFFu;
    return ret;
}

void gen_vdp_data_write(uint16_t val)
{
    g_vdp.pending = 0u;

    if (g_vdp.dma_fill_pending) {
        vdp_dma_fill(val);
        return;
    }

    uint32_t addr = g_vdp.addr & 0xFFFFu;
    uint8_t  cmd  = g_vdp.type & 0x0Fu;

    if (cmd == 1u) {
        /* VRAM write */
        uint16_t wval = (addr & 1u) ? (uint16_t)((val >> 8) | (val << 8)) : val;
        if (((const uint16_t *)g_gen_vram)[addr >> 1] != wval) {
            int line = vdp_sync_line_before_write();
            if (line >= 0) gen_vdp_sync(line);
            vdp_write_vram_word(addr, val);
        }
    } else if (cmd == 3u) {
        /* CRAM write */
        uint32_t idx = (addr >> 1) & 0x3Fu;
        uint16_t cval = val & 0x0EEEu;
        if (g_vdp.cram[idx] != cval) {
            int line = vdp_sync_line_before_write();
            if (line >= 0) gen_vdp_sync(line);
            g_vdp.cram[idx] = cval;
            g_vdp.dirty |= VDP_DIRTY_PAL;
        }
    } else if (cmd == 5u) {
        /* VSRAM write */
        uint32_t idx = (addr >> 1) & 0x3Fu;
        uint16_t vval = val & 0x03FFu;
        if (idx < 40u && g_vdp.vsram[idx] != vval) {
            int line = vdp_sync_line_before_write();
            if (line >= 0) gen_vdp_sync(line);
            g_vdp.vsram[idx] = vval;
        }
    }

    g_vdp.addr = (addr + g_vdp.reg[15]) & 0xFFFFu;
}

void gen_vdp_reset(void)
{
    memset(&g_vdp, 0, sizeof(g_vdp));
    memset(g_gen_vram, 0, sizeof(g_gen_vram));
    g_vdp.reg[0]  = 0x04u; /* Mode 5 enable */
    g_vdp.reg[1]  = 0x04u;
    g_vdp.reg[10] = 0xFFu;
    g_vdp.reg[15] = 0x02u; /* Default auto-increment */
    g_vdp.status  = VDP_SR_FIFO_EMPTY | (g_gen.is_pal ? VDP_SR_PAL : 0u);
    g_vdp.dirty   = VDP_DIRTY_PAL | VDP_DIRTY_SPRITES;
    g_vdp.rendered_line = -1;
    gen_vdp_rebuild_palette();
}
