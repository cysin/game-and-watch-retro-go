#include "snes_internal.h"
#include <ctype.h>

/*
 * XIP-Safe SNES Cheat Engine
 *
 * Supported syntax (single code or '+' / ',' / ';' separated multi-code groups):
 *   - Game Genie:        XXXX-XXXX (SNES cipher DF4709156BC8A23E + bit shuffle)
 *   - Pro Action Replay: AAAAAAVV or AAAAAA:VV or AAAAAA=VV
 *   - Compare-Byte:      AAAAAA=CC?DD or AAAAAA/CC/DD or AAAAAA:CC:DD
 *
 * Execution model (100% OSPI XIP Read-Only Flash safe):
 *   - WRAM & Cart SRAM cheats apply cleanly every VBlank in RAM.
 *   - ROM cheats copy the targeted 4 KB ROM half-block into one of 4 x 4 KB RAM
 *     shadow pages (g_cheat_pages[]), patch in RAM, and redirect ALL mirrored
 *     g_map[page] slots aliasing that ROM half-block -> 0-cycle runtime overhead!
 *   - If > 4 distinct 4 KB ROM pages are cheated simultaneously, overflow pages
 *     fall back to SNES_MAP_CHEAT slow-path lookup (still zero Flash writes).
 */

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_hex_u32(const char *s, int len, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < len; i++) {
        int n = hex_nibble(s[i]);
        if (n < 0) return false;
        v = (v << 4) | (uint32_t)n;
    }
    *out = v;
    return true;
}

static bool decode_game_genie(const char *tok, int len, uint32_t *addr_out, uint8_t *val_out)
{
    if (len != 9 || tok[4] != '-') return false;
    static const char genie_hex[17] = "DF4709156BC8A23E";

    uint32_t raw = 0;
    for (int i = 0; i < 9; i++) {
        if (i == 4) continue;
        char c = (char)toupper((unsigned char)tok[i]);
        int idx = -1;
        for (int k = 0; k < 16; k++) {
            if (genie_hex[k] == c) { idx = k; break; }
        }
        if (idx < 0) return false;
        raw = (raw << 4) | (uint32_t)idx;
    }

    *val_out = (uint8_t)(raw >> 24);
    uint32_t a = raw & 0xFFFFFFu;
    uint32_t addr = ((a & 0x003C00u) << 10) +
                    ((a & 0x00003Cu) << 14) +
                    ((a & 0xF00000u) >> 8)  +
                    ((a & 0x000003u) << 10) +
                    ((a & 0x00C000u) >> 6)  +
                    ((a & 0x0F0000u) >> 12) +
                    ((a & 0x0003C0u) >> 6);
    *addr_out = addr & 0xFFFFFFu;
    return true;
}

static bool decode_single_code(const char *tok, int len, snes_cheat_patch_t *p)
{
    while (len > 0 && isspace((unsigned char)tok[0])) { tok++; len--; }
    while (len > 0 && isspace((unsigned char)tok[len - 1])) { len--; }
    if (len == 0) return false;

    memset(p, 0, sizeof(*p));

    /* 1. Game Genie XXXX-XXXX */
    if (len == 9 && tok[4] == '-') {
        return decode_game_genie(tok, len, &p->addr, &p->val);
    }

    /* 2. Pro Action Replay AAAAAAVV (8 hex chars) */
    if (len == 8) {
        uint32_t v = 0;
        if (!parse_hex_u32(tok, 8, &v)) return false;
        p->addr = v >> 8;
        p->val  = (uint8_t)(v & 0xFFu);
        return true;
    }

    /* 3. AAAAAA:VV or AAAAAA=VV or AAAAAA/VV (9 chars) */
    if (len == 9 && (tok[6] == ':' || tok[6] == '=' || tok[6] == '/')) {
        uint32_t a = 0, v = 0;
        if (!parse_hex_u32(tok, 6, &a) || !parse_hex_u32(tok + 7, 2, &v)) return false;
        p->addr = a;
        p->val  = (uint8_t)v;
        return true;
    }

    /* 4. Conditional: AAAAAA=CC?DD or AAAAAA/CC/DD or AAAAAA:CC:DD (12 chars) */
    if (len == 12 &&
        ((tok[6] == '=' && tok[9] == '?') ||
         (tok[6] == '/' && tok[9] == '/') ||
         (tok[6] == ':' && tok[9] == ':'))) {
        uint32_t a = 0, c = 0, v = 0;
        if (!parse_hex_u32(tok, 6, &a) ||
            !parse_hex_u32(tok + 7, 2, &c) ||
            !parse_hex_u32(tok + 10, 2, &v)) {
            return false;
        }
        p->addr    = a;
        p->cmp     = (uint8_t)c;
        p->val     = (uint8_t)v;
        p->has_cmp = 1u;
        return true;
    }

    return false;
}

static bool is_wram_cheat_addr(uint32_t addr, uint32_t *wram_off)
{
    uint8_t bank = (uint8_t)(addr >> 16);
    uint16_t lo  = (uint16_t)(addr & 0xFFFFu);
    if (bank == 0x7Eu) { *wram_off = lo; return true; }
    if (bank == 0x7Fu) { *wram_off = 0x10000u | lo; return true; }
    if ((bank & 0x7Fu) < 0x40u && lo < 0x2000u) { *wram_off = lo; return true; }
    return false;
}

static bool is_sram_cheat_addr(uint32_t addr, uint32_t *sram_off)
{
    if (g_snes.sram_size == 0u) return false;
    uint32_t page = (addr >> 12) & 0xFFFu;
    if (g_write_map[page] != SNES_MAP_SRAM) return false;
    if (g_snes.map_type == SNES_MAP_LOROM) {
        uint32_t b = (addr >> 16) & 0x0Fu;
        *sram_off = ((b << 15) | (addr & 0x7FFFu)) & g_snes.sram_mask;
    } else {
        uint32_t b = ((addr >> 16) - 0x20u) & 0x1Fu;
        *sram_off = ((b << 13) | (addr & 0x1FFFu)) & g_snes.sram_mask;
    }
    return true;
}

void snes_cheat_clear(void)
{
    memset(&g_cheat, 0, sizeof(g_cheat));
    for (uint32_t i = 0; i < SNES_CHEAT_SHADOW_SLOTS; i++) {
        g_cheat.shadows[i].half_blk = 0xFFFFu;
    }
    if (g_snes.rom_base != NULL) {
        snes_mem_rebuild_base_map();
    }
}

bool snes_cheat_set(uint32_t index, const char *code_str, bool enabled)
{
    if (index >= SNES_MAX_CHEATS || !code_str) return false;

    /* Remove any existing sub-patches belonging to this cheat index */
    uint8_t dst = 0;
    for (uint8_t i = 0; i < g_cheat.patch_count; i++) {
        if (g_cheat.patches[i].cheat_idx != index) {
            if (dst != i) g_cheat.patches[dst] = g_cheat.patches[i];
            dst++;
        }
    }
    g_cheat.patch_count = dst;

    /* Parse '+' / ',' / ';' / whitespace separated sub-codes */
    int added = 0;
    const char *p = code_str;
    while (*p != '\0') {
        while (*p == '+' || *p == ',' || *p == ';' || isspace((unsigned char)*p)) p++;
        if (*p == '\0') break;
        const char *start = p;
        while (*p && *p != '+' && *p != ',' && *p != ';' && !isspace((unsigned char)*p)) p++;
        int len = (int)(p - start);
        if (g_cheat.patch_count < SNES_CHEAT_MAX_PATCHES) {
            snes_cheat_patch_t patch;
            if (decode_single_code(start, len, &patch)) {
                patch.cheat_idx = (uint8_t)index;
                g_cheat.patches[g_cheat.patch_count++] = patch;
                added++;
            }
        }
    }

    if (enabled && added > 0) {
        g_cheat.enabled_mask |= (1u << index);
    } else {
        g_cheat.enabled_mask &= ~(1u << index);
    }
    return added > 0;
}

void snes_cheat_enable(uint32_t index, bool enabled)
{
    if (index >= SNES_MAX_CHEATS) return;
    if (enabled) g_cheat.enabled_mask |= (1u << index);
    else         g_cheat.enabled_mask &= ~(1u << index);
}

void snes_cheat_rebuild_rom_maps(void)
{
    if (g_snes.rom_base == NULL) return;

    /* Start from clean base map (restores any previously disabled ROM cheats cleanly) */
    g_pc.page = 0xFFFFFFFFu;
    snes_mem_rebuild_base_map();
    for (uint32_t i = 0; i < SNES_CHEAT_SHADOW_SLOTS; i++) {
        g_cheat.shadows[i].half_blk = 0xFFFFu;
    }
    g_cheat.has_rom_cheats = 0u;
    g_cheat.has_slow_rom_cheats = 0u;

    if (g_cheat.enabled_mask == 0u || g_cheat.patch_count == 0u) return;

    for (uint8_t i = 0; i < g_cheat.patch_count; i++) {
        const snes_cheat_patch_t *cp = &g_cheat.patches[i];
        if (!(g_cheat.enabled_mask & (1u << cp->cheat_idx))) continue;

        uint32_t dummy_off;
        if (is_wram_cheat_addr(cp->addr, &dummy_off) || is_sram_cheat_addr(cp->addr, &dummy_off)) {
            continue;
        }

        uint32_t page = (cp->addr >> 12) & 0xFFFu;
        uint16_t half_blk = g_rom_page_blk[page];
        if (half_blk == 0xFFFFu) continue;

        g_cheat.has_rom_cheats = 1u;

        /* Find existing shadow slot or allocate a free one */
        int slot = -1;
        for (int s = 0; s < (int)SNES_CHEAT_SHADOW_SLOTS; s++) {
            if (g_cheat.shadows[s].half_blk == half_blk) {
                slot = s;
                break;
            }
        }
        if (slot < 0) {
            for (int s = 0; s < (int)SNES_CHEAT_SHADOW_SLOTS; s++) {
                if (g_cheat.shadows[s].half_blk == 0xFFFFu) {
                    if (snes_mem_read_rom_halfblk(half_blk, g_cheat_pages[s])) {
                        g_cheat.shadows[s].half_blk = half_blk;
                        slot = s;
                    }
                    break;
                }
            }
        }

        if (slot >= 0) {
            uint32_t off = cp->addr & 0x0FFFu;
            if (!cp->has_cmp || g_cheat_pages[slot][off] == cp->cmp) {
                g_cheat_pages[slot][off] = cp->val;
            }
            /* Redirect ALL mirrored CPU pages referencing this 4 KB ROM half-block */
            for (uint32_t mp = 0; mp < 4096u; mp++) {
                if (g_rom_page_blk[mp] == half_blk) {
                    g_map[mp] = g_cheat_pages[slot];
                }
            }
        } else {
            /* Overflow (> 4 distinct 4 KB ROM pages cheated simultaneously): slow-path read hook */
            g_cheat.has_slow_rom_cheats = 1u;
            for (uint32_t mp = 0; mp < 4096u; mp++) {
                if (g_rom_page_blk[mp] == half_blk) {
                    g_map[mp] = SNES_MAP_CHEAT;
                }
            }
        }
    }
}

void snes_cheat_commit(void)
{
    snes_cheat_rebuild_rom_maps();
    snes_cheat_apply_ram();
}

void snes_cheat_apply_ram(void)
{
    if (g_cheat.enabled_mask == 0u || g_cheat.patch_count == 0u) return;

    for (uint8_t i = 0; i < g_cheat.patch_count; i++) {
        const snes_cheat_patch_t *cp = &g_cheat.patches[i];
        if (!(g_cheat.enabled_mask & (1u << cp->cheat_idx))) continue;

        uint32_t off = 0;
        if (is_wram_cheat_addr(cp->addr, &off)) {
            if (!cp->has_cmp || g_wram[off] == cp->cmp) {
                g_wram[off] = cp->val;
            }
        } else if (is_sram_cheat_addr(cp->addr, &off)) {
            if (!cp->has_cmp || g_sram[off] == cp->cmp) {
                g_sram[off] = cp->val;
            }
        }
    }
}

/* Overflow slow-path ROM read when > 4 distinct 4 KB ROM pages are cheated at once. */
uint8_t snes_cheat_read_slow(uint32_t addr)
{
    uint32_t page = (addr >> 12) & 0xFFFu;
    uint16_t half_blk = g_rom_page_blk[page];
    uint32_t off = addr & 0x0FFFu;
    uint8_t orig = 0;

    if (!g_snes.is_compressed) {
        uint32_t rom_off = (((uint32_t)half_blk) << 12) | off;
        if (rom_off < g_snes.rom_size) orig = g_snes.rom_base[rom_off];
    } else {
        uint32_t blk = half_blk >> 1;
        uint32_t half = half_blk & 1u;
        uint32_t entry = g_snes.snesx_entries[blk];
        if (entry & SNESX_BLK_FLAG_RAW) {
            orig = g_snes.rom_base[(entry & SNESX_BLK_OFF_MASK) + (half << 12) + off];
        } else {
            /* Ensure block is in cache without overwriting g_map[page] = SNES_MAP_CHEAT */
            int8_t s = g_cache_dir.blk_to_slot[blk];
            if (s < 0) {
                uint8_t dummy_dst[1];
                (void)dummy_dst;
                /* Load directly into LRU cache slot via helper (0 stack!) */
                snes_mem_fault_rom(page);
                g_map[page] = SNES_MAP_CHEAT; /* Restore slow-path sentinel */
                s = g_cache_dir.blk_to_slot[blk];
            }
            if (s >= 0) {
                orig = g_block_cache[(uint32_t)s][(half << 12) + off];
            }
        }
    }

    for (uint8_t i = 0; i < g_cheat.patch_count; i++) {
        const snes_cheat_patch_t *cp = &g_cheat.patches[i];
        if (!(g_cheat.enabled_mask & (1u << cp->cheat_idx))) continue;
        uint32_t cp_page = (cp->addr >> 12) & 0xFFFu;
        if (g_rom_page_blk[cp_page] == half_blk && (cp->addr & 0x0FFFu) == off) {
            if (!cp->has_cmp || orig == cp->cmp) {
                return cp->val;
            }
        }
    }
    return orig;
}
