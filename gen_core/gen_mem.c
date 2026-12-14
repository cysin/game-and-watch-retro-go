/*
 * gen_mem.c — Sega Genesis / Mega Drive Memory Bus, 16 KB Paged LZ4-HC .mdx Cache,
 *             Mappers (SRAM, SSF2, I2C EEPROM, J-Cart), I/O 3/6-Button Pads & Z80 Bus
 */

#include "gen_internal.h"

/* ================= Global Memory Instances ================= */
GEN_DTCM gen_state_t  g_gen;
GEN_DTCM gen_vdp_t    g_vdp;
GEN_DTCM gen_ym2612_t g_ym;
GEN_DTCM gen_psg_t    g_psg;
GEN_DTCM uint8_t      g_gen_zram[8192];

uint8_t  g_gen_wram[65536];
uint8_t  g_gen_vram[65536];
uint8_t  g_gen_sram[65536];
uint8_t  g_gen_rom_cache[GEN_CACHE_SLOTS][GEN_PAGE_SIZE + GEN_PAGE_GUARD];
int16_t  g_gen_aud_ym[1088];
int16_t  g_gen_aud_psg[1088];

/* ================= CRC32 Helper (Standard IEEE 802.3) ================= */
static uint32_t gen_crc32_calc(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
        }
    }
    return ~crc;
}

/* ================= Built-In EEPROM & Special Cart Table ================= */
typedef struct {
    const char *product_code;
    uint16_t    flags;
    uint32_t    sram_start;
    uint32_t    sram_end;
    uint8_t     eeprom_type; /* 1=24C01, 2=24C02..16, 3=24C64/65 */
    uint8_t     scl_bit;
    uint8_t     sda_in_bit;
    uint8_t     sda_out_bit;
} gen_cart_db_t;

static const GEN_FLASH_CONST gen_cart_db_t k_cart_db[] = {
    /* Sega / Westone X24C01 */
    { "G-4060",   MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 1u, 0u, 0u }, /* Wonder Boy in Monster World */
    { "00004076", MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 1u, 0u, 0u }, /* Evander Holyfield */
    { "MK-1215",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 1u, 0u, 0u }, /* Evander Holyfield US */
    { "G-4524",   MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 1u, 0u, 0u }, /* Ninja Burai Densetsu */
    { "T-12046",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 1u, 0u, 0u }, /* Mega Man: The Wily Wars */
    { "T-12053",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 1u, 0u, 0u }, /* Rockman Mega World */
    /* EA X24C01 (SCL bit 6, SDA bit 7 @ 0x200001) */
    { "T-50176",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 6u, 7u, 7u }, /* Rings of Power */
    { "T-50396",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 6u, 7u, 7u }, /* NHLPA Hockey 93 */
    { "T-50446",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 6u, 7u, 7u }, /* John Madden 93 */
    { "T-50606",  MDX_FLAG_EEPROM_24C01, 0x200000u, 0x200001u, 1u, 6u, 7u, 7u }, /* Bill Walsh College FB */
    /* Acclaim X24C02 / 24C16 / 24C65 */
    { "T-081326", MDX_FLAG_EEPROM_24C02, 0x200000u, 0x200001u, 2u, 1u, 0u, 0u }, /* NBA Jam */
    { "T-81033",  MDX_FLAG_EEPROM_24C02, 0x200000u, 0x200001u, 2u, 1u, 0u, 0u }, /* NBA Jam JP */
    { "T-81406",  MDX_FLAG_EEPROM_24C02, 0x200000u, 0x200001u, 2u, 8u, 0u, 0u }, /* NBA Jam TE */
    { "T-81586",  MDX_FLAG_EEPROM_24C02, 0x200000u, 0x200001u, 3u, 8u, 0u, 0u }, /* College Slam */
    { "T-81576",  MDX_FLAG_EEPROM_24C02, 0x200000u, 0x200001u, 3u, 8u, 0u, 0u }, /* Frank Thomas Big Hurt */
    /* Codemasters J-Cart + EEPROM */
    { "T-120106", MDX_FLAG_EEPROM_24C02 | MDX_FLAG_JCART, 0x300000u, 0x380001u, 2u, 9u, 8u, 7u }, /* Micro Machines 2 */
    { "T-120096", MDX_FLAG_EEPROM_24C02 | MDX_FLAG_JCART, 0x300000u, 0x380001u, 2u, 9u, 8u, 7u }, /* Micro Machines Military */
    { "00000000", MDX_FLAG_JCART, 0u, 0u, 0u, 0u, 0u, 0u }, /* sentinel placeholder */
    /* SSF2 >4 MB mapper */
    { "T-12056",  MDX_FLAG_SSF2, 0u, 0u, 0u, 0u, 0u, 0u }, /* Super Street Fighter II */
    { "MK-12056", MDX_FLAG_SSF2, 0u, 0u, 0u, 0u, 0u, 0u }
};

/* ================= Fast Zero-Heap LZ4 Block Decompressor ================= */
static uint32_t gen_lz4_decompress(const uint8_t *src, uint32_t src_len,
                                   uint8_t *dst, uint32_t dst_cap)
{
    const uint8_t *ip   = src;
    const uint8_t *iend = src + src_len;
    uint8_t       *op   = dst;
    uint8_t       *oend = dst + dst_cap;

    while (ip < iend && op < oend) {
        uint32_t token = *ip++;
        uint32_t lit_len = token >> 4;
        if (lit_len == 15u) {
            uint8_t s;
            do {
                if (ip >= iend) return (uint32_t)(op - dst);
                s = *ip++;
                lit_len += s;
            } while (s == 255u);
        }
        if (lit_len > (uint32_t)(iend - ip)) lit_len = (uint32_t)(iend - ip);
        if (lit_len > (uint32_t)(oend - op)) lit_len = (uint32_t)(oend - op);
        if (lit_len > 0u) {
            memcpy(op, ip, lit_len);
            ip += lit_len;
            op += lit_len;
        }
        if (ip >= iend || op >= oend) break;

        if ((uint32_t)(iend - ip) < 2u) break;
        uint32_t offset = (uint32_t)ip[0] | ((uint32_t)ip[1] << 8);
        ip += 2;
        if (offset == 0u || offset > (uint32_t)(op - dst)) break;

        uint32_t match_len = (token & 0x0Fu) + 4u;
        if ((token & 0x0Fu) == 15u) {
            uint8_t s;
            do {
                if (ip >= iend) break;
                s = *ip++;
                match_len += s;
            } while (s == 255u);
        }
        if (match_len > (uint32_t)(oend - op)) match_len = (uint32_t)(oend - op);

        const uint8_t *ref = op - offset;
        while (match_len--) {
            *op++ = *ref++;
        }
    }
    return (uint32_t)(op - dst);
}

/* ================= ROM Page Loading & 24-Slot LRU Cache ================= */
static void gen_copy_raw_swapped(uint8_t *dst, uint32_t rom_off, uint32_t len)
{
    for (uint32_t i = 0; i + 1u < len; i += 2u) {
        uint32_t o = rom_off + i;
        uint8_t hi = (o < g_gen.rom_blob_size) ? g_gen.rom_blob[o] : 0u;
        uint8_t lo = (o + 1u < g_gen.rom_blob_size) ? g_gen.rom_blob[o + 1u] : 0u;
        dst[i]      = lo;
        dst[i + 1u] = hi;
    }
}

static bool gen_page_is_trapped(uint32_t log_page)
{
    uint32_t page_start = log_page << GEN_PAGE_SHIFT;
    uint32_t page_end   = page_start + GEN_PAGE_SIZE - 1u;

    if ((g_gen.cart_flags & MDX_FLAG_SRAM) && (g_gen.sram_ctrl & 1u)) {
        if (page_end >= g_gen.sram_start && page_start <= g_gen.sram_end)
            return true;
    }
    if (g_gen.eeprom.type != 0u) {
        if (page_end >= g_gen.sram_start && page_start <= g_gen.sram_end)
            return true;
    }
    if (g_gen.cart_flags & MDX_FLAG_JCART) {
        if (log_page == (0x38FFFEu >> GEN_PAGE_SHIFT))
            return true;
    }
    return false;
}

static uint32_t gen_map_logical_to_phys_page(uint32_t log_page)
{
    uint32_t phys = log_page;
    if (g_gen.cart_flags & MDX_FLAG_SSF2) {
        uint32_t bank = g_gen.ssf2_banks[(log_page >> 5) & 7u];
        phys = (bank << 5) | (log_page & 31u);
    }
    if (g_gen.num_pages == 0u) return 0u;
    if (phys >= g_gen.num_pages) {
        /* Power-of-2 mirror or modulo wrap */
        if ((g_gen.num_pages & (g_gen.num_pages - 1u)) == 0u) {
            phys &= (g_gen.num_pages - 1u);
        } else {
            phys %= g_gen.num_pages;
        }
    }
    return phys;
}

static void gen_apply_rom_cheats_to_slot(uint8_t *slot_buf, uint32_t log_page)
{
    if (!g_gen.rom_cheat_active) return;
    uint32_t base = log_page << GEN_PAGE_SHIFT;
    uint32_t end  = base + GEN_PAGE_SIZE + GEN_PAGE_GUARD;

    if (log_page == 0u && g_gen.auto_csum_active) {
        slot_buf[0x018Eu] = (uint8_t)(g_gen.auto_csum_val & 0xFFu);
        slot_buf[0x018Fu] = (uint8_t)(g_gen.auto_csum_val >> 8);
    }

    for (uint32_t i = 0; i < GEN_MAX_CHEATS; i++) {
        const gen_cheat_t *c = &g_gen.cheats[i];
        if (!c->enabled) continue;
        if (c->addr < 0x00400000u && c->addr >= base && c->addr < end) {
            uint32_t off = c->addr - base;
            if (c->is_byte) {
                if ((off ^ 1u) < GEN_PAGE_SIZE + GEN_PAGE_GUARD)
                    slot_buf[off ^ 1u] = (uint8_t)c->val;
            } else {
                off &= ~1u;
                if (off + 1u < GEN_PAGE_SIZE + GEN_PAGE_GUARD) {
                    slot_buf[off]      = (uint8_t)(c->val & 0xFFu);
                    slot_buf[off + 1u] = (uint8_t)(c->val >> 8);
                }
            }
        }
    }
}

/* Load logical 16 KB page (0..255) into cache and return pre-byteswapped pointer */
static const uint8_t *gen_rom_get_logical_page(uint32_t log_page, bool allow_fast_map)
{
    log_page &= 0xFFu;
    uint32_t phys_page = gen_map_logical_to_phys_page(log_page);

    /* Key slot by (log_page) when SSF2/cheats active, or phys_page normally.
     * Keying by (phys_page | (log_page << 16)) isn't needed in int16_t; using
     * key = (int16_t)log_page guarantees 1:1 mapping with C68K.Fetch[log_page]! */
    int16_t key = (int16_t)log_page;

    /* Fast check: already cached? */
    for (uint32_t s = 0; s < GEN_CACHE_SLOTS; s++) {
        if (g_gen.cache_page_of_slot[s] == key) {
            g_gen.cache_lru[s] = ++g_gen.cache_tick;
            g_gen.stats.cache_hits++;
            if (allow_fast_map && !gen_page_is_trapped(log_page)) {
                C68K_GEN.Fetch[log_page] = (uintptr_t)g_gen_rom_cache[s];
            }
            return g_gen_rom_cache[s];
        }
    }

    /* Cache miss — pick LRU victim, NEVER evicting active PC's FetchLo slot! */
    g_gen.stats.cache_misses++;
    uint32_t victim = 0u;
    uint32_t best_lru = 0xFFFFFFFFu;
    uintptr_t pinned = C68K_GEN.FetchLo;

    for (uint32_t s = 0; s < GEN_CACHE_SLOTS; s++) {
        if ((uintptr_t)g_gen_rom_cache[s] == pinned) continue;
        if (g_gen.cache_page_of_slot[s] < 0) {
            victim = s;
            break;
        }
        if (g_gen.cache_lru[s] < best_lru) {
            best_lru = g_gen.cache_lru[s];
            victim = s;
        }
    }

    /* Unmap previous logical page occupying this slot */
    int16_t old_lp = g_gen.cache_page_of_slot[victim];
    if (old_lp >= 0 && old_lp < 256) {
        if (C68K_GEN.Fetch[old_lp] == (uintptr_t)g_gen_rom_cache[victim]) {
            C68K_GEN.Fetch[old_lp] = 0u;
        }
    }

    uint8_t *dst = g_gen_rom_cache[victim];

    /* Fill main 16 KB page */
    if (g_gen.is_mdx && g_gen.mdx_pages != NULL) {
        const mdx_page_desc_t *d = &g_gen.mdx_pages[phys_page];
        const uint8_t *src = g_gen.rom_blob + d->offset;
        if (d->flags & MDX_PAGE_LZ4) {
            uint32_t n = gen_lz4_decompress(src, d->comp_size, dst, GEN_PAGE_SIZE);
            if (n < GEN_PAGE_SIZE) memset(dst + n, 0, GEN_PAGE_SIZE - n);
        } else {
            uint32_t n = d->comp_size < GEN_PAGE_SIZE ? d->comp_size : GEN_PAGE_SIZE;
            memcpy(dst, src, n);
            if (n < GEN_PAGE_SIZE) memset(dst + n, 0, GEN_PAGE_SIZE - n);
        }
    } else {
        gen_copy_raw_swapped(dst, phys_page << GEN_PAGE_SHIFT, GEN_PAGE_SIZE);
    }

    /* Fill 16-byte guard tail from next logical page so multi-word 68K opcodes
     * straddling a 16 KB boundary execute cleanly without crossing unmapped RAM */
    uint32_t next_lp = (log_page + 1u) & 0xFFu;
    uint32_t next_pp = gen_map_logical_to_phys_page(next_lp);
    bool guard_filled = false;
    for (uint32_t s = 0; s < GEN_CACHE_SLOTS; s++) {
        if (s != victim && g_gen.cache_page_of_slot[s] == (int16_t)next_lp) {
            memcpy(dst + GEN_PAGE_SIZE, g_gen_rom_cache[s], GEN_PAGE_GUARD);
            guard_filled = true;
            break;
        }
    }
    if (!guard_filled) {
        if (g_gen.is_mdx && g_gen.mdx_pages != NULL) {
            const mdx_page_desc_t *dn = &g_gen.mdx_pages[next_pp];
            const uint8_t *srcn = g_gen.rom_blob + dn->offset;
            if (dn->flags & MDX_PAGE_LZ4) {
                uint32_t n = gen_lz4_decompress(srcn, dn->comp_size,
                                                dst + GEN_PAGE_SIZE, GEN_PAGE_GUARD);
                if (n < GEN_PAGE_GUARD)
                    memset(dst + GEN_PAGE_SIZE + n, 0, GEN_PAGE_GUARD - n);
            } else {
                memcpy(dst + GEN_PAGE_SIZE, srcn, GEN_PAGE_GUARD);
            }
        } else {
            gen_copy_raw_swapped(dst + GEN_PAGE_SIZE, next_pp << GEN_PAGE_SHIFT,
                                 GEN_PAGE_GUARD);
        }
    }

    /* Apply active ROM cheats directly to the writable RAM slot (0 XIP writes!) */
    gen_apply_rom_cheats_to_slot(dst, log_page);

    g_gen.cache_page_of_slot[victim] = key;
    g_gen.cache_lru[victim] = ++g_gen.cache_tick;

    if (allow_fast_map && !gen_page_is_trapped(log_page)) {
        C68K_GEN.Fetch[log_page] = (uintptr_t)dst;
    }
    return dst;
}

const uint8_t *gen_rom_get_page(uint32_t phys_page)
{
    return gen_rom_get_logical_page(phys_page & 0xFFu, false);
}

void gen_mem_rebuild_rom_map(void)
{
    for (uint32_t i = 0; i < 256u; i++) {
        C68K_GEN.Fetch[i] = 0u;
    }
    for (uint32_t s = 0; s < GEN_CACHE_SLOTS; s++) {
        g_gen.cache_page_of_slot[s] = -1;
        g_gen.cache_lru[s] = 0u;
    }
    /* Force C68K to re-resolve PC on the next instruction if called mid-Exec */
    C68K_GEN.FetchSpan = 0u;
}

static void gen_mem_unmap_trapped_pages(void)
{
    for (uint32_t lp = 0; lp < 256u; lp++) {
        if (gen_page_is_trapped(lp)) {
            C68K_GEN.Fetch[lp] = 0u;
        } else {
            /* Re-link if still resident in cache */
            for (uint32_t s = 0; s < GEN_CACHE_SLOTS; s++) {
                if (g_gen.cache_page_of_slot[s] == (int16_t)lp) {
                    C68K_GEN.Fetch[lp] = (uintptr_t)g_gen_rom_cache[s];
                    break;
                }
            }
        }
    }
    C68K_GEN.FetchSpan = 0u;
}

/* Called by c68k_gen_set_pc() when PC lands on an uncached ROM or non-RAM region */
void gen_m68k_fetch_miss(c68k_struc *cpu, UINT32 pc)
{
    pc &= 0x00FFFFFEu;
    if (pc < 0x00400000u) {
        uint32_t lp = pc >> GEN_PAGE_SHIFT;
        const uint8_t *pg = gen_rom_get_logical_page(lp, true);
        cpu->BasePC    = (uintptr_t)pg - (uintptr_t)(pc & 0x003FC000u);
        cpu->FetchLo   = (uintptr_t)pg;
        cpu->FetchSpan = GEN_PAGE_SIZE;
        cpu->PC        = cpu->BasePC + (uintptr_t)pc;
        return;
    }
    if (pc >= 0x00E00000u) {
        uintptr_t wram = (uintptr_t)g_gen_wram;
        cpu->BasePC    = wram - (uintptr_t)(pc & 0x00FF0000u);
        cpu->FetchLo   = wram;
        cpu->FetchSpan = 65536u;
        cpu->PC        = cpu->BasePC + (uintptr_t)pc;
        return;
    }
    /* Fallback: invalid fetch region -> point safely to page 0 */
    const uint8_t *pg0 = gen_rom_get_logical_page(0u, false);
    cpu->BasePC    = (uintptr_t)pg0;
    cpu->FetchLo   = (uintptr_t)pg0;
    cpu->FetchSpan = GEN_PAGE_SIZE;
    cpu->PC        = (uintptr_t)pg0;
}

/* ================= I2C EEPROM (PicoDrive X24C01 / X24C02+ Distilled) ================= */
static void gen_eeprom_step(uint32_t d)
{
    gen_eeprom_t *e = &g_gen.eeprom;
    uint32_t sreg  = e->state;
    uint32_t saddr = e->addr & 0x1FFFu;
    uint32_t scyc  = e->bit_cnt;
    uint32_t ssa   = e->slave;
    uint32_t etype = e->type; /* 1=24C01, 2=24C02..16, 3=24C64/65 */

    if ((sreg & d & 2u) != 0u) {
        /* SCL high */
        if ((sreg & 1u) && !(d & 1u)) {
            /* START condition */
            scyc = 0u;
            sreg |= 8u;
        } else if (!(sreg & 1u) && (d & 1u)) {
            /* STOP condition */
            sreg &= ~8u;
        }
    } else if ((sreg & 8u) && !(sreg & 2u) && (d & 2u)) {
        /* SCL rising edge */
        scyc++;
        if (etype >= 2u) {
            if ((ssa & 1u) && scyc == 18u) {
                scyc = 9u;
                saddr = (saddr + 1u) & 0x1FFFu;
            } else if (etype == 2u && scyc == 27u) {
                scyc = 18u;
            } else if (scyc == 36u) {
                scyc = 27u;
            }
        } else {
            if (scyc == 18u) {
                scyc = 9u;
                if (saddr & 1u) saddr = (saddr + 2u) & 0xFFu;
            }
        }
    } else if ((sreg & 8u) && (sreg & 2u) && !(d & 2u)) {
        /* SCL falling edge */
        if (etype >= 2u) {
            if (scyc == 9u || scyc == 18u || scyc == 27u) {
                /* ACK cycle */
            } else if ((etype == 3u && scyc > 27u) || (etype == 2u && scyc > 18u)) {
                if (!(ssa & 1u)) {
                    uint8_t *pm = &g_gen_sram[saddr & 0x1FFFu];
                    *pm = (uint8_t)((*pm << 1) | (d & 1u));
                    if (scyc == 26u || scyc == 35u) {
                        saddr = (saddr & ~0xFu) | ((saddr + 1u) & 0xFu);
                    }
                    g_gen.sram_dirty = 1u;
                }
            } else if (scyc > 9u) {
                if (!(ssa & 1u)) {
                    saddr = ((saddr << 1) | (d & 1u)) & ((etype == 2u) ? 0xFFu : 0x1FFFu);
                    if (scyc == 17u && etype == 2u) {
                        saddr = (saddr & 0xFFu) | ((ssa << 7) & 0x700u);
                    }
                }
            } else {
                ssa = ((ssa << 1) | (d & 1u)) & 0xFFu;
            }
        } else {
            if (scyc == 9u) {
                /* ACK */
            } else if (scyc > 9u) {
                if (!(saddr & 1u)) {
                    uint8_t *pm = &g_gen_sram[(saddr >> 1) & 0x7Fu];
                    *pm = (uint8_t)((*pm << 1) | (d & 1u));
                    if (scyc == 17u) {
                        saddr = (saddr & 0xF9u) | ((saddr + 2u) & 6u);
                    }
                    g_gen.sram_dirty = 1u;
                }
            } else {
                saddr = ((saddr << 1) | (d & 1u)) & 0xFFu;
            }
        }
    }

    sreg = (sreg & ~3u) | (d & 3u);
    e->state   = (uint8_t)sreg;
    e->bit_cnt = (uint8_t)scyc;
    e->slave   = (uint8_t)ssa;
    e->addr    = (uint16_t)saddr;
}

static void gen_eeprom_upd_pending(uint16_t d)
{
    gen_eeprom_t *e = &g_gen.eeprom;
    uint8_t sreg = (uint8_t)(e->state & ~0xC0u);
    sreg |= (uint8_t)(((d >> e->scl_bit) & 1u) << 7);
    sreg |= (uint8_t)(((d >> e->sda_in_bit) & 1u) << 6);
    e->state = sreg;
}

static void gen_eeprom_write16(uint16_t d)
{
    uint32_t now = gen_m68k_cycles_now();
    gen_eeprom_t *e = &g_gen.eeprom;
    if ((uint32_t)(now - e->last_cyc) < 16u) {
        gen_eeprom_upd_pending(d);
    } else {
        uint8_t prev = e->state;
        gen_eeprom_step(prev >> 6);
        gen_eeprom_upd_pending(d);
        if ((prev ^ e->state) & 0xC0u) e->last_cyc = now;
    }
}

static uint16_t gen_eeprom_read16(void)
{
    gen_eeprom_t *e = &g_gen.eeprom;
    gen_eeprom_step(e->state >> 6);

    uint32_t sreg  = e->state;
    uint32_t saddr = e->addr & 0x1FFFu;
    uint32_t scyc  = e->bit_cnt;
    uint32_t ssa   = e->slave;
    uint32_t interval = gen_m68k_cycles_now() - e->last_cyc;
    uint32_t bit = (sreg >> 6) & 1u;

    if (!(sreg & 0x80u) && interval >= 24u) scyc++;

    if (!(sreg & 8u)) {
        /* Idle */
    } else if (scyc == 9u || scyc == 18u || scyc == 27u) {
        bit = 0u; /* ACK */
    } else if (scyc > 9u && scyc < 18u) {
        uint32_t shift = 17u - scyc;
        if (e->type >= 2u) {
            if (ssa & 1u) bit = (g_gen_sram[saddr & 0x1FFFu] >> shift) & 1u;
        } else {
            if (saddr & 1u) bit = (g_gen_sram[(saddr >> 1) & 0x7Fu] >> shift) & 1u;
        }
    }
    return (uint16_t)(bit << e->sda_out_bit);
}

/* ================= 3-Button & 6-Button I/O Joypad Ports ================= */
static uint8_t gen_io_read_pad(int port)
{
    uint32_t now = gen_m68k_cycles_now();
    if (g_gen.pad_type == GEN_PAD_6BTN &&
        (uint32_t)(now - g_gen.pad_th_timeout[port]) > 25u * GEN_M68K_CYCLES_LINE) {
        g_gen.pad_th_phase[port] = 0u;
    }

    uint8_t ctrl = g_gen.io_ctrl[port];
    /* Unconfigured (input) pins float high via Genesis pull-ups; TH pin is bit 6 */
    uint8_t out_bits = (uint8_t)((g_gen.io_data[port] & ctrl) | (~ctrl & 0x7Fu));

    /* RC pull-up latency quirk (Decap Attack) when TH just switched 0->1 as input */
    if (!(ctrl & 0x40u) && (uint32_t)(now - g_gen.pad_th_latency[port]) < 25u) {
        out_bits &= (uint8_t)~0x40u;
    }

    uint32_t pad = (uint32_t)(~g_gen.pad_state[port]); /* Active-low MXYZ SACB RLDU */
    uint32_t val;

    if (g_gen.pad_type == GEN_PAD_6BTN) {
        uint8_t phase = g_gen.pad_th_phase[port];
        if (phase == 2u && !(out_bits & 0x40u)) {
            val = (pad & 0xC0u) >> 2;                     /* ?0SA 0000 */
        } else if (phase == 3u) {
            if (out_bits & 0x40u)
                val = (pad & 0x30u) | ((pad >> 8) & 0x0Fu); /* ?1CB MXYZ */
            else
                val = ((pad & 0xC0u) >> 2) | 0x0Fu;        /* ?0SA 1111 */
        } else if (out_bits & 0x40u) {
            val = pad & 0x3Fu;                             /* ?1CB RLDU */
        } else {
            val = ((pad & 0xC0u) >> 2) | (pad & 0x03u);    /* ?0SA 00DU */
        }
    } else {
        if (out_bits & 0x40u)
            val = pad & 0x3Fu;                             /* ?1CB RLDU */
        else
            val = ((pad & 0xC0u) >> 2) | (pad & 0x03u);    /* ?0SA 00DU */
    }

    val |= (out_bits & 0x40u);
    /* Output-configured pins reflect io_data directly */
    uint8_t res = (uint8_t)((val & ~ctrl) | (g_gen.io_data[port] & ctrl));
    return res;
}

static void gen_io_update_th(int port, uint8_t old_out, uint8_t new_out)
{
    uint32_t now = gen_m68k_cycles_now();
    if (!(old_out & 0x40u) && (new_out & 0x40u)) {
        /* Rising edge on TH */
        if ((uint32_t)(now - g_gen.pad_th_timeout[port]) > 25u * GEN_M68K_CYCLES_LINE) {
            g_gen.pad_th_phase[port] = 0u;
        }
        g_gen.pad_th_phase[port] = (uint8_t)((g_gen.pad_th_phase[port] + 1u) & 3u);
        g_gen.pad_th_timeout[port] = now;
        g_gen.pad_th_latency[port] = now;
    }
}

static void gen_io_write_data(int port, uint8_t val)
{
    uint8_t ctrl = g_gen.io_ctrl[port];
    uint8_t old_out = (uint8_t)((g_gen.io_data[port] & ctrl) | (~ctrl & 0x7Fu));
    g_gen.io_data[port] = val;
    uint8_t new_out = (uint8_t)((g_gen.io_data[port] & ctrl) | (~ctrl & 0x7Fu));
    if (port < 2) gen_io_update_th(port, old_out, new_out);
}

static void gen_io_write_ctrl(int port, uint8_t val)
{
    uint8_t old_ctrl = g_gen.io_ctrl[port];
    uint8_t old_out = (uint8_t)((g_gen.io_data[port] & old_ctrl) | (~old_ctrl & 0x7Fu));
    g_gen.io_ctrl[port] = val;
    uint8_t new_out = (uint8_t)((g_gen.io_data[port] & val) | (~val & 0x7Fu));
    if (port < 2) gen_io_update_th(port, old_out, new_out);
}

/* ================= SRAM / Cart Area Helpers ================= */
static uint8_t gen_sram_read8(uint32_t addr)
{
    uint32_t off = addr - g_gen.sram_start;
    if (g_gen.cart_flags & MDX_FLAG_SRAM_ODD) {
        if ((addr & 1u) == 0u) return 0xFFu;
        return g_gen_sram[(off >> 1) & 0xFFFFu];
    }
    if (g_gen.cart_flags & MDX_FLAG_SRAM_EVEN) {
        if ((addr & 1u) != 0u) return 0xFFu;
        return g_gen_sram[(off >> 1) & 0xFFFFu];
    }
    return g_gen_sram[off & 0xFFFFu];
}

static void gen_sram_write8(uint32_t addr, uint8_t val)
{
    if (g_gen.sram_ctrl & 2u) return; /* Read-only protected */
    uint32_t off = addr - g_gen.sram_start;
    uint32_t idx;
    if (g_gen.cart_flags & MDX_FLAG_SRAM_ODD) {
        if ((addr & 1u) == 0u) return;
        idx = (off >> 1) & 0xFFFFu;
    } else if (g_gen.cart_flags & MDX_FLAG_SRAM_EVEN) {
        if ((addr & 1u) != 0u) return;
        idx = (off >> 1) & 0xFFFFu;
    } else {
        idx = off & 0xFFFFu;
    }
    if (g_gen_sram[idx] != val) {
        g_gen_sram[idx] = val;
        g_gen.sram_dirty = 1u;
    }
}

/* ================= M68K Memory Read / Write Handlers ================= */
UINT8 gen_m68k_read8(UINT32 addr)
{
    addr &= 0x00FFFFFFu;

    /* 0x000000..0x3FFFFF: Cartridge ROM / SRAM / EEPROM / J-Cart */
    if (addr < 0x00400000u) {
        if (g_gen.eeprom.type != 0u &&
            addr >= g_gen.sram_start && addr <= g_gen.sram_end) {
            uint16_t w = gen_eeprom_read16();
            return (addr & 1u) ? (uint8_t)w : (uint8_t)(w >> 8);
        }
        if ((g_gen.cart_flags & MDX_FLAG_SRAM) && (g_gen.sram_ctrl & 1u) &&
            addr >= g_gen.sram_start && addr <= g_gen.sram_end) {
            return gen_sram_read8(addr);
        }
        if ((g_gen.cart_flags & MDX_FLAG_JCART) && (addr & 0x3FFFFEu) == 0x38FFFEu) {
            return (addr & 1u) ? 0x3Fu : 0x00u;
        }
        const uint8_t *pg = gen_rom_get_logical_page(addr >> GEN_PAGE_SHIFT, true);
        return pg[(addr & GEN_PAGE_MASK) ^ 1u];
    }

    /* 0xE00000..0xFFFFFF: 64 KB mirrored Work RAM */
    if (addr >= 0x00E00000u) {
        return g_gen_wram[(addr & 0xFFFFu) ^ 1u];
    }

    /* 0xC00000..0xDFFFFF: VDP / HV Counter */
    if ((addr & 0xE700E0u) == 0xC00000u) {
        uint32_t port = addr & 0x1Fu;
        if (port < 4u) {
            uint16_t w = gen_vdp_data_read();
            return (addr & 1u) ? (uint8_t)w : (uint8_t)(w >> 8);
        }
        if (port < 8u) {
            uint16_t w = gen_vdp_ctrl_read();
            return (addr & 1u) ? (uint8_t)w : (uint8_t)(w >> 8);
        }
        if (port < 16u) {
            uint16_t w = gen_vdp_hv_read();
            return (addr & 1u) ? (uint8_t)w : (uint8_t)(w >> 8);
        }
        return 0xFFu;
    }

    /* 0xA00000..0xA0FFFF: Z80 address space (only when M68K owns Z80 bus!) */
    if (addr >= 0x00A00000u && addr <= 0x00A0FFFFu) {
        gen_z80_sync();
        if (!g_gen.z80_busreq || g_gen.z80_reset) return 0xFFu;
        uint32_t za = addr & 0xFFFFu;
        if (za < 0x4000u) return g_gen_zram[za & 0x1FFFu];
        if (za < 0x6000u) return gen_ym_read_status();
        return 0xFFu;
    }

    /* 0xA10000..0xA1FFFF: System I/O, Z80 Control, /TIME */
    if (addr >= 0x00A10000u && addr <= 0x00A1FFFFu) {
        if (addr <= 0x00A1001Fu) {
            uint32_t reg = (addr >> 1) & 0x0Fu;
            switch (reg) {
            case 0: /* Version register */
                return (uint8_t)((g_gen.is_jp ? 0x00u : 0x80u) |
                                 (g_gen.is_pal ? 0x40u : 0x00u) | 0x20u);
            case 1: return gen_io_read_pad(0);
            case 2: return gen_io_read_pad(1);
            case 3: return g_gen.io_data[2];
            case 4: return g_gen.io_ctrl[0];
            case 5: return g_gen.io_ctrl[1];
            case 6: return g_gen.io_ctrl[2];
            case 7: return g_gen.io_tx[0];
            case 10: return g_gen.io_tx[1];
            case 13: return g_gen.io_tx[2];
            default: return 0x00u;
            }
        }
        if ((addr & 0xFFFF00u) == 0x00A11100u) {
            /* Z80 BUSREQ status: bit 0 is 0 when 68K owns Z80 bus, 1 when Z80 runs */
            gen_z80_sync();
            uint8_t busy = (g_gen.z80_busreq && !g_gen.z80_reset) ? 0x00u : 0x01u;
            return (addr & 1u) ? 0x00u : busy;
        }
        if ((addr & 0xFFFF00u) == 0x00A11200u) {
            return 0x00u;
        }
        return 0xFFu;
    }

    return 0xFFu;
}

UINT16 gen_m68k_read16(UINT32 addr)
{
    addr &= 0x00FFFFFEu;

    /* 0x000000..0x3FFFFF: Cartridge ROM / SRAM / EEPROM / J-Cart */
    if (addr < 0x00400000u) {
        if (g_gen.eeprom.type != 0u &&
            addr >= g_gen.sram_start && addr <= g_gen.sram_end) {
            return gen_eeprom_read16();
        }
        if ((g_gen.cart_flags & MDX_FLAG_SRAM) && (g_gen.sram_ctrl & 1u) &&
            addr >= g_gen.sram_start && addr <= g_gen.sram_end) {
            uint8_t hi = gen_sram_read8(addr);
            uint8_t lo = gen_sram_read8(addr + 1u);
            return (uint16_t)(((uint16_t)hi << 8) | lo);
        }
        if ((g_gen.cart_flags & MDX_FLAG_JCART) && addr == 0x38FFFEu) {
            return 0x003Fu;
        }
        const uint8_t *pg = gen_rom_get_logical_page(addr >> GEN_PAGE_SHIFT, true);
        return *(const uint16_t *)(pg + (addr & GEN_PAGE_MASK));
    }

    if (addr >= 0x00E00000u) {
        return *(const uint16_t *)(g_gen_wram + (addr & 0xFFFFu));
    }

    if ((addr & 0xE700E0u) == 0xC00000u) {
        uint32_t port = addr & 0x1Eu;
        if (port < 4u)  return gen_vdp_data_read();
        if (port < 8u)  return gen_vdp_ctrl_read();
        if (port < 16u) return gen_vdp_hv_read();
        return 0xFFFFu;
    }

    if (addr >= 0x00A00000u && addr <= 0x00A0FFFFu) {
        uint8_t b = gen_m68k_read8(addr);
        return (uint16_t)(((uint16_t)b << 8) | b);
    }

    if (addr >= 0x00A10000u && addr <= 0x00A1FFFFu) {
        if ((addr & 0xFFFF00u) == 0x00A11100u) {
            gen_z80_sync();
            uint16_t busy = (g_gen.z80_busreq && !g_gen.z80_reset) ? 0x0000u : 0x0100u;
            return busy;
        }
        uint8_t lo = gen_m68k_read8(addr + 1u);
        return (uint16_t)(((uint16_t)lo << 8) | lo);
    }

    return 0xFFFFu;
}

void gen_m68k_write8(UINT32 addr, UINT8 val)
{
    addr &= 0x00FFFFFFu;

    if (addr >= 0x00E00000u) {
        g_gen_wram[(addr & 0xFFFFu) ^ 1u] = val;
        return;
    }

    /* Cartridge SRAM / EEPROM / J-Cart */
    if (addr < 0x00400000u) {
        if (g_gen.eeprom.type != 0u &&
            addr >= g_gen.sram_start && addr <= g_gen.sram_end) {
            uint16_t w = (addr & 1u) ? (uint16_t)val : (uint16_t)((uint16_t)val << 8);
            gen_eeprom_write16(w);
            return;
        }
        if ((g_gen.cart_flags & MDX_FLAG_SRAM) && (g_gen.sram_ctrl & 1u) &&
            addr >= g_gen.sram_start && addr <= g_gen.sram_end) {
            gen_sram_write8(addr, val);
            return;
        }
        return;
    }

    /* VDP & PSG */
    if ((addr & 0xE700E0u) == 0xC00000u) {
        uint32_t port = addr & 0x1Fu;
        if (port < 4u) {
            uint16_t dup = (uint16_t)(((uint16_t)val << 8) | val);
            gen_vdp_data_write(dup);
        } else if (port < 8u) {
            uint16_t dup = (uint16_t)(((uint16_t)val << 8) | val);
            gen_vdp_ctrl_write(dup);
        } else if ((port & 0x11u) == 0x11u) {
            gen_psg_write(val);
        }
        return;
    }

    /* Z80 Address Space ($A00000..$A0FFFF) */
    if (addr >= 0x00A00000u && addr <= 0x00A0FFFFu) {
        gen_z80_sync();
        if (!g_gen.z80_busreq || g_gen.z80_reset) return;
        uint32_t za = addr & 0xFFFFu;
        if (za < 0x4000u) {
            g_gen_zram[za & 0x1FFFu] = val;
        } else if (za < 0x6000u) {
            gen_ym_write(za & 3u, val);
        } else if (za < 0x6100u) {
            g_gen.z80_bank = (uint16_t)((g_gen.z80_bank >> 1) | ((uint16_t)(val & 1u) << 8));
        } else if (za == 0x7F11u) {
            gen_psg_write(val);
        }
        return;
    }

    /* System I/O, Z80 Control, /TIME, TMSS */
    if (addr >= 0x00A10000u && addr <= 0x00A1FFFFu) {
        if (addr <= 0x00A1001Fu) {
            uint32_t reg = (addr >> 1) & 0x0Fu;
            switch (reg) {
            case 1: gen_io_write_data(0, val); break;
            case 2: gen_io_write_data(1, val); break;
            case 3: g_gen.io_data[2] = val; break;
            case 4: gen_io_write_ctrl(0, val); break;
            case 5: gen_io_write_ctrl(1, val); break;
            case 6: g_gen.io_ctrl[2] = val; break;
            case 7: g_gen.io_tx[0] = val; break;
            case 10: g_gen.io_tx[1] = val; break;
            case 13: g_gen.io_tx[2] = val; break;
            default: break;
            }
            return;
        }
        if ((addr & 0xFFFF00u) == 0x00A11100u) {
            if ((addr & 1u) == 0u) {
                gen_z80_sync();
                g_gen.z80_busreq = (uint8_t)(val & 1u);
            }
            return;
        }
        if ((addr & 0xFFFF00u) == 0x00A11200u) {
            if ((addr & 1u) == 0u) {
                gen_z80_sync();
                uint8_t new_rst = (val & 1u) ? 0u : 1u;
                if (g_gen.z80_reset && !new_rst) {
                    Cz80_GEN_Reset(&CZ80_GEN);
                    gen_ym_reset();
                } else if (!g_gen.z80_reset && new_rst) {
                    gen_ym_reset();
                }
                g_gen.z80_reset = new_rst;
            }
            return;
        }
        if ((addr & 0xFFFFF0u) == 0x00A130F0u) {
            uint32_t reg = addr & 0x0Fu;
            if (reg == 1u) {
                /* SRAM Control ($A130F1) */
                g_gen.sram_ctrl = val;
                gen_mem_unmap_trapped_pages();
            } else if ((reg & 1u) && reg >= 3u) {
                /* SSF2 512 KB Bank Registers ($A130F3..$A130FF) */
                uint32_t slot = reg >> 1; /* 1..7 */
                g_gen.cart_flags |= MDX_FLAG_SSF2;
                if (g_gen.ssf2_banks[slot] != (val & 0x3Fu)) {
                    g_gen.ssf2_banks[slot] = (uint8_t)(val & 0x3Fu);
                    gen_mem_rebuild_rom_map();
                }
            }
            return;
        }
        if (addr >= 0x00A14000u && addr <= 0x00A14003u) {
            g_gen.tmss[addr & 3u] = val;
        }
    }
}

void gen_m68k_write16(UINT32 addr, UINT16 val)
{
    addr &= 0x00FFFFFEu;

    if (addr >= 0x00E00000u) {
        *(uint16_t *)(g_gen_wram + (addr & 0xFFFFu)) = val;
        return;
    }

    if (addr < 0x00400000u) {
        if (g_gen.eeprom.type != 0u &&
            addr >= g_gen.sram_start && addr <= g_gen.sram_end) {
            gen_eeprom_write16(val);
            return;
        }
        if ((g_gen.cart_flags & MDX_FLAG_SRAM) && (g_gen.sram_ctrl & 1u) &&
            addr >= g_gen.sram_start && addr <= g_gen.sram_end) {
            gen_sram_write8(addr, (uint8_t)(val >> 8));
            gen_sram_write8(addr + 1u, (uint8_t)val);
            return;
        }
        return;
    }

    if ((addr & 0xE700E0u) == 0xC00000u) {
        uint32_t port = addr & 0x1Eu;
        if (port < 4u) {
            gen_vdp_data_write(val);
        } else if (port < 8u) {
            gen_vdp_ctrl_write(val);
        } else if ((port & 0x10u) == 0x10u) {
            gen_psg_write((uint8_t)(val & 0xFFu));
        }
        return;
    }

    if (addr >= 0x00A00000u && addr <= 0x00A0FFFFu) {
        /* 16-bit write to Z80 space writes the HIGH byte to the even address */
        gen_m68k_write8(addr, (uint8_t)(val >> 8));
        return;
    }

    if (addr >= 0x00A10000u && addr <= 0x00A1FFFFu) {
        if ((addr & 0xFFFF00u) == 0x00A11100u || (addr & 0xFFFF00u) == 0x00A11200u) {
            gen_m68k_write8(addr, (uint8_t)(val >> 8));
            return;
        }
        if (addr >= 0x00A14000u && addr <= 0x00A14002u) {
            g_gen.tmss[addr & 3u] = (uint8_t)(val >> 8);
            g_gen.tmss[(addr + 1u) & 3u] = (uint8_t)val;
            return;
        }
        /* I/O & /TIME registers respond on low byte */
        gen_m68k_write8(addr + 1u, (uint8_t)(val & 0xFFu));
    }
}

/* ================= Z80 Memory Read / Write Handlers ================= */
UINT8 gen_z80_read8(UINT32 addr)
{
    addr &= 0xFFFFu;
    if (addr < 0x4000u) {
        return g_gen_zram[addr & 0x1FFFu];
    }
    if (addr < 0x6000u) {
        return gen_ym_read_status();
    }
    if (addr >= 0x8000u) {
        /* 32 KB banked window into 68K address space */
        uint32_t m68k_addr = ((uint32_t)g_gen.z80_bank << 15) | (addr & 0x7FFFu);
        /* Z80->68K bus stealing (~3.3 68K cycles per banked access) */
        g_gen.z80_bus_steal += 3u;
        if (m68k_addr < 0x00400000u) {
            uintptr_t pg = C68K_GEN.Fetch[m68k_addr >> GEN_PAGE_SHIFT];
            if (__builtin_expect(pg != 0u, 1)) {
                return ((const uint8_t *)pg)[(m68k_addr & GEN_PAGE_MASK) ^ 1u];
            }
            const uint8_t *p = gen_rom_get_logical_page(m68k_addr >> GEN_PAGE_SHIFT, true);
            return p[(m68k_addr & GEN_PAGE_MASK) ^ 1u];
        }
        if (m68k_addr >= 0x00E00000u) {
            /* Z80 reading 68K WRAM is broken on real hardware (returns 0xFF) */
            return 0xFFu;
        }
        return gen_m68k_read8(m68k_addr);
    }
    if (addr >= 0x7F00u && addr <= 0x7F1Fu) {
        return gen_m68k_read8(0x00C00000u | (addr & 0x1Fu));
    }
    return 0xFFu;
}

void gen_z80_write8(UINT32 addr, UINT8 val)
{
    addr &= 0xFFFFu;
    if (addr < 0x4000u) {
        g_gen_zram[addr & 0x1FFFu] = val;
        return;
    }
    if (addr < 0x6000u) {
        gen_ym_write(addr & 3u, val);
        return;
    }
    if (addr < 0x6100u) {
        g_gen.z80_bank = (uint16_t)((g_gen.z80_bank >> 1) | ((uint16_t)(val & 1u) << 8));
        return;
    }
    if (addr >= 0x7F00u && addr <= 0x7F1Fu) {
        if ((addr & 0x11u) == 0x11u) {
            gen_psg_write(val);
        } else {
            gen_m68k_write8(0x00C00000u | (addr & 0x1Fu), val);
        }
        return;
    }
    if (addr >= 0x8000u) {
        uint32_t m68k_addr = ((uint32_t)g_gen.z80_bank << 15) | (addr & 0x7FFFu);
        g_gen.z80_bus_steal += 3u;
        if (m68k_addr >= 0x00C00000u) {
            gen_m68k_write8(m68k_addr, val);
        }
    }
}

/* ================= ROM Header Parsing & Init ================= */
static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static void gen_trim_title(char *dst, const uint8_t *src, size_t n)
{
    size_t out = 0;
    bool prev_sp = false;
    for (size_t i = 0; i < n && out < 48; i++) {
        uint8_t c = src[i];
        if (c < 0x20u || c > 0x7Eu) c = ' ';
        if (c == ' ') {
            if (out == 0 || prev_sp) continue;
            prev_sp = true;
        } else {
            prev_sp = false;
        }
        dst[out++] = (char)c;
    }
    while (out > 0 && dst[out - 1] == ' ') out--;
    dst[out] = '\0';
}

bool gen_mem_init(const uint8_t *blob, uint32_t blob_size)
{
    if (!blob || blob_size < 512u) return false;

    memset(&g_gen, 0, sizeof(g_gen));
    g_gen.rom_blob      = blob;
    g_gen.rom_blob_size = blob_size;
    g_gen.volume_scale  = 255u;
    g_gen.scale_mode    = GEN_SCALE_FULL;
    g_gen.pad_type      = GEN_PAD_6BTN;

    if (blob_size >= sizeof(mdx_header_t)) {
        mdx_header_t hdr;
        memcpy(&hdr, blob, sizeof(hdr));
        if (hdr.magic == MDX_MAGIC && hdr.version == MDX_VERSION &&
            hdr.num_pages > 0u && hdr.num_pages <= GEN_MAX_ROM_PAGES &&
            sizeof(mdx_header_t) + hdr.num_pages * sizeof(mdx_page_desc_t) <= blob_size) {
            g_gen.is_mdx     = 1u;
            g_gen.mdx_pages  = (const mdx_page_desc_t *)(blob + sizeof(mdx_header_t));
            g_gen.rom_size   = hdr.raw_size;
            g_gen.num_pages  = hdr.num_pages;
            g_gen.cart_flags = hdr.flags;
            g_gen.sram_start = hdr.sram_start;
            g_gen.sram_end   = hdr.sram_end;
            g_gen.crc32      = hdr.crc32;
            g_gen.is_pal     = (hdr.flags & MDX_FLAG_PAL) ? 1u : 0u;
            g_gen.is_jp      = (hdr.flags & MDX_FLAG_JP) ? 1u : 0u;
            memcpy(g_gen.title, hdr.title, 48u);
            g_gen.title[48] = '\0';
            if (hdr.eeprom_type != 0u) {
                g_gen.eeprom.type        = hdr.eeprom_type;
                g_gen.eeprom.scl_bit     = hdr.eeprom_scl;
                g_gen.eeprom.sda_in_bit  = hdr.eeprom_sda_in;
                g_gen.eeprom.sda_out_bit = hdr.eeprom_sda_out;
            }
        }
    }

    if (!g_gen.is_mdx) {
        /* Raw flat .md/.bin ROM */
        g_gen.rom_size  = (blob_size + GEN_PAGE_MASK) & ~GEN_PAGE_MASK;
        g_gen.num_pages = g_gen.rom_size >> GEN_PAGE_SHIFT;
        if (g_gen.num_pages > GEN_MAX_ROM_PAGES) return false;
        g_gen.crc32     = gen_crc32_calc(blob, blob_size);

        /* Title from $150 (overseas) or $120 (domestic) */
        gen_trim_title(g_gen.title, blob + 0x150u, 48u);
        if (g_gen.title[0] == '\0') {
            gen_trim_title(g_gen.title, blob + 0x120u, 48u);
        }
        if (g_gen.title[0] == '\0') {
            memcpy(g_gen.title, "SEGA GENESIS ROM", 17u);
        }

        /* Region auto-detect from $1F0..$1FF */
        bool has_u = false, has_j = false, has_e = false;
        for (uint32_t i = 0x1F0u; i < 0x200u && i < blob_size; i++) {
            uint8_t c = blob[i];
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
        if (has_u)      { g_gen.is_pal = 0u; g_gen.is_jp = 0u; }
        else if (has_j) { g_gen.is_pal = 0u; g_gen.is_jp = 1u; g_gen.cart_flags |= MDX_FLAG_JP; }
        else if (has_e) { g_gen.is_pal = 1u; g_gen.is_jp = 0u; g_gen.cart_flags |= MDX_FLAG_PAL; }

        /* Check built-in product code DB for EEPROM / J-Cart / SSF2 */
        char prod[16];
        memcpy(prod, blob + 0x183u, 11u);
        prod[11] = '\0';
        for (size_t i = 0; i < sizeof(k_cart_db) / sizeof(k_cart_db[0]); i++) {
            size_t len = strlen(k_cart_db[i].product_code);
            if (len > 0 && strncmp(prod, k_cart_db[i].product_code, len) == 0 &&
                strcmp(k_cart_db[i].product_code, "00000000") != 0) {
                g_gen.cart_flags |= k_cart_db[i].flags;
                if (k_cart_db[i].sram_end > 0u) {
                    g_gen.sram_start = k_cart_db[i].sram_start;
                    g_gen.sram_end   = k_cart_db[i].sram_end;
                }
                if (k_cart_db[i].eeprom_type != 0u) {
                    g_gen.eeprom.type        = k_cart_db[i].eeprom_type;
                    g_gen.eeprom.scl_bit     = k_cart_db[i].scl_bit;
                    g_gen.eeprom.sda_in_bit  = k_cart_db[i].sda_in_bit;
                    g_gen.eeprom.sda_out_bit = k_cart_db[i].sda_out_bit;
                }
                break;
            }
        }

        /* Standard 'RA' SRAM header at $1B0..$1BB (if not EEPROM) */
        if (g_gen.eeprom.type == 0u && blob_size >= 0x1BCu &&
            blob[0x1B0u] == 'R' && blob[0x1B1u] == 'A' &&
            (blob[0x1B2u] & 0xA0u) == 0xA0u) {
            uint32_t s_start = rd_be32(blob + 0x1B4u) & 0x00FFFFFEu;
            uint32_t s_end   = rd_be32(blob + 0x1B8u) & 0x00FFFFFFu;
            if (s_end > s_start && (s_end - s_start) <= 0x100000u) {
                g_gen.cart_flags |= MDX_FLAG_SRAM;
                uint8_t stype = blob[0x1B2u] & 0x18u;
                if (stype == 0x18u)      g_gen.cart_flags |= MDX_FLAG_SRAM_ODD;
                else if (stype == 0x10u) g_gen.cart_flags |= MDX_FLAG_SRAM_EVEN;
                g_gen.sram_start = s_start;
                g_gen.sram_end   = s_end;
            }
        }

        if (g_gen.rom_size > 0x00400000u) {
            g_gen.cart_flags |= MDX_FLAG_SSF2;
        }
    }

    /* Compute logical SRAM buffer size */
    if (g_gen.eeprom.type == 1u) {
        g_gen.sram_size = 128u;
    } else if (g_gen.eeprom.type == 2u) {
        g_gen.sram_size = 2048u;
    } else if (g_gen.eeprom.type == 3u) {
        g_gen.sram_size = 8192u;
    } else if (g_gen.cart_flags & MDX_FLAG_SRAM) {
        uint32_t span = (g_gen.sram_end - g_gen.sram_start) + 1u;
        if (g_gen.cart_flags & (MDX_FLAG_SRAM_ODD | MDX_FLAG_SRAM_EVEN)) {
            span = (span + 1u) >> 1;
        }
        if (span > sizeof(g_gen_sram)) span = sizeof(g_gen_sram);
        if (span < 256u) span = 256u;
        g_gen.sram_size = span;
    } else {
        g_gen.sram_size = 0u;
    }

    memset(g_gen_sram, 0xFF, sizeof(g_gen_sram));
    gen_mem_rebuild_rom_map();
    return true;
}

void gen_mem_reset(void)
{
    memset(g_gen_wram, 0, sizeof(g_gen_wram));
    memset(g_gen_zram, 0, sizeof(g_gen_zram));

    g_gen.z80_busreq = 0u;
    g_gen.z80_reset  = 1u; /* Z80 starts held in reset on power-on */
    g_gen.z80_bank   = 0u;

    /* Real hardware: <= 2 MB ROMs map SRAM at boot (Sonic 3); > 2 MB start unmapped (PS4) */
    g_gen.sram_ctrl = ((g_gen.cart_flags & MDX_FLAG_SRAM) &&
                       g_gen.rom_size <= 0x00200000u) ? 1u : 0u;

    for (uint8_t i = 0; i < 8u; i++) {
        g_gen.ssf2_banks[i] = i;
    }

    g_gen.io_data[0] = 0x7Fu;
    g_gen.io_data[1] = 0x7Fu;
    g_gen.io_data[2] = 0x7Fu;
    g_gen.io_ctrl[0] = 0x00u;
    g_gen.io_ctrl[1] = 0x00u;
    g_gen.io_ctrl[2] = 0x00u;
    g_gen.pad_th_phase[0] = 0u;
    g_gen.pad_th_phase[1] = 0u;
    g_gen.pad_th_timeout[0] = 0u;
    g_gen.pad_th_timeout[1] = 0u;
    g_gen.pad_th_latency[0] = 0u;
    g_gen.pad_th_latency[1] = 0u;

    g_gen.eeprom.state   = 0u;
    g_gen.eeprom.bit_cnt = 0u;
    g_gen.eeprom.addr    = 0u;
    g_gen.eeprom.slave   = 0u;
    g_gen.eeprom.last_cyc = 0u;

    gen_mem_rebuild_rom_map();
}
