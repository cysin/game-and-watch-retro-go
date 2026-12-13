#include "snes_internal.h"

/* Global state allocations placed into optimal STM32H7B0 memory regions */
SNES_DTCM snes_sys_t         g_snes;
SNES_DTCM snes_cpu_t         g_cpu;
SNES_DTCM snes_dma_ch_t      g_dma[8];
SNES_DTCM snes_ppu_t         g_ppu;
SNES_DTCM snes_linebuf_t     g_line;
SNES_DTCM snes_smp_t         g_smp;
SNES_DTCM snes_dsp_t         g_dsp;
SNES_DTCM snes_cheat_state_t g_cheat;
SNES_DTCM uint8_t           *g_map[4096];
SNES_DTCM snes_cache_dir_t   g_cache_dir;

SNES_AXI  uint8_t            g_wram[128 * 1024];
SNES_AXI  uint8_t            g_vram[64 * 1024];
SNES_AXI  uint32_t           g_vram_4bpp[2048][8];
SNES_AXI  uint8_t            g_aram[64 * 1024];
SNES_AXI  uint8_t           *g_write_map[4096];
SNES_AXI  uint16_t           g_rom_page_blk[4096];
SNES_AXI  uint8_t            g_block_cache[SNES_CACHE_SLOTS][SNESX_BLOCK_SIZE];
SNES_AXI  uint8_t            g_cheat_pages[SNES_CHEAT_SHADOW_SLOTS][4096];

SNES_SRAM4 uint8_t           g_sram[32 * 1024];

static uint32_t mem_crc32(const uint8_t *data, uint32_t len)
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

static uint16_t rd16_le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static int score_raw_header(const uint8_t *rom, uint32_t len, uint32_t off, uint8_t kind)
{
    if (off + 0x40u > len) return -1000;
    const uint8_t *h = rom + off;
    int score = 0;

    uint16_t comp = rd16_le(h + 28);
    uint16_t chk  = rd16_le(h + 30);
    uint16_t rst  = rd16_le(h + 0x3C);
    uint8_t map_mode = h[21];
    uint8_t rom_sz   = h[23];
    uint8_t sram_sz  = h[24];
    uint8_t country  = h[25];

    if ((uint16_t)(comp ^ chk) == 0xFFFFu && chk != 0u && comp != 0u) score += 10;
    if (rst >= 0x8000u) score += 6; else score -= 20;

    uint32_t rst_off = (kind == SNES_MAP_LOROM) ? (rst & 0x7FFFu)
                     : (kind == SNES_MAP_HIROM) ? rst
                     : (0x400000u + rst);
    if (rst_off < len) {
        uint8_t op = rom[rst_off];
        if (op == 0x78 || op == 0x18 || op == 0xD8 || op == 0x4C ||
            op == 0x5C || op == 0xA9 || op == 0xA2 || op == 0x9C || op == 0x20) {
            score += 8;
        } else if (op == 0x00 || op == 0xFF || op == 0xDB || op == 0x42) {
            score -= 8;
        }
    }

    if (rom_sz >= 7 && rom_sz <= 14) score += 3;
    if (sram_sz <= 8) score += 2;
    if (country <= 0x14) score += 2;

    int ascii_ok = 0;
    for (int i = 0; i < 21; i++) {
        if ((h[i] >= 0x20 && h[i] <= 0x7E) || h[i] == 0x00) ascii_ok++;
    }
    if (ascii_ok == 21) score += 4;
    else if (ascii_ok < 15) score -= 6;

    uint8_t mode_lo = map_mode & 0x0Fu;
    if (kind == SNES_MAP_LOROM && (map_mode & 0x20) && (mode_lo == 0 || mode_lo == 2 || mode_lo == 3)) score += 4;
    else if (kind == SNES_MAP_HIROM && (map_mode & 0x20) && mode_lo == 1) score += 4;
    else if (kind == SNES_MAP_EXHIROM && (map_mode & 0x20) && mode_lo == 5) score += 6;
    return score;
}

static uint32_t mirror_rom_offset(uint32_t off, uint32_t rom_size)
{
    if (rom_size == 0) return 0;
    if ((rom_size & (rom_size - 1u)) == 0u) {
        return off & (rom_size - 1u);
    }
    /* Non-power-of-two ROMs (e.g. 1.5 MB / 3.0 MB Final Fight 3):
     * Power-of-two base + upper-half mirror (standard SNES address decoder!).
     * E.g. 3 MB = 2 MB + 1 MB: offsets 0..2MB-1 direct; 2MB..3MB-1 direct; 3MB..4MB-1 mirrors 2MB..3MB-1. */
    uint32_t base = 1u;
    while ((base << 1) <= rom_size) base <<= 1;
    uint32_t rem = rom_size - base;
    uint32_t span = base << 1;
    off &= (span - 1u);
    if (off < base) return off;
    uint32_t hi = off - base;
    /* Mirror within rem (rem is power of two for 1.5MB/3MB/6MB) */
    if ((rem & (rem - 1u)) == 0u) {
        return base + (hi & (rem - 1u));
    }
    return base + (hi % rem);
}

void snes_mem_reset_cache(void)
{
    g_cache_dir.tick = 1u;
    for (uint32_t i = 0; i < SNES_CACHE_SLOTS; i++) {
        g_cache_dir.slots[i].blk_id = 0xFFFFu;
        g_cache_dir.slots[i].mapped_count = 0u;
        g_cache_dir.slots[i].last_use = 0u;
    }
    memset(g_cache_dir.blk_to_slot, -1, sizeof(g_cache_dir.blk_to_slot));
}

/* Map a single 4 KB CPU page to a ROM offset (in bytes, 4 KB aligned). */
static void map_rom_page(uint32_t page, uint32_t rom_off)
{
    rom_off = mirror_rom_offset(rom_off, g_snes.rom_size);
    uint16_t half_blk = (uint16_t)(rom_off >> 12);
    g_rom_page_blk[page] = half_blk;

    if (!g_snes.is_compressed) {
        g_map[page] = (uint8_t *)(uintptr_t)(g_snes.rom_base + rom_off);
    } else {
        uint32_t blk = half_blk >> 1;
        uint32_t half = half_blk & 1u;
        uint32_t entry = g_snes.snesx_entries[blk];
        if (entry & SNESX_BLK_FLAG_RAW) {
            uint32_t off = entry & SNESX_BLK_OFF_MASK;
            g_map[page] = (uint8_t *)(uintptr_t)(g_snes.rom_base + off + (half << 12));
        } else {
            g_map[page] = SNES_MAP_ROM_MISS;
        }
    }
    g_write_map[page] = SNES_MAP_OPEN_BUS;
}

void snes_mem_rebuild_base_map(void)
{
    snes_mem_reset_cache();

    for (uint32_t p = 0; p < 4096u; p++) {
        g_map[p] = SNES_MAP_OPEN_BUS;
        g_write_map[p] = SNES_MAP_OPEN_BUS;
        g_rom_page_blk[p] = 0xFFFFu;
    }

    /* Banks $00-$3F and $80-$BF: System area $0000-$7FFF */
    for (uint32_t half = 0; half < 2u; half++) {
        uint32_t bank_base = half ? 0x80u : 0x00u;
        for (uint32_t b = 0; b < 0x40u; b++) {
            uint32_t p0 = (bank_base + b) << 4;
            /* $0000-$1FFF: 8 KB WRAM mirror */
            g_map[p0 + 0] = g_write_map[p0 + 0] = g_wram + 0x0000;
            g_map[p0 + 1] = g_write_map[p0 + 1] = g_wram + 0x1000;
            /* $2000-$2FFF: PPU + APU + WRAM port */
            g_map[p0 + 2] = g_write_map[p0 + 2] = SNES_MAP_PPU;
            /* $3000-$3FFF: Expansion / DSP / Open bus */
            g_map[p0 + 3] = g_write_map[p0 + 3] = SNES_MAP_OPEN_BUS;
            /* $4000-$4FFF: CPU I/O + Joypad + DMA */
            g_map[p0 + 4] = g_write_map[p0 + 4] = SNES_MAP_CPU_IO;
            /* $5000-$5FFF: Open bus */
            g_map[p0 + 5] = g_write_map[p0 + 5] = SNES_MAP_OPEN_BUS;
            /* $6000-$7FFF: HiROM SRAM in banks $20-$3F/$A0-$BF */
            if (g_snes.map_type != SNES_MAP_LOROM && b >= 0x20u && g_snes.sram_size > 0u) {
                g_map[p0 + 6] = g_write_map[p0 + 6] = SNES_MAP_SRAM;
                g_map[p0 + 7] = g_write_map[p0 + 7] = SNES_MAP_SRAM;
            }
        }
    }

    if (g_snes.map_type == SNES_MAP_LOROM) {
        /* LoROM:
         * - Banks $00-$7D, $80-$FF: $8000-$FFFF maps 32 KB per bank
         * - Banks $40-$7D, $C0-$FF: $0000-$7FFF mirrors $8000-$FFFF (unless SRAM at $70-$7D/$F0-$FF) */
        for (uint32_t bank = 0; bank < 0x100u; bank++) {
            if (bank == 0x7Eu || bank == 0x7Fu) continue;
            uint32_t b_eff = bank & 0x7Fu;
            uint32_t rom_bank_off = b_eff << 15; /* 32 KB per bank */
            uint32_t p0 = bank << 4;

            /* Upper half $8000-$FFFF -> ROM */
            for (uint32_t k = 0; k < 8u; k++) {
                map_rom_page(p0 + 8u + k, rom_bank_off + (k << 12));
            }
            /* Lower half of banks $40-$7D and $C0-$FF */
            if (b_eff >= 0x40u) {
                bool is_sram_bank = (g_snes.sram_size > 0u) && (b_eff >= 0x70u);
                for (uint32_t k = 0; k < 8u; k++) {
                    if (is_sram_bank) {
                        g_map[p0 + k] = g_write_map[p0 + k] = SNES_MAP_SRAM;
                    } else {
                        map_rom_page(p0 + k, rom_bank_off + (k << 12));
                    }
                }
            }
        }
    } else if (g_snes.map_type == SNES_MAP_HIROM) {
        /* HiROM:
         * - Banks $00-$3F, $80-$BF: $8000-$FFFF -> upper 32 KB of each 64 KB ROM bank
         * - Banks $40-$7D, $C0-$FF: $0000-$FFFF -> full 64 KB linear ROM */
        for (uint32_t bank = 0; bank < 0x100u; bank++) {
            if (bank == 0x7Eu || bank == 0x7Fu) continue;
            uint32_t b_eff = bank & 0x3Fu;
            uint32_t rom_bank_off = b_eff << 16; /* 64 KB per bank */
            uint32_t p0 = bank << 4;

            for (uint32_t k = 8u; k < 16u; k++) {
                map_rom_page(p0 + k, rom_bank_off + (k << 12));
            }
            if ((bank & 0x7Fu) >= 0x40u) {
                for (uint32_t k = 0; k < 8u; k++) {
                    map_rom_page(p0 + k, rom_bank_off + (k << 12));
                }
            }
        }
    } else {
        /* ExHiROM (> 4 MB):
         * - Banks $C0-$FF: first 4 MB (0x000000..0x3FFFFF)
         * - Banks $40-$7D: upper ROM (0x400000..0x7DFFFF)
         * - Banks $80-$BF $8000-$FFFF: mirrors $C0-$FF upper halves
         * - Banks $00-$3F $8000-$FFFF: mirrors $40-$7F upper halves */
        for (uint32_t bank = 0; bank < 0x100u; bank++) {
            if (bank == 0x7Eu || bank == 0x7Fu) continue;
            uint32_t p0 = bank << 4;
            uint32_t rom_bank_off = ((bank & 0x3Fu) << 16) + ((bank & 0x80u) ? 0u : 0x400000u);
            for (uint32_t k = 8u; k < 16u; k++) {
                map_rom_page(p0 + k, rom_bank_off + (k << 12));
            }
            if ((bank & 0x7Fu) >= 0x40u) {
                for (uint32_t k = 0; k < 8u; k++) {
                    map_rom_page(p0 + k, rom_bank_off + (k << 12));
                }
            }
        }
    }

    /* Banks $7E-$7F: Full 128 KB WRAM */
    for (uint32_t k = 0; k < 16u; k++) {
        uint32_t p7e = (0x7Eu << 4) + k;
        uint32_t p7f = (0x7Fu << 4) + k;
        g_map[p7e] = g_write_map[p7e] = g_wram + (k << 12);
        g_map[p7f] = g_write_map[p7f] = g_wram + 0x10000u + (k << 12);
        g_rom_page_blk[p7e] = 0xFFFFu;
        g_rom_page_blk[p7f] = 0xFFFFu;
    }
}

bool snes_mem_init(const uint8_t *rom_data, uint32_t rom_size)
{
    if (!rom_data || rom_size < 0x8000u) return false;
    memset(&g_snes, 0, sizeof(g_snes));

    uint32_t magic = (uint32_t)rom_data[0] | ((uint32_t)rom_data[1] << 8) |
                     ((uint32_t)rom_data[2] << 16) | ((uint32_t)rom_data[3] << 24);

    if (magic == SNESX_MAGIC && rom_size >= sizeof(snesx_header_t)) {
        snesx_header_t sh;
        memcpy(&sh, rom_data, sizeof(sh));
        if (sh.version != SNESX_VERSION || sh.block_count == 0 ||
            sh.block_count > SNES_MAX_ROM_BLOCKS ||
            sizeof(sh) + sh.block_count * 4u > rom_size) {
            return false;
        }
        g_snes.rom_base      = rom_data;
        g_snes.snesx_entries = (const uint32_t *)(const void *)(rom_data + sizeof(snesx_header_t));
        g_snes.rom_file_size = rom_size;
        g_snes.rom_size      = sh.rom_size;
        g_snes.block_count   = sh.block_count;
        g_snes.sram_size     = (sh.sram_size > sizeof(g_sram)) ? sizeof(g_sram) : sh.sram_size;
        g_snes.sram_mask     = (g_snes.sram_size > 0u) ? (g_snes.sram_size - 1u) : 0u;
        g_snes.crc32         = sh.crc32;
        g_snes.map_type      = sh.map_type;
        g_snes.is_fastrom    = (sh.flags & SNESX_FLAG_FASTROM) ? 1u : 0u;
        g_snes.is_pal        = (sh.flags & SNESX_FLAG_PAL) ? 1u : 0u;
        g_snes.is_compressed = 1u;
        memcpy(g_snes.title, sh.title, sizeof(g_snes.title));
    } else {
        /* Raw uncompressed .sfc/.smc ROM */
        uint32_t smc_off = ((rom_size % 1024u) == 512u) ? 512u : 0u;
        const uint8_t *rom = rom_data + smc_off;
        uint32_t rlen = rom_size - smc_off;
        if (rlen < 0x8000u) return false;

        int s_lo = score_raw_header(rom, rlen, 0x7FC0u, SNES_MAP_LOROM);
        int s_hi = score_raw_header(rom, rlen, 0xFFC0u, SNES_MAP_HIROM);
        int s_ex = (rlen > 0x40FFC0u) ? score_raw_header(rom, rlen, 0x40FFC0u, SNES_MAP_EXHIROM) : -2000;
        uint32_t hdr_off = 0x7FC0u;
        uint8_t map_type = SNES_MAP_LOROM;
        if (s_ex > s_hi && s_ex >= s_lo) { hdr_off = 0x40FFC0u; map_type = SNES_MAP_EXHIROM; }
        else if (s_hi > s_lo)            { hdr_off = 0xFFC0u;   map_type = SNES_MAP_HIROM; }

        const uint8_t *h = rom + hdr_off;
        uint8_t map_mode = h[21];
        uint8_t sram_code = h[24];
        uint8_t country = h[25];
        uint32_t sram_sz = (sram_code > 0 && sram_code <= 8) ? (1024u << sram_code) : 0u;
        if (sram_sz > sizeof(g_sram)) sram_sz = sizeof(g_sram);

        g_snes.rom_base      = rom;
        g_snes.snesx_entries = NULL;
        g_snes.rom_file_size = rlen;
        g_snes.rom_size      = rlen;
        g_snes.block_count   = (rlen + SNESX_BLOCK_SIZE - 1u) / SNESX_BLOCK_SIZE;
        g_snes.sram_size     = sram_sz;
        g_snes.sram_mask     = (sram_sz > 0u) ? (sram_sz - 1u) : 0u;
        g_snes.crc32         = mem_crc32(rom, rlen);
        g_snes.map_type      = map_type;
        g_snes.is_fastrom    = ((map_mode & 0x10u) && map_mode != 0x53u) ? 1u : 0u;
        g_snes.is_pal        = ((country >= 2 && country <= 12) || country == 17 || country == 18) ? 1u : 0u;
        g_snes.is_compressed = 0u;

        for (int i = 0; i < 21; i++) {
            uint8_t c = h[i];
            g_snes.title[i] = (c >= 0x20 && c <= 0x7E) ? (char)c : ' ';
        }
        int e = 20;
        while (e >= 0 && g_snes.title[e] == ' ') g_snes.title[e--] = '\0';
        g_snes.title[21] = '\0';
    }

    memset(g_wram, 0x55, sizeof(g_wram));
    memset(g_vram, 0x00, sizeof(g_vram));
    memset(g_aram, 0x00, sizeof(g_aram));
    memset(g_sram, 0xFF, sizeof(g_sram));

    snes_mem_rebuild_base_map();
    return true;
}

/* Decompress or read a 4 KB ROM half-block into dst4k (used by cheat shadow pages). */
bool snes_mem_read_rom_halfblk(uint16_t half_blk, uint8_t *dst4k)
{
    uint32_t blk = half_blk >> 1;
    uint32_t half = half_blk & 1u;
    if (!g_snes.is_compressed) {
        uint32_t off = ((uint32_t)half_blk) << 12;
        if (off + 4096u > g_snes.rom_size) return false;
        memcpy(dst4k, g_snes.rom_base + off, 4096u);
        return true;
    }
    if (blk >= g_snes.block_count) return false;
    uint32_t entry = g_snes.snesx_entries[blk];
    if (entry & SNESX_BLK_FLAG_RAW) {
        uint32_t off = entry & SNESX_BLK_OFF_MASK;
        memcpy(dst4k, g_snes.rom_base + off + (half << 12), 4096u);
        return true;
    }
    /* Check if already in cache */
    int8_t s = g_cache_dir.blk_to_slot[blk];
    if (s >= 0) {
        memcpy(dst4k, g_block_cache[(uint32_t)s] + (half << 12), 4096u);
        return true;
    }
    /* Decompress into LRU cache slot, then copy the requested 4 KB half */
    uint8_t *slot_base = NULL;
    uint32_t victim = 0;
    uint32_t oldest = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < SNES_CACHE_SLOTS; i++) {
        if (g_cache_dir.slots[i].blk_id == 0xFFFFu) { victim = i; break; }
        if (g_cache_dir.slots[i].last_use < oldest) { oldest = g_cache_dir.slots[i].last_use; victim = i; }
    }
    snes_cache_slot_t *sv = &g_cache_dir.slots[victim];
    if (sv->blk_id != 0xFFFFu) {
        uint16_t old_blk = sv->blk_id;
        if (sv->mapped_count <= SNES_CACHE_MAX_PAGES) {
            for (uint32_t i = 0; i < sv->mapped_count; i++) {
                uint16_t mp = sv->mapped_pages[i];
                if ((uintptr_t)g_map[mp] >= (uintptr_t)g_block_cache[victim] &&
                    (uintptr_t)g_map[mp] < (uintptr_t)(g_block_cache[victim] + SNESX_BLOCK_SIZE)) {
                    g_map[mp] = SNES_MAP_ROM_MISS;
                }
            }
        } else {
            for (uint32_t p = 0; p < 4096u; p++) {
                if ((g_rom_page_blk[p] >> 1) == old_blk &&
                    (uintptr_t)g_map[p] >= (uintptr_t)g_block_cache[victim] &&
                    (uintptr_t)g_map[p] < (uintptr_t)(g_block_cache[victim] + SNESX_BLOCK_SIZE)) {
                    g_map[p] = SNES_MAP_ROM_MISS;
                }
            }
        }
        g_cache_dir.blk_to_slot[old_blk] = -1;
        g_pc.page = 0xFFFFFFFFu;
    }
    const uint8_t *src = g_snes.rom_base + (entry & SNESX_BLK_OFF_MASK);
    uint16_t comp_len = (uint16_t)src[0] | ((uint16_t)src[1] << 8);
    slot_base = g_block_cache[victim];
    if (snesx_lz4_decode(src + 2u, comp_len, slot_base, SNESX_BLOCK_SIZE) != (int)SNESX_BLOCK_SIZE) {
        sv->blk_id = 0xFFFFu;
        sv->mapped_count = 0;
        return false;
    }
    sv->blk_id = (uint16_t)blk;
    sv->mapped_count = 0;
    sv->last_use = ++g_cache_dir.tick;
    g_cache_dir.blk_to_slot[blk] = (int8_t)victim;
    memcpy(dst4k, slot_base + (half << 12), 4096u);
    return true;
}

static inline void bind_cache_page(uint32_t slot_idx, uint32_t page, uint32_t half)
{
    snes_cache_slot_t *sl = &g_cache_dir.slots[slot_idx];
    g_map[page] = g_block_cache[slot_idx] + (half << 12);
    if (sl->mapped_count < SNES_CACHE_MAX_PAGES) {
        sl->mapped_pages[sl->mapped_count++] = (uint16_t)page;
    } else {
        sl->mapped_count = 0xFFu; /* Overflow sentinel -> full scan on evict */
    }
}

/* Fault handler for .snesx compressed ROM pages (rarely called; lives in cached AXI SRAM to save ITCM). */
SNES_NOINLINE uint8_t *snes_mem_fault_rom(uint32_t page)
{
    uint16_t half_blk = g_rom_page_blk[page];
    uint32_t blk = half_blk >> 1;
    uint32_t half = half_blk & 1u;

    /* Fast check: is this 8 KB block already resident via another bank mirror? */
    int8_t existing = g_cache_dir.blk_to_slot[blk];
    if (existing >= 0) {
        uint32_t si = (uint32_t)existing;
        g_cache_dir.slots[si].last_use = ++g_cache_dir.tick;
        bind_cache_page(si, page, half);
        g_snes.stats.cache_hits++;
        return g_map[page];
    }

    g_snes.stats.cache_misses++;

    /* Pick LRU victim slot */
    uint32_t victim = 0;
    uint32_t oldest = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < SNES_CACHE_SLOTS; i++) {
        if (g_cache_dir.slots[i].blk_id == 0xFFFFu) {
            victim = i;
            break;
        }
        if (g_cache_dir.slots[i].last_use < oldest) {
            oldest = g_cache_dir.slots[i].last_use;
            victim = i;
        }
    }

    snes_cache_slot_t *sv = &g_cache_dir.slots[victim];
    if (sv->blk_id != 0xFFFFu) {
        uint16_t old_blk = sv->blk_id;
        uintptr_t lo = (uintptr_t)g_block_cache[victim];
        uintptr_t hi = lo + SNESX_BLOCK_SIZE;
        if (sv->mapped_count <= SNES_CACHE_MAX_PAGES) {
            for (uint32_t i = 0; i < sv->mapped_count; i++) {
                uint16_t mp = sv->mapped_pages[i];
                uintptr_t cur = (uintptr_t)g_map[mp];
                if (cur >= lo && cur < hi) {
                    g_map[mp] = SNES_MAP_ROM_MISS;
                }
            }
        } else {
            for (uint32_t p = 0; p < 4096u; p++) {
                if ((g_rom_page_blk[p] >> 1) == old_blk) {
                    uintptr_t cur = (uintptr_t)g_map[p];
                    if (cur >= lo && cur < hi) {
                        g_map[p] = SNES_MAP_ROM_MISS;
                    }
                }
            }
        }
        g_cache_dir.blk_to_slot[old_blk] = -1;
        g_pc.page = 0xFFFFFFFFu;
    }

    uint32_t entry = g_snes.snesx_entries[blk];
    const uint8_t *src = g_snes.rom_base + (entry & SNESX_BLK_OFF_MASK);
    uint16_t comp_len = (uint16_t)src[0] | ((uint16_t)src[1] << 8);
    uint8_t *dst = g_block_cache[victim];

    snesx_lz4_decode(src + 2u, comp_len, dst, SNESX_BLOCK_SIZE);

    sv->blk_id = (uint16_t)blk;
    sv->mapped_count = 0;
    sv->last_use = ++g_cache_dir.tick;
    g_cache_dir.blk_to_slot[blk] = (int8_t)victim;

    bind_cache_page(victim, page, half);
    /* Proactively bind the paired 4 KB neighbor if it belongs to the same 8 KB block & isn't cheated */
    uint32_t pair_page = page ^ 1u;
    if (g_rom_page_blk[pair_page] == (half_blk ^ 1u) && g_map[pair_page] == SNES_MAP_ROM_MISS) {
        bind_cache_page(victim, pair_page, half ^ 1u);
    }

    return g_map[page];
}

static inline uint32_t sram_offset(uint32_t addr)
{
    if (g_snes.map_type == SNES_MAP_LOROM) {
        /* LoROM SRAM: banks $70-$7D/$F0-$FF, lower 32 KB ($0000-$7FFF) */
        uint32_t b = (addr >> 16) & 0x0Fu;
        return ((b << 15) | (addr & 0x7FFFu)) & g_snes.sram_mask;
    }
    /* HiROM SRAM: banks $20-$3F/$A0-$BF, $6000-$7FFF (8 KB per bank) */
    uint32_t b = ((addr >> 16) - 0x20u) & 0x1Fu;
    return ((b << 13) | (addr & 0x1FFFu)) & g_snes.sram_mask;
}

SNES_NOINLINE uint8_t snes_read8_slow(uint32_t addr, uint8_t *p)
{
    uint32_t kind = (uint32_t)(uintptr_t)p;
    uint8_t v = g_cpu.mdr;

    if (kind == (uint32_t)(uintptr_t)SNES_MAP_ROM_MISS) {
        uint8_t *base = snes_mem_fault_rom((addr >> 12) & 0xFFFu);
        v = base[addr & 0x0FFFu];
        g_cpu.mdr = v;
        return v;
    }
    if (kind == (uint32_t)(uintptr_t)SNES_MAP_PPU) {
        uint16_t lo = (uint16_t)(addr & 0xFFFFu);
        if (lo >= 0x2140u && lo <= 0x217Fu) {
            v = snes_smp_port_read((uint8_t)(lo & 3u));
        } else if (lo == 0x2180u) {
            v = g_wram[g_cpu.wram_addr & 0x1FFFFu];
            g_cpu.wram_addr = (g_cpu.wram_addr + 1u) & 0x1FFFFu;
        } else if (lo >= 0x2100u && lo <= 0x213Fu) {
            v = snes_ppu_read(lo);
        }
        g_cpu.mdr = v;
        return v;
    }
    if (kind == (uint32_t)(uintptr_t)SNES_MAP_CPU_IO) {
        uint16_t lo = (uint16_t)(addr & 0xFFFFu);
        if (lo >= 0x4300u && lo <= 0x437Fu) {
            v = snes_dma_read(lo);
        } else {
            v = snes_cpu_io_read(lo);
        }
        g_cpu.mdr = v;
        return v;
    }
    if (kind == (uint32_t)(uintptr_t)SNES_MAP_SRAM) {
        if (g_snes.sram_size > 0u) {
            v = g_sram[sram_offset(addr)];
        }
        g_cpu.mdr = v;
        return v;
    }
    if (kind == (uint32_t)(uintptr_t)SNES_MAP_CHEAT) {
        v = snes_cheat_read_slow(addr);
        g_cpu.mdr = v;
        return v;
    }
    /* Open bus */
    return v;
}

SNES_NOINLINE void snes_write8_slow(uint32_t addr, uint8_t val, uint8_t *p)
{
    uint32_t kind = (uint32_t)(uintptr_t)p;
    if (kind == (uint32_t)(uintptr_t)SNES_MAP_PPU) {
        uint16_t lo = (uint16_t)(addr & 0xFFFFu);
        if (lo >= 0x2140u && lo <= 0x217Fu) {
            snes_smp_port_write((uint8_t)(lo & 3u), val);
        } else if (lo == 0x2180u) {
            g_wram[g_cpu.wram_addr & 0x1FFFFu] = val;
            g_cpu.wram_addr = (g_cpu.wram_addr + 1u) & 0x1FFFFu;
        } else if (lo == 0x2181u) {
            g_cpu.wram_addr = (g_cpu.wram_addr & 0x1FF00u) | val;
        } else if (lo == 0x2182u) {
            g_cpu.wram_addr = (g_cpu.wram_addr & 0x100FFu) | ((uint32_t)val << 8);
        } else if (lo == 0x2183u) {
            g_cpu.wram_addr = (g_cpu.wram_addr & 0x0FFFFu) | (((uint32_t)val & 1u) << 16);
        } else if (lo >= 0x2100u && lo <= 0x213Fu) {
            snes_ppu_write(lo, val);
        }
        return;
    }
    if (kind == (uint32_t)(uintptr_t)SNES_MAP_CPU_IO) {
        uint16_t lo = (uint16_t)(addr & 0xFFFFu);
        if (lo >= 0x4300u && lo <= 0x437Fu) {
            snes_dma_write(lo, val);
        } else {
            snes_cpu_io_write(lo, val);
        }
        return;
    }
    if (kind == (uint32_t)(uintptr_t)SNES_MAP_SRAM) {
        if (g_snes.sram_size > 0u) {
            uint32_t off = sram_offset(addr);
            if (g_sram[off] != val) {
                g_sram[off] = val;
                g_snes.sram_dirty = 1u;
            }
        }
        return;
    }
}
