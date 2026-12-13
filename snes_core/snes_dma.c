#include "snes_internal.h"

/* Transfer patterns for DMAP bits [2:0] (length + B-bus byte offsets) */
static const uint8_t dma_unit_len[8] = { 1, 2, 2, 4, 4, 4, 2, 4 };
static const uint8_t dma_unit_off[8][4] = {
    { 0, 0, 0, 0 }, /* Mode 0: 1 reg write once */
    { 0, 1, 0, 1 }, /* Mode 1: 2 regs write once (L, H) */
    { 0, 0, 0, 0 }, /* Mode 2: 1 reg write twice */
    { 0, 0, 1, 1 }, /* Mode 3: 2 regs write twice each */
    { 0, 1, 2, 3 }, /* Mode 4: 4 regs write once */
    { 0, 1, 0, 1 }, /* Mode 5: 2 regs alternating */
    { 0, 0, 0, 0 }, /* Mode 6: mirror of mode 2 */
    { 0, 0, 1, 1 }, /* Mode 7: mirror of mode 3 */
};

void snes_dma_reset(void)
{
    for (int i = 0; i < 8; i++) {
        g_dma[i].dmap      = 0xFFu;
        g_dma[i].bbad      = 0xFFu;
        g_dma[i].a1t       = 0xFFFFu;
        g_dma[i].a1b       = 0xFFu;
        g_dma[i].das       = 0xFFFFu;
        g_dma[i].dasb      = 0xFFu;
        g_dma[i].a2a       = 0xFFFFu;
        g_dma[i].ntrl      = 0xFFu;
        g_dma[i].unused    = 0xFFu;
        g_dma[i].hdma_do   = 0u;
        g_dma[i].hdma_term = 0u;
    }
}

uint8_t snes_dma_read(uint16_t addr)
{
    uint8_t ch = (uint8_t)((addr >> 4) & 7u);
    snes_dma_ch_t *d = &g_dma[ch];
    switch (addr & 0x0Fu) {
        case 0x0: return d->dmap;
        case 0x1: return d->bbad;
        case 0x2: return (uint8_t)(d->a1t & 0xFFu);
        case 0x3: return (uint8_t)(d->a1t >> 8);
        case 0x4: return d->a1b;
        case 0x5: return (uint8_t)(d->das & 0xFFu);
        case 0x6: return (uint8_t)(d->das >> 8);
        case 0x7: return d->dasb;
        case 0x8: return (uint8_t)(d->a2a & 0xFFu);
        case 0x9: return (uint8_t)(d->a2a >> 8);
        case 0xA: return d->ntrl;
        case 0xB:
        case 0xF: return d->unused;
        default:  return g_cpu.mdr;
    }
}

void snes_dma_write(uint16_t addr, uint8_t val)
{
    uint8_t ch = (uint8_t)((addr >> 4) & 7u);
    snes_dma_ch_t *d = &g_dma[ch];
    switch (addr & 0x0Fu) {
        case 0x0: d->dmap = val; break;
        case 0x1: d->bbad = val; break;
        case 0x2: d->a1t  = (uint16_t)((d->a1t & 0xFF00u) | val); break;
        case 0x3: d->a1t  = (uint16_t)((d->a1t & 0x00FFu) | ((uint16_t)val << 8)); break;
        case 0x4: d->a1b  = val; break;
        case 0x5: d->das  = (uint16_t)((d->das & 0xFF00u) | val); break;
        case 0x6: d->das  = (uint16_t)((d->das & 0x00FFu) | ((uint16_t)val << 8)); break;
        case 0x7: d->dasb = val; break;
        case 0x8: d->a2a  = (uint16_t)((d->a2a & 0xFF00u) | val); break;
        case 0x9: d->a2a  = (uint16_t)((d->a2a & 0x00FFu) | ((uint16_t)val << 8)); break;
        case 0xA: d->ntrl = val; break;
        case 0xB:
        case 0xF: d->unused = val; break;
        default:  break;
    }
}

static inline bool is_wram_addr(uint32_t addr)
{
    uint8_t bank = (uint8_t)(addr >> 16);
    if (bank == 0x7Eu || bank == 0x7Fu) return true;
    if ((bank & 0x7Fu) < 0x40u && (addr & 0xFFFFu) < 0x2000u) return true;
    return false;
}

static inline uint8_t bbus_read(uint8_t reg)
{
    if (reg >= 0x40u && reg <= 0x7Fu) {
        return snes_smp_port_read((uint8_t)(reg & 3u));
    }
    if (reg == 0x80u) {
        uint8_t v = g_wram[g_cpu.wram_addr & 0x1FFFFu];
        g_cpu.wram_addr = (g_cpu.wram_addr + 1u) & 0x1FFFFu;
        return v;
    }
    if (reg <= 0x3Fu) {
        return snes_ppu_read((uint16_t)(0x2100u + reg));
    }
    return g_cpu.mdr;
}

static inline void bbus_write(uint8_t reg, uint8_t val)
{
    if (reg >= 0x40u && reg <= 0x7Fu) {
        snes_smp_port_write((uint8_t)(reg & 3u), val);
        return;
    }
    if (reg == 0x80u) {
        g_wram[g_cpu.wram_addr & 0x1FFFFu] = val;
        g_cpu.wram_addr = (g_cpu.wram_addr + 1u) & 0x1FFFFu;
        return;
    }
    if (reg == 0x81u) {
        g_cpu.wram_addr = (g_cpu.wram_addr & 0x1FF00u) | val;
        return;
    }
    if (reg == 0x82u) {
        g_cpu.wram_addr = (g_cpu.wram_addr & 0x100FFu) | ((uint32_t)val << 8);
        return;
    }
    if (reg == 0x83u) {
        g_cpu.wram_addr = (g_cpu.wram_addr & 0x0FFFFu) | (((uint32_t)val & 1u) << 16);
        return;
    }
    if (reg <= 0x3Fu) {
        snes_ppu_write((uint16_t)(0x2100u + reg), val);
    }
}

void snes_dma_run(uint8_t mask)
{
    if (mask == 0u) return;
    g_cpu.cycles += 8; /* DMA init overhead */

    for (int ch = 0; ch < 8; ch++) {
        if (!(mask & (1u << ch))) continue;
        snes_dma_ch_t *d = &g_dma[ch];
        uint32_t count = (d->das == 0u) ? 65536u : (uint32_t)d->das;
        uint8_t mode = d->dmap & 7u;
        int16_t step = (d->dmap & 0x08u) ? 0 : ((d->dmap & 0x10u) ? -1 : 1);
        bool b_to_a = (d->dmap & 0x80u) != 0u;
        uint32_t bank_base = (uint32_t)d->a1b << 16;

        g_cpu.cycles += 8; /* Per-channel overhead */

        /* Fast-path for standard CPU->VRAM (BBAD=$18, Mode 1, step=+1) — accounts for ~85% of SNES DMA! */
        if (!b_to_a && d->bbad == 0x18u && mode == 1u && step == 1 && (g_ppu.vmain & 0x0Cu) == 0u) {
            uint32_t inc_tbl[4] = { 1, 32, 128, 128 };
            uint32_t v_inc = inc_tbl[g_ppu.vmain & 3u];
            uint8_t  inc_hi = (g_ppu.vmain & 0x80u) != 0u;
            uint16_t vaddr = g_ppu.vmaddr;
            uint16_t a_ptr = d->a1t;
            uint32_t rem = count;

            if (inc_hi && (rem >= 2u)) {
                while (rem >= 2u) {
                    uint8_t lo = snes_read8(bank_base | a_ptr);
                    a_ptr = (uint16_t)(a_ptr + 1u);
                    uint8_t hi = snes_read8(bank_base | a_ptr);
                    a_ptr = (uint16_t)(a_ptr + 1u);
                    uint32_t voff = ((uint32_t)(vaddr & 0x7FFFu)) << 1;
                    g_vram[voff]     = lo;
                    g_vram[voff + 1] = hi;
                    g_vram_tile_meta[voff >> 5] = 3u;
                    vaddr = (uint16_t)(vaddr + v_inc);
                    rem -= 2u;
                }
            }
            while (rem > 0u) {
                uint8_t b = snes_read8(bank_base | a_ptr);
                a_ptr = (uint16_t)(a_ptr + 1u);
                uint32_t idx = (count - rem) & 1u;
                uint32_t voff = ((uint32_t)(vaddr & 0x7FFFu)) << 1;
                g_vram_tile_meta[voff >> 5] = 3u;
                if (idx == 0u) {
                    g_vram[voff] = b;
                    if (!inc_hi) vaddr = (uint16_t)(vaddr + v_inc);
                } else {
                    g_vram[voff + 1] = b;
                    if (inc_hi) vaddr = (uint16_t)(vaddr + v_inc);
                }
                rem--;
            }
            g_ppu.vmaddr = vaddr;
            d->a1t = a_ptr;
            d->das = 0;
            g_cpu.cycles += (int32_t)(count * 8u);
            continue;
        }

        for (uint32_t i = 0; i < count; i++) {
            uint8_t reg = (uint8_t)(d->bbad + dma_unit_off[mode][i & 3u]);
            uint32_t a_addr = bank_base | d->a1t;

            /* Hardware ignores WRAM <-> $2180 transfers */
            bool illegal_wram = (reg == 0x80u) && is_wram_addr(a_addr);
            if (!illegal_wram) {
                if (!b_to_a) {
                    uint8_t val = snes_read8(a_addr);
                    bbus_write(reg, val);
                } else {
                    uint8_t val = bbus_read(reg);
                    snes_write8(a_addr, val);
                }
            }
            d->a1t = (uint16_t)(d->a1t + step);
        }
        d->das = 0;
        g_cpu.cycles += (int32_t)(count * 8u);
    }
}

void snes_hdma_init(void)
{
    uint8_t mask = g_cpu.hdmaen;
    for (int ch = 0; ch < 8; ch++) {
        snes_dma_ch_t *d = &g_dma[ch];
        d->hdma_do = 0u;
        d->hdma_term = 0u;
        if (!(mask & (1u << ch))) continue;

        d->a2a = d->a1t;
        uint32_t bank = (uint32_t)d->a1b << 16;
        d->ntrl = snes_read8(bank | d->a2a);
        d->a2a++;

        if (d->ntrl == 0u) {
            d->hdma_term = 1u;
            continue;
        }
        if (d->dmap & 0x40u) {
            uint8_t lo = snes_read8(bank | d->a2a); d->a2a++;
            uint8_t hi = snes_read8(bank | d->a2a); d->a2a++;
            d->das = (uint16_t)(lo | ((uint16_t)hi << 8));
            g_cpu.cycles += 16;
        }
        d->hdma_do = 1u;
        g_cpu.cycles += 16;
    }
}

void snes_hdma_run(void)
{
    uint8_t mask = g_cpu.hdmaen;
    if (mask == 0u) return;

    for (int ch = 0; ch < 8; ch++) {
        if (!(mask & (1u << ch))) continue;
        snes_dma_ch_t *d = &g_dma[ch];
        if (d->hdma_term) continue;

        if (d->hdma_do) {
            uint8_t mode = d->dmap & 7u;
            uint8_t len = dma_unit_len[mode];
            bool indirect = (d->dmap & 0x40u) != 0u;
            bool b_to_a = (d->dmap & 0x80u) != 0u;
            uint32_t bank = indirect ? ((uint32_t)d->dasb << 16) : ((uint32_t)d->a1b << 16);

            for (uint8_t i = 0; i < len; i++) {
                uint8_t reg = (uint8_t)(d->bbad + dma_unit_off[mode][i]);
                uint16_t ptr = indirect ? d->das++ : d->a2a++;
                if (!b_to_a) {
                    uint8_t val = snes_read8(bank | ptr);
                    bbus_write(reg, val);
                } else {
                    uint8_t val = bbus_read(reg);
                    snes_write8(bank | ptr, val);
                }
                g_cpu.cycles += 8;
            }
        }

        d->ntrl--;
        d->hdma_do = (d->ntrl & 0x80u) ? 1u : 0u;

        if ((d->ntrl & 0x7Fu) == 0u) {
            uint32_t bank = (uint32_t)d->a1b << 16;
            d->ntrl = snes_read8(bank | d->a2a);
            d->a2a++;
            if (d->ntrl == 0u) {
                d->hdma_term = 1u;
                d->hdma_do = 0u;
                continue;
            }
            if (d->dmap & 0x40u) {
                uint8_t lo = snes_read8(bank | d->a2a); d->a2a++;
                uint8_t hi = snes_read8(bank | d->a2a); d->a2a++;
                d->das = (uint16_t)(lo | ((uint16_t)hi << 8));
                g_cpu.cycles += 16;
            }
            d->hdma_do = 1u;
            g_cpu.cycles += 8;
        }
    }
}
