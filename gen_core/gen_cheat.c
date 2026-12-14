/*
 * gen_cheat.c — XIP-Safe Sega Genesis Cheat Engine
 *
 * Supports:
 *   - Game Genie (XXXX-XXXX or XXXXXXXX -> 24-bit ROM address + 16-bit value)
 *   - Pro Action Replay / Raw (XXXXXX:YYYY 16-bit or XXXXXX:YY 8-bit)
 *
 * 100% XIP-Safe: NEVER writes to read-only ExtFlash ROM!
 *   - ROM cheats (< 0x400000) are patched into writable AXI RAM cache slots on fill
 *     via gen_mem_rebuild_rom_map() -> works for BOTH 68K instructions & data at 0 overhead!
 *   - WRAM cheats (>= 0xE00000) are applied cleanly to g_gen_wram[] once per VBlank.
 */

#include "gen_internal.h"

static const char k_gg_alpha[] = "AaBbCcDdEeFfGgHhJjKkLlMmNnPpRrSsTtVvWwXxYyZz0O1I2233445566778899";

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool parse_hex_u32(const char *s, int digits, uint32_t *out)
{
    uint32_t v = 0u;
    for (int i = 0; i < digits; i++) {
        int d = hex_nibble(s[i]);
        if (d < 0) return false;
        v = (v << 4) | (uint32_t)d;
    }
    *out = v;
    return true;
}

/* Official MD Game Genie 8-char bit unscrambler (verified: SCRA-MBLE -> 059C44:B078) */
static bool parse_game_genie(const char *raw, uint32_t *addr_out, uint16_t *val_out)
{
    char c8[8];
    int len = 0;
    for (int i = 0; raw[i] != '\0'; i++) {
        if (raw[i] == '-' || raw[i] == ' ') continue;
        if (len >= 8) return false;
        c8[len++] = raw[i];
    }
    if (len != 8) return false;

    uint32_t addr = 0u;
    uint32_t data = 0u;
    for (int i = 0; i < 8; i++) {
        const char *p = strchr(k_gg_alpha, c8[i]);
        if (!p) return false;
        uint32_t n = (uint32_t)((p - k_gg_alpha) >> 1);
        switch (i) {
        case 0:
            data |= n << 3;
            break;
        case 1:
            data |= n >> 2;
            addr |= (n & 3u) << 14;
            break;
        case 2:
            addr |= n << 9;
            break;
        case 3:
            addr |= ((n & 0x0Fu) << 20) | ((n >> 4) << 8);
            break;
        case 4:
            data |= (n & 1u) << 12;
            addr |= (n >> 1) << 16;
            break;
        case 5:
            data |= ((n & 1u) << 15) | ((n >> 1) << 8);
            break;
        case 6:
            data |= (n >> 3) << 13;
            addr |= (n & 7u) << 5;
            break;
        case 7:
            addr |= n;
            break;
        default:
            break;
        }
    }

    *addr_out = addr & 0x00FFFFFEu;
    *val_out  = (uint16_t)(data & 0xFFFFu);
    return true;
}

static bool parse_par_code(const char *raw, uint32_t *addr_out,
                           uint16_t *val_out, uint8_t *is_byte_out)
{
    const char *colon = strchr(raw, ':');
    if (!colon) return false;

    int addr_len = (int)(colon - raw);
    if (addr_len != 6) return false;

    const char *vs = colon + 1;
    int val_len = 0;
    while (vs[val_len] && vs[val_len] != ' ' && vs[val_len] != '\r' && vs[val_len] != '\n') {
        val_len++;
    }
    if (val_len != 2 && val_len != 4) return false;

    uint32_t addr = 0u, val = 0u;
    if (!parse_hex_u32(raw, 6, &addr)) return false;
    if (!parse_hex_u32(vs, val_len, &val)) return false;

    *addr_out    = addr & 0x00FFFFFFu;
    *val_out     = (uint16_t)val;
    *is_byte_out = (val_len == 2) ? 1u : 0u;
    return true;
}

void gen_cheat_clear(void)
{
    memset(g_gen.cheats, 0, sizeof(g_gen.cheats));
    g_gen.rom_cheat_active  = 0u;
    g_gen.wram_cheat_active = 0u;
    gen_cheat_rebuild_rom_maps();
}

bool gen_cheat_set(uint32_t index, const char *code, bool enabled)
{
    if (index >= GEN_MAX_CHEATS) return false;
    gen_cheat_t *c = &g_gen.cheats[index];

    if (!code || code[0] == '\0') {
        memset(c, 0, sizeof(*c));
        return true;
    }

    /* Trim leading spaces */
    while (*code == ' ' || *code == '\t') code++;

    uint32_t addr = 0u;
    uint16_t val  = 0u;
    uint8_t  is_byte = 0u;
    bool ok = false;

    if (strchr(code, ':') != NULL) {
        ok = parse_par_code(code, &addr, &val, &is_byte);
    } else {
        ok = parse_game_genie(code, &addr, &val);
        is_byte = 0u;
    }

    if (!ok) return false;

    c->addr    = addr;
    c->val     = val;
    c->is_byte = is_byte;
    c->enabled = enabled ? 1u : 0u;
    return true;
}

void gen_cheat_rebuild_rom_maps(void)
{
    uint8_t has_rom  = 0u;
    uint8_t has_wram = 0u;
    bool explicit_csum = false;

    for (uint32_t i = 0; i < GEN_MAX_CHEATS; i++) {
        if (!g_gen.cheats[i].enabled) continue;
        if (g_gen.cheats[i].addr < 0x00400000u) {
            has_rom = 1u;
            if ((g_gen.cheats[i].addr & 0x00FFFFFEu) == 0x00018Eu) {
                explicit_csum = true;
            }
        } else if (g_gen.cheats[i].addr >= 0x00E00000u) {
            has_wram = 1u;
        }
    }

    uint32_t saved_pc = 0u;
    bool had_pc = (C68K_GEN.BasePC != 0u);
    if (had_pc) {
        saved_pc = C68k_GEN_Get_Reg(&C68K_GEN, C68K_PC);
    }

    g_gen.auto_csum_active = 0u;
    g_gen.auto_csum_val    = 0u;
    g_gen.wram_cheat_active = has_wram;

    /* Automatically compensate Sega Genesis header checksum ($00018E) when
     * Game Genie / ROM cheats are active so games boot without red-screen
     * lockout and without needing a manual Master Code. */
    if (has_rom && !explicit_csum && g_gen.rom_blob != NULL && g_gen.num_pages > 0u) {
        g_gen.rom_cheat_active = 0u;
        gen_mem_rebuild_rom_map();

        const uint8_t *pg0 = gen_rom_get_page(0u);
        uint16_t orig_csum = *(const uint16_t *)(pg0 + 0x018Eu);
        uint32_t rom_end   = ((uint32_t)(*(const uint16_t *)(pg0 + 0x01A4u)) << 16) |
                             (uint32_t)(*(const uint16_t *)(pg0 + 0x01A6u));
        uint32_t sum_end   = (rom_end < g_gen.rom_size) ? rom_end : (g_gen.rom_size - 1u);

        if (sum_end >= 0x000201u) {
            uint16_t delta = 0u;
            for (uint32_t i = 0; i < GEN_MAX_CHEATS; i++) {
                const gen_cheat_t *ci = &g_gen.cheats[i];
                if (!ci->enabled || ci->addr >= 0x00400000u) continue;
                uint32_t waddr = ci->addr & 0x00FFFFFEu;
                if (waddr < 0x000200u || waddr > sum_end) continue;

                /* Count each patched ROM word exactly once */
                bool dup = false;
                for (uint32_t k = 0; k < i; k++) {
                    if (g_gen.cheats[k].enabled &&
                        g_gen.cheats[k].addr < 0x00400000u &&
                        (g_gen.cheats[k].addr & 0x00FFFFFEu) == waddr) {
                        dup = true;
                        break;
                    }
                }
                if (dup) continue;

                const uint8_t *pg = gen_rom_get_page(waddr >> GEN_PAGE_SHIFT);
                uint16_t orig = *(const uint16_t *)(pg + (waddr & (GEN_PAGE_SIZE - 2u)));
                uint16_t patched = orig;
                for (uint32_t j = i; j < GEN_MAX_CHEATS; j++) {
                    const gen_cheat_t *cj = &g_gen.cheats[j];
                    if (!cj->enabled || cj->addr >= 0x00400000u) continue;
                    if ((cj->addr & 0x00FFFFFEu) != waddr) continue;
                    if (cj->is_byte) {
                        if (cj->addr & 1u)
                            patched = (uint16_t)((patched & 0xFF00u) | (cj->val & 0x00FFu));
                        else
                            patched = (uint16_t)((patched & 0x00FFu) | ((cj->val & 0x00FFu) << 8));
                    } else {
                        patched = cj->val;
                    }
                }
                delta = (uint16_t)(delta + patched - orig);
            }
            if (delta != 0u) {
                g_gen.auto_csum_active = 1u;
                g_gen.auto_csum_val    = (uint16_t)(orig_csum + delta);
            }
        }
    }

    g_gen.rom_cheat_active = has_rom;

    /* Flush writable RAM cache so ROM slots reload with updated patches (0 Flash writes!) */
    gen_mem_rebuild_rom_map();
    if (had_pc && g_gen.rom_blob != NULL && g_gen.num_pages > 0u) {
        C68k_GEN_Set_Reg(&C68K_GEN, C68K_PC, saved_pc);
    }
}

void gen_cheat_commit(void)
{
    gen_cheat_rebuild_rom_maps();
    if (g_gen.wram_cheat_active) {
        gen_cheat_apply_wram();
    }
}

void gen_cheat_apply_wram(void)
{
    if (!g_gen.wram_cheat_active) return;

    for (uint32_t i = 0; i < GEN_MAX_CHEATS; i++) {
        const gen_cheat_t *c = &g_gen.cheats[i];
        if (!c->enabled || c->addr < 0x00E00000u) continue;
        uint32_t off = c->addr & 0xFFFFu;
        if (c->is_byte) {
            g_gen_wram[off ^ 1u] = (uint8_t)c->val;
        } else {
            off &= 0xFFFEu;
            *(uint16_t *)(g_gen_wram + off) = c->val;
        }
    }
}

bool gen_cheat_rom_read16(uint32_t addr, uint16_t *out_val)
{
    if (!g_gen.rom_cheat_active || !out_val) return false;
    addr &= 0x00FFFFFEu;
    for (uint32_t i = 0; i < GEN_MAX_CHEATS; i++) {
        const gen_cheat_t *c = &g_gen.cheats[i];
        if (c->enabled && !c->is_byte && (c->addr & 0x00FFFFFEu) == addr) {
            *out_val = c->val;
            return true;
        }
    }
    if (g_gen.auto_csum_active && addr == 0x00018Eu) {
        *out_val = g_gen.auto_csum_val;
        return true;
    }
    return false;
}

bool gen_cheat_rom_read8(uint32_t addr, uint8_t *out_val)
{
    if (!g_gen.rom_cheat_active || !out_val) return false;
    addr &= 0x00FFFFFFu;
    for (uint32_t i = 0; i < GEN_MAX_CHEATS; i++) {
        const gen_cheat_t *c = &g_gen.cheats[i];
        if (!c->enabled || c->addr >= 0x00400000u) continue;
        if (c->is_byte && c->addr == addr) {
            *out_val = (uint8_t)c->val;
            return true;
        }
        if (!c->is_byte && (c->addr & 0x00FFFFFEu) == (addr & 0x00FFFFFEu)) {
            *out_val = (addr & 1u) ? (uint8_t)(c->val & 0xFFu) : (uint8_t)(c->val >> 8);
            return true;
        }
    }
    if (g_gen.auto_csum_active && (addr & 0x00FFFFFEu) == 0x00018Eu) {
        *out_val = (addr & 1u) ? (uint8_t)(g_gen.auto_csum_val & 0xFFu)
                               : (uint8_t)(g_gen.auto_csum_val >> 8);
        return true;
    }
    return false;
}
