/*
 * gen_state.c — Zero-Heap Streaming LZSS2K+RLE SaveState ("MDSS") for Sega Genesis
 *
 * Serializes complete M68K + Z80 + Machine + VDP + YM2612 + PSG + WRAM (64 KB) +
 * VRAM (64 KB) + ZRAM (8 KB) + Cart SRAM with ZERO raw pointers and ZERO malloc.
 * Reuses g_gen_rom_cache (393 KB AXI RAM) as scratch buffer for direct Flash streaming.
 */

#include "gen_internal.h"

typedef struct {
    uint32_t magic;       /* GEN_STATE_MAGIC ("MDSS") */
    uint16_t version;     /* GEN_STATE_VERSION (1) */
    uint16_t flags;       /* bit0: has_sram */
    uint32_t crc32;       /* ROM CRC32 */
    uint32_t raw_size;    /* Total uncompressed payload bytes */
    uint32_t comp_size;   /* Compressed payload bytes */
    uint32_t sram_size;   /* SRAM bytes included at end */
    uint32_t payload_crc; /* CRC32 of compressed payload */
} gen_state_hdr_t;

typedef struct {
    uint32_t d[8];
    uint32_t a[8];
    uint32_t pc;
    uint32_t sr;
    uint32_t usp;
    uint32_t msp;
    uint32_t halt_state;
    int32_t  irq_line;
    int32_t  irq_state;
    int32_t  icount;
} gen_m68k_snap_t;

typedef struct {
    uint16_t pc, sp, af, bc, de, hl, ix, iy;
    uint16_t af2, bc2, de2, hl2;
    uint8_t  i, r, iff1, iff2, im, halt_state, pad[2];
    int32_t  irq_state, irq_line, extra_cycles;
} gen_z80_snap_t;

typedef struct {
    uint8_t      z80_busreq;
    uint8_t      z80_reset;
    uint16_t     z80_bank;
    uint8_t      sram_ctrl;
    uint8_t      ssf2_banks[8];
    uint8_t      io_data[3];
    uint8_t      io_ctrl[3];
    uint8_t      io_tx[3];
    uint8_t      pad_th_phase[2];
    uint32_t     pad_th_timeout[2];
    uint32_t     pad_th_latency[2];
    uint8_t      tmss[4];
    uint32_t     z80_bus_steal;
    uint32_t     refresh_frac;
    gen_eeprom_t eeprom;
} gen_rt_snap_t;

typedef struct {
    const uint8_t *ptr;
    uint32_t       len;
} state_seg_t;

static uint32_t s_scratch_saved_pc = 0u;

static uint32_t state_crc32(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
        }
    }
    return ~crc;
}

static void capture_cpu_snaps(gen_m68k_snap_t *m68k, gen_z80_snap_t *z80, gen_rt_snap_t *rt)
{
    memset(m68k, 0, sizeof(*m68k));
    for (int i = 0; i < 8; i++) {
        m68k->d[i] = C68k_GEN_Get_Reg(&C68K_GEN, C68K_D0 + i);
        m68k->a[i] = C68k_GEN_Get_Reg(&C68K_GEN, C68K_A0 + i);
    }
    m68k->pc         = C68k_GEN_Get_Reg(&C68K_GEN, C68K_PC);
    m68k->sr         = C68k_GEN_Get_Reg(&C68K_GEN, C68K_SR);
    m68k->usp        = C68k_GEN_Get_Reg(&C68K_GEN, C68K_USP);
    m68k->msp        = C68k_GEN_Get_Reg(&C68K_GEN, C68K_MSP);
    m68k->halt_state = C68K_GEN.HaltState;
    m68k->irq_line   = C68K_GEN.IRQLine;
    m68k->irq_state  = C68K_GEN.IRQState;
    m68k->icount     = C68K_GEN.ICount;

    memset(z80, 0, sizeof(*z80));
    z80->pc           = (uint16_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_PC);
    z80->sp           = (uint16_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_SP);
    z80->af           = (uint16_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_AF);
    z80->bc           = (uint16_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_BC);
    z80->de           = (uint16_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_DE);
    z80->hl           = (uint16_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_HL);
    z80->ix           = (uint16_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_IX);
    z80->iy           = (uint16_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_IY);
    z80->af2          = (uint16_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_AF2);
    z80->bc2          = (uint16_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_BC2);
    z80->de2          = (uint16_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_DE2);
    z80->hl2          = (uint16_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_HL2);
    z80->i            = (uint8_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_I);
    z80->r            = (uint8_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_R);
    z80->iff1         = (uint8_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_IFF1);
    z80->iff2         = (uint8_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_IFF2);
    z80->im           = (uint8_t)Cz80_GEN_Get_Reg(&CZ80_GEN, CZ80_IM);
    z80->halt_state   = (uint8_t)CZ80_GEN.HaltState;
    z80->irq_state    = CZ80_GEN.IRQState;
    z80->irq_line     = CZ80_GEN.IRQLine;
    z80->extra_cycles = CZ80_GEN.ExtraCycles;

    memset(rt, 0, sizeof(*rt));
    rt->z80_busreq = g_gen.z80_busreq;
    rt->z80_reset  = g_gen.z80_reset;
    rt->z80_bank   = g_gen.z80_bank;
    rt->sram_ctrl  = g_gen.sram_ctrl;
    memcpy(rt->ssf2_banks, g_gen.ssf2_banks, sizeof(rt->ssf2_banks));
    memcpy(rt->io_data, g_gen.io_data, sizeof(rt->io_data));
    memcpy(rt->io_ctrl, g_gen.io_ctrl, sizeof(rt->io_ctrl));
    memcpy(rt->io_tx, g_gen.io_tx, sizeof(rt->io_tx));
    memcpy(rt->pad_th_phase, g_gen.pad_th_phase, sizeof(rt->pad_th_phase));
    memcpy(rt->pad_th_timeout, g_gen.pad_th_timeout, sizeof(rt->pad_th_timeout));
    memcpy(rt->pad_th_latency, g_gen.pad_th_latency, sizeof(rt->pad_th_latency));
    memcpy(rt->tmss, g_gen.tmss, sizeof(rt->tmss));
    rt->z80_bus_steal = g_gen.z80_bus_steal;
    rt->refresh_frac  = g_gen.refresh_frac;
    rt->eeprom        = g_gen.eeprom;
}

static void restore_cpu_snaps(const gen_m68k_snap_t *m68k, const gen_z80_snap_t *z80,
                              const gen_rt_snap_t *rt)
{
    g_gen.z80_busreq = rt->z80_busreq;
    g_gen.z80_reset  = rt->z80_reset;
    g_gen.z80_bank   = rt->z80_bank;
    g_gen.sram_ctrl  = rt->sram_ctrl;
    memcpy(g_gen.ssf2_banks, rt->ssf2_banks, sizeof(rt->ssf2_banks));
    memcpy(g_gen.io_data, rt->io_data, sizeof(rt->io_data));
    memcpy(g_gen.io_ctrl, rt->io_ctrl, sizeof(rt->io_ctrl));
    memcpy(g_gen.io_tx, rt->io_tx, sizeof(rt->io_tx));
    memcpy(g_gen.pad_th_phase, rt->pad_th_phase, sizeof(rt->pad_th_phase));
    memcpy(g_gen.pad_th_timeout, rt->pad_th_timeout, sizeof(rt->pad_th_timeout));
    memcpy(g_gen.pad_th_latency, rt->pad_th_latency, sizeof(rt->pad_th_latency));
    memcpy(g_gen.tmss, rt->tmss, sizeof(rt->tmss));
    g_gen.z80_bus_steal = rt->z80_bus_steal;
    g_gen.refresh_frac  = rt->refresh_frac;
    g_gen.eeprom        = rt->eeprom;

    /* Rebuild ROM cache before resolving M68K PC! */
    gen_mem_rebuild_rom_map();

    C68k_GEN_Set_Reg(&C68K_GEN, C68K_SR,  m68k->sr);
    C68k_GEN_Set_Reg(&C68K_GEN, C68K_USP, m68k->usp);
    C68k_GEN_Set_Reg(&C68K_GEN, C68K_MSP, m68k->msp);
    for (int i = 0; i < 8; i++) {
        C68k_GEN_Set_Reg(&C68K_GEN, C68K_D0 + i, m68k->d[i]);
        C68k_GEN_Set_Reg(&C68K_GEN, C68K_A0 + i, m68k->a[i]);
    }
    C68k_GEN_Set_Reg(&C68K_GEN, C68K_PC, m68k->pc);
    C68K_GEN.HaltState = m68k->halt_state;
    C68K_GEN.IRQLine   = m68k->irq_line;
    C68K_GEN.IRQState  = m68k->irq_state;
    C68K_GEN.ICount    = m68k->icount;

    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_AF,   z80->af);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_BC,   z80->bc);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_DE,   z80->de);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_HL,   z80->hl);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_IX,   z80->ix);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_IY,   z80->iy);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_AF2,  z80->af2);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_BC2,  z80->bc2);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_DE2,  z80->de2);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_HL2,  z80->hl2);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_SP,   z80->sp);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_I,    z80->i);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_R,    z80->r);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_IFF1, z80->iff1);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_IFF2, z80->iff2);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_IM,   z80->im);
    Cz80_GEN_Set_Reg(&CZ80_GEN, CZ80_PC,   z80->pc);
    CZ80_GEN.HaltState   = z80->halt_state;
    CZ80_GEN.IRQState    = z80->irq_state;
    CZ80_GEN.IRQLine     = z80->irq_line;
    CZ80_GEN.ExtraCycles = z80->extra_cycles;
}

/* ================= Zero-Heap LZSS2K+RLE Codec ================= */
static bool compress_segment(const uint8_t *src, uint32_t len,
                             uint8_t *dst, uint32_t max_len, uint32_t *pos_io)
{
    uint16_t htab[256];
    for (int i = 0; i < 256; i++) htab[i] = 0xFFFFu;

    uint32_t op = *pos_io;
    uint32_t i = 0u;
    uint32_t lit_start = 0u;
    uint32_t lit_len = 0u;

    while (i < len) {
        uint32_t rle = 1u;
        uint8_t b0 = src[i];
        while (i + rle < len && rle < 66u && src[i + rle] == b0) rle++;

        uint32_t best_len = 0u;
        uint32_t best_dist = 0u;
        if (rle < 18u && i + 3u <= len) {
            uint8_t h = (uint8_t)((src[i] * 31u) ^ (src[i + 1] * 17u) ^ src[i + 2]);
            uint16_t prev_lo = htab[h];
            htab[h] = (uint16_t)(i & 0xFFFFu);
            if (prev_lo != 0xFFFFu) {
                uint32_t dist = (i - prev_lo) & 0xFFFFu;
                if (dist >= 1u && dist <= 2048u && dist <= i) {
                    uint32_t p = i - dist;
                    uint32_t ml = 0u;
                    uint32_t lim = (len - i < 18u) ? (len - i) : 18u;
                    while (ml < lim && src[p + ml] == src[i + ml]) ml++;
                    if (ml >= 3u) {
                        best_len = ml;
                        best_dist = dist;
                    }
                }
            }
        }

        if (rle >= 3u && rle >= best_len) {
            while (lit_len > 0u) {
                uint32_t chunk = (lit_len > 64u) ? 64u : lit_len;
                if (op + 1u + chunk > max_len) return false;
                dst[op++] = (uint8_t)(chunk - 1u);
                memcpy(dst + op, src + lit_start, chunk);
                op += chunk;
                lit_start += chunk;
                lit_len -= chunk;
            }
            if (op + 2u > max_len) return false;
            dst[op++] = (uint8_t)(0x40u + (rle - 3u));
            dst[op++] = b0;
            i += rle;
            lit_start = i;
        } else if (best_len >= 3u) {
            while (lit_len > 0u) {
                uint32_t chunk = (lit_len > 64u) ? 64u : lit_len;
                if (op + 1u + chunk > max_len) return false;
                dst[op++] = (uint8_t)(chunk - 1u);
                memcpy(dst + op, src + lit_start, chunk);
                op += chunk;
                lit_start += chunk;
                lit_len -= chunk;
            }
            if (op + 2u > max_len) return false;
            uint16_t code = (uint16_t)(((best_len - 3u) << 11) | (best_dist - 1u));
            dst[op++] = (uint8_t)(0x80u | (code >> 8));
            dst[op++] = (uint8_t)(code & 0xFFu);
            i += best_len;
            lit_start = i;
        } else {
            if (lit_len == 0u) lit_start = i;
            lit_len++;
            i++;
            if (lit_len == 64u) {
                if (op + 1u + 64u > max_len) return false;
                dst[op++] = 63u;
                memcpy(dst + op, src + lit_start, 64u);
                op += 64u;
                lit_len = 0u;
            }
        }
    }

    while (lit_len > 0u) {
        uint32_t chunk = (lit_len > 64u) ? 64u : lit_len;
        if (op + 1u + chunk > max_len) return false;
        dst[op++] = (uint8_t)(chunk - 1u);
        memcpy(dst + op, src + lit_start, chunk);
        op += chunk;
        lit_start += chunk;
        lit_len -= chunk;
    }

    *pos_io = op;
    return true;
}

static bool decompress_segment(const uint8_t *src, uint32_t src_len, uint32_t *ip_io,
                               uint8_t *dst, uint32_t dst_len)
{
    uint32_t ip = *ip_io;
    uint32_t op = 0u;

    while (op < dst_len) {
        if (ip >= src_len) return false;
        uint8_t tok = src[ip++];
        if (tok < 0x40u) {
            uint32_t cnt = (uint32_t)tok + 1u;
            if (ip + cnt > src_len || op + cnt > dst_len) return false;
            memcpy(dst + op, src + ip, cnt);
            ip += cnt;
            op += cnt;
        } else if (tok < 0x80u) {
            uint32_t cnt = (uint32_t)(tok - 0x40u) + 3u;
            if (ip >= src_len || op + cnt > dst_len) return false;
            uint8_t fill = src[ip++];
            memset(dst + op, fill, cnt);
            op += cnt;
        } else {
            if (ip >= src_len) return false;
            uint16_t code = (uint16_t)(((uint16_t)(tok & 0x7Fu) << 8) | src[ip++]);
            uint32_t cnt  = (uint32_t)(code >> 11) + 3u;
            uint32_t dist = (uint32_t)(code & 0x07FFu) + 1u;
            if (dist > op || op + cnt > dst_len) return false;
            for (uint32_t k = 0; k < cnt; k++) {
                dst[op] = dst[op - dist];
                op++;
            }
        }
    }
    *ip_io = ip;
    return true;
}

static uint32_t build_state_segments(state_seg_t *segs,
                                     const gen_m68k_snap_t *m68k,
                                     const gen_z80_snap_t *z80,
                                     const gen_rt_snap_t *rt)
{
    uint32_t n = 0u;
    segs[n++] = (state_seg_t){ (const uint8_t *)m68k, sizeof(*m68k) };
    segs[n++] = (state_seg_t){ (const uint8_t *)z80,  sizeof(*z80)  };
    segs[n++] = (state_seg_t){ (const uint8_t *)rt,   sizeof(*rt)   };
    segs[n++] = (state_seg_t){ (const uint8_t *)&g_vdp, sizeof(g_vdp) };
    segs[n++] = (state_seg_t){ (const uint8_t *)&g_ym,  sizeof(g_ym)  };
    segs[n++] = (state_seg_t){ (const uint8_t *)&g_psg, sizeof(g_psg) };
    segs[n++] = (state_seg_t){ g_gen_wram, sizeof(g_gen_wram) };
    segs[n++] = (state_seg_t){ g_gen_vram, sizeof(g_gen_vram) };
    segs[n++] = (state_seg_t){ g_gen_zram, sizeof(g_gen_zram) };
    if (g_gen.sram_size > 0u) {
        segs[n++] = (state_seg_t){ g_gen_sram, g_gen.sram_size };
    }
    return n;
}

uint32_t gen_save_state(uint8_t *dst, uint32_t max_len)
{
    if (!dst || max_len <= sizeof(gen_state_hdr_t)) return 0u;

    gen_m68k_snap_t m68k;
    gen_z80_snap_t  z80;
    gen_rt_snap_t   rt;
    capture_cpu_snaps(&m68k, &z80, &rt);

    state_seg_t segs[11];
    uint32_t nseg = build_state_segments(segs, &m68k, &z80, &rt);
    uint32_t raw_total = 0u;
    for (uint32_t i = 0; i < nseg; i++) raw_total += segs[i].len;

    uint32_t pos = sizeof(gen_state_hdr_t);
    for (uint32_t i = 0; i < nseg; i++) {
        if (!compress_segment(segs[i].ptr, segs[i].len, dst, max_len, &pos)) {
            return 0u;
        }
    }

    gen_state_hdr_t hdr;
    hdr.magic       = GEN_STATE_MAGIC;
    hdr.version     = GEN_STATE_VERSION;
    hdr.flags       = (g_gen.sram_size > 0u) ? 1u : 0u;
    hdr.crc32       = g_gen.crc32;
    hdr.raw_size    = raw_total;
    hdr.comp_size   = pos - (uint32_t)sizeof(gen_state_hdr_t);
    hdr.sram_size   = g_gen.sram_size;
    hdr.payload_crc = state_crc32(dst + sizeof(gen_state_hdr_t), hdr.comp_size);
    memcpy(dst, &hdr, sizeof(hdr));
    return pos;
}

bool gen_validate_state(const uint8_t *src, uint32_t len)
{
    if (!src || len < sizeof(gen_state_hdr_t)) return false;
    gen_state_hdr_t hdr;
    memcpy(&hdr, src, sizeof(hdr));
    if (hdr.magic != GEN_STATE_MAGIC || hdr.version != GEN_STATE_VERSION) return false;
    if (sizeof(hdr) + hdr.comp_size > len) return false;
    uint32_t crc = state_crc32(src + sizeof(hdr), hdr.comp_size);
    return crc == hdr.payload_crc;
}

bool gen_load_state(const uint8_t *src, uint32_t len)
{
    if (!gen_validate_state(src, len)) return false;

    gen_state_hdr_t hdr;
    memcpy(&hdr, src, sizeof(hdr));
    if (hdr.crc32 != g_gen.crc32 || hdr.sram_size != g_gen.sram_size) return false;

    gen_m68k_snap_t m68k;
    gen_z80_snap_t  z80;
    gen_rt_snap_t   rt;

    state_seg_t segs[11];
    uint32_t nseg = build_state_segments(segs, &m68k, &z80, &rt);
    uint32_t ip  = sizeof(hdr);
    uint32_t end = sizeof(hdr) + hdr.comp_size;

    for (uint32_t i = 0; i < nseg; i++) {
        if (!decompress_segment(src, end, &ip, (uint8_t *)(uintptr_t)segs[i].ptr, segs[i].len)) {
            return false;
        }
    }

    restore_cpu_snaps(&m68k, &z80, &rt);
    gen_vdp_rebuild_palette();
    gen_vdp_rebuild_sat_cache();
    gen_ym_post_load();
    gen_vdp_update_irqs();
    return true;
}

uint32_t gen_save_state_scratch(const uint8_t **buf_out, uint32_t max_len)
{
    /* Preserve current 68K logical PC before reusing g_gen_rom_cache as scratch! */
    s_scratch_saved_pc = C68k_GEN_Get_Reg(&C68K_GEN, C68K_PC);
    uint32_t cap = (uint32_t)sizeof(g_gen_rom_cache);
    if (max_len < cap) cap = max_len;
    uint8_t *scratch = (uint8_t *)g_gen_rom_cache;
    uint32_t len = gen_save_state(scratch, cap);
    if (buf_out) *buf_out = (len > 0u) ? scratch : NULL;
    return len;
}

void gen_save_state_scratch_done(void)
{
    gen_mem_rebuild_rom_map();
    C68k_GEN_Set_Reg(&C68K_GEN, C68K_PC, s_scratch_saved_pc);
}
