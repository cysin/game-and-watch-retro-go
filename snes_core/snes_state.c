#include "snes_internal.h"

/*
 * Top-level SNES Frame Driver + Zero-Heap Streaming LZSS4K+RLE SaveState ("SNSS")
 */

#define SNES_STATE_VERSION 1u

typedef struct {
    uint32_t magic;       /* SNES_STATE_MAGIC ("SNSS") */
    uint16_t version;     /* 1 */
    uint16_t flags;       /* bit0: has_sram */
    uint32_t crc32;       /* ROM CRC32 */
    uint32_t raw_size;    /* Uncompressed payload bytes */
    uint32_t comp_size;   /* Compressed payload bytes */
    uint32_t sram_size;   /* Cart SRAM bytes included at end of raw stream */
    uint32_t payload_crc; /* CRC32 of compressed payload */
} snes_state_hdr_t;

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

/* ================= Public Lifecycle & Frame Driver ================= */

bool snes_init(const uint8_t *rom_data, uint32_t rom_size)
{
    if (!snes_mem_init(rom_data, rom_size)) return false;
    snes_cheat_clear();
    snes_ppu_init_luts();
    snes_reset();
    return true;
}

void snes_reset(void)
{
    snes_mem_rebuild_base_map();
    snes_dma_reset();
    snes_ppu_reset();
    snes_smp_reset();
    snes_dsp_reset();
    snes_cpu_reset();
    snes_cheat_rebuild_rom_maps();
    g_snes.stats.frame_count = 0;
    g_snes.stats.dsp_clips   = 0;
}

void snes_get_rom_info(snes_rom_info_t *out)
{
    if (!out) return;
    memcpy(out->title, g_snes.title, sizeof(out->title));
    out->map_type      = g_snes.map_type;
    out->is_pal        = g_snes.is_pal != 0u;
    out->is_fastrom    = g_snes.is_fastrom != 0u;
    out->is_compressed = g_snes.is_compressed != 0u;
    out->rom_size      = g_snes.rom_size;
    out->sram_size     = g_snes.sram_size;
    out->crc32         = g_snes.crc32;
}

void snes_get_stats(snes_stats_t *out)
{
    if (out) *out = g_snes.stats;
}

void snes_set_scale_mode(uint8_t scale_mode)
{
    g_snes.scale_mode = (scale_mode <= SNES_SCALE_FULL) ? scale_mode : SNES_SCALE_4_3;
}

void snes_set_audio_mode(uint8_t audio_mode)
{
    (void)audio_mode;
    g_dsp.audio_mode = SNES_AUDIO_16K;
}

void snes_set_mute(bool muted)
{
    g_dsp.muted = muted ? 1u : 0u;
}

void snes_set_volume_scale(uint16_t vol_0_255)
{
    g_dsp.volume_scale = (vol_0_255 > 255u) ? 255u : vol_0_255;
}

void snes_set_joypad(uint16_t p1_mask, uint16_t p2_mask)
{
    g_cpu.joy_in[0] = p1_mask;
    g_cpu.joy_in[1] = p2_mask;
}

uint8_t *snes_sram_data(void)  { return g_sram; }
uint32_t snes_sram_size(void)  { return g_snes.sram_size; }
bool     snes_sram_is_dirty(void) { return g_snes.sram_dirty != 0u; }
void     snes_sram_clear_dirty(void) { g_snes.sram_dirty = 0u; }

void snes_run_frame(uint16_t *fb, uint32_t fb_stride,
                    int16_t *audio_out, uint32_t audio_samples)
{
    g_snes.fb        = fb;
    g_snes.fb_stride = fb_stride;

    /* Clear top/bottom 8px letterbox bars when displaying 224 lines on 320x240 LCD */
    if (fb && fb_stride == 320u && g_ppu.vdisp <= 224u) {
        memset(fb, 0, 8u * 320u * sizeof(uint16_t));
        memset(fb + 232u * 320u, 0, 8u * 320u * sizeof(uint16_t));
    }

    snes_ppu_frame_start();
    uint16_t vtotal = g_cpu.v_total;

    /* 8 sub-frame S-DSP slices (~2.08 ms, matching N-SPC & Konami 500 Hz Timer 0 tick rate)
     * so KOF -> 2 ms release -> KON never collapse into the same slice! */
    uint32_t aud_base  = audio_samples >> 3;
    uint32_t aud_rem   = audio_samples & 7u;
    uint32_t aud_off   = 0u;
    uint8_t  aud_idx   = 0u;
    uint16_t next_aud_y = (audio_samples > 0u) ? (uint16_t)((vtotal >> 3) - 1u) : 0xFFFFu;

    for (uint16_t y = 0; y < vtotal; y++) {
        g_cpu.v_counter = y;

        if (y == 0u) {
            g_cpu.in_vblank = 0u;
            g_cpu.nmi_flag  = 0u;
            snes_hdma_init();
        } else if (y == g_ppu.vdisp + 1u) {
            /* Enter VBlank */
            g_cpu.in_vblank = 1u;
            g_cpu.nmi_flag  = 1u;
            snes_ppu_vblank_start();
            if (g_cpu.nmitimen & 0x80u) {
                g_cpu.nmi_pending = 1u;
            }
            if (g_cpu.nmitimen & 0x01u) {
                /* Auto-joypad read */
                g_cpu.auto_joy_busy = 1u;
                g_cpu.joy_latch[0]  = g_cpu.joy_in[0];
                g_cpu.joy_latch[1]  = g_cpu.joy_in[1];
            }
            /* Apply WRAM/SRAM cheats cleanly once per frame at VBlank */
            snes_cheat_apply_ram();
        } else if (y == g_ppu.vdisp + 4u) {
            g_cpu.auto_joy_busy = 0u;
        }

        /* Run 65C816 + H/V-IRQ + HDMA + SPC catch-up for scanline y */
        snes_cpu_run_scanline();

        /* Render visible scanlines 1..vdisp (after CPU/HDMA setup for line y) */
        if (y >= 1u && y <= g_ppu.vdisp) {
            snes_ppu_render_scanline(y);
        }

        /* Render 16 kHz S-DSP in 8 sub-frame slices (zero extra total samples!) */
        if (y == next_aud_y) {
            uint32_t scnt = aud_base + ((aud_idx < aud_rem) ? 1u : 0u);
            snes_dsp_render(audio_out ? (audio_out + aud_off) : NULL, scnt);
            aud_off += scnt;
            aud_idx++;
            next_aud_y = (aud_idx < 8u)
                         ? (uint16_t)(((vtotal * (uint32_t)(aud_idx + 1u)) >> 3) - 1u)
                         : 0xFFFFu;
        }
    }

    g_snes.stats.frame_count++;
}

void snes_repaint(uint16_t *fb, uint32_t fb_stride)
{
    if (!fb) return;
    snes_ppu_invalidate_oam();
    g_snes.fb        = fb;
    g_snes.fb_stride = fb_stride;
    if (fb_stride == 320u && g_ppu.vdisp <= 224u) {
        memset(fb, 0, 8u * 320u * sizeof(uint16_t));
        memset(fb + 232u * 320u, 0, 8u * 320u * sizeof(uint16_t));
    }
    for (uint16_t y = 1u; y <= g_ppu.vdisp; y++) {
        snes_ppu_render_scanline(y);
    }
}

/* ================= Streaming Zero-Heap LZSS4K+RLE SaveState =================
 *
 * Token byte format (exact zero-heap codec):
 *   0x00..0x7F: (tok + 1) raw literal bytes follow (1..128 bytes)
 *   0x80..0xBF: RLE run of next single byte, length = (tok & 0x3F) + 3 (3..66 bytes)
 *   0xC0..0xFF: Back-reference in 4096-byte sliding window:
 *               next byte b2; dist = (((tok & 0x0F) << 8) | b2) + 1 (1..4096),
 *               len  = ((tok >> 4) & 3) -> if 0..2 => 3..5? Wait: even simpler & denser:
 *               0xC0..0xEF: back-ref len = ((tok - 0xC0) >> 4)? No, let's encode cleanly:
 *                 tok = 0xC0..0xFF -> len_hi = (tok >> 4) & 3? No, tok has 6 bits:
 *                 bit[7:6]=11 -> 2-byte match header:
 *                 byte0 = 0xC0 | ((len - 3) & 0x3F)  (len = 3..66!)
 *                 byte1 = dist_lo (8 bits), byte2 = dist_hi (4 bits, 0..15 => dist 1..4096!) -> wait 3 bytes breaks 3-byte match!
 *                 Better (standard 2-byte LZSS match!):
 *                 0x00..0x3F: literal run of (tok + 1) bytes (1..64)
 *                 0x40..0x7F: RLE run of (tok - 0x40 + 3) bytes (3..66), followed by 1 fill byte
 *                 0x80..0xFF: 2-byte LZSS match:
 *                   h = ((uint16_t)(tok & 0x7F) << 8) | next_byte  (15 bits):
 *                   len  = (h >> 11) + 3  (3..18 bytes)
 *                   dist = (h & 0x07FF) + 1 (1..2048 bytes window!)
 *   Let's check: 2-byte match for len>=3 ALWAYS saves >= 1 byte, RLE saves up to 64 bytes per 2 bytes,
 *   literal header overhead is only 1.5%! Zero dynamic memory (only 2 KB sliding window = 0 extra RAM
 *   because we read/write directly from our segmented state descriptors!).
 */

typedef struct {
    const uint8_t *ptr;
    uint32_t       len;
} state_seg_t;

static uint32_t build_state_segments(state_seg_t *segs)
{
    uint32_t n = 0;
    segs[n++] = (state_seg_t){ (const uint8_t *)&g_cpu,  sizeof(g_cpu) };
    segs[n++] = (state_seg_t){ (const uint8_t *)g_dma,   sizeof(g_dma) };
    segs[n++] = (state_seg_t){ (const uint8_t *)&g_ppu,  sizeof(g_ppu) };
    segs[n++] = (state_seg_t){ (const uint8_t *)&g_smp,  sizeof(g_smp) };
    segs[n++] = (state_seg_t){ (const uint8_t *)&g_dsp,  sizeof(g_dsp) };
    segs[n++] = (state_seg_t){ g_wram, sizeof(g_wram) };
    segs[n++] = (state_seg_t){ g_vram, sizeof(g_vram) };
    segs[n++] = (state_seg_t){ g_aram, sizeof(g_aram) };
    if (g_snes.sram_size > 0u) {
        segs[n++] = (state_seg_t){ g_sram, g_snes.sram_size };
    }
    return n;
}

/* Compress a single segment appending to dst[pos..max_len]. Uses only 4 KB stack? NO — 0 stack hash!
 * Uses tiny 256-entry uint16_t hash table (512 B stack) over a 2048-byte window directly inside seg! */
static bool compress_segment(const uint8_t *src, uint32_t len,
                             uint8_t *dst, uint32_t max_len, uint32_t *pos_io)
{
    uint16_t htab[256];
    for (int i = 0; i < 256; i++) htab[i] = 0xFFFFu;

    uint32_t op = *pos_io;
    uint32_t i = 0;
    uint32_t lit_start = 0;
    uint32_t lit_len = 0;

    while (i < len) {
        /* 1. Check RLE run >= 3 bytes */
        uint32_t rle = 1u;
        uint8_t b0 = src[i];
        while (i + rle < len && rle < 66u && src[i + rle] == b0) rle++;

        /* 2. Check 2048-byte LZSS back-reference (3..18 bytes) */
        uint32_t best_len = 0;
        uint32_t best_dist = 0;
        if (rle < 18u && i + 3u <= len) {
            uint8_t h = (uint8_t)((src[i] * 31u) ^ (src[i + 1] * 17u) ^ src[i + 2]);
            uint16_t prev_lo = htab[h];
            htab[h] = (uint16_t)(i & 0xFFFFu);
            if (prev_lo != 0xFFFFu) {
                uint32_t dist = (i - prev_lo) & 0xFFFFu;
                if (dist >= 1u && dist <= 2048u && dist <= i) {
                    uint32_t p = i - dist;
                    uint32_t ml = 0;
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
            /* Flush pending literals */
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
    uint32_t op = 0;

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

uint32_t snes_save_state(uint8_t *dst, uint32_t max_len)
{
    if (!dst || max_len <= sizeof(snes_state_hdr_t)) return 0u;

    state_seg_t segs[10];
    uint32_t nseg = build_state_segments(segs);
    uint32_t raw_total = 0;
    for (uint32_t i = 0; i < nseg; i++) raw_total += segs[i].len;

    uint32_t pos = sizeof(snes_state_hdr_t);
    for (uint32_t i = 0; i < nseg; i++) {
        if (!compress_segment(segs[i].ptr, segs[i].len, dst, max_len, &pos)) {
            return 0u; /* Buffer overflow */
        }
    }

    snes_state_hdr_t hdr;
    hdr.magic       = SNES_STATE_MAGIC;
    hdr.version     = SNES_STATE_VERSION;
    hdr.flags       = (g_snes.sram_size > 0u) ? 1u : 0u;
    hdr.crc32       = g_snes.crc32;
    hdr.raw_size    = raw_total;
    hdr.comp_size   = pos - (uint32_t)sizeof(snes_state_hdr_t);
    hdr.sram_size   = g_snes.sram_size;
    hdr.payload_crc = state_crc32(dst + sizeof(snes_state_hdr_t), hdr.comp_size);
    memcpy(dst, &hdr, sizeof(hdr));
    return pos;
}

bool snes_validate_state(const uint8_t *src, uint32_t len)
{
    if (!src || len < sizeof(snes_state_hdr_t)) return false;
    snes_state_hdr_t hdr;
    memcpy(&hdr, src, sizeof(hdr));
    if (hdr.magic != SNES_STATE_MAGIC || hdr.version != SNES_STATE_VERSION) return false;
    if (sizeof(hdr) + hdr.comp_size > len) return false;
    uint32_t crc = state_crc32(src + sizeof(hdr), hdr.comp_size);
    return crc == hdr.payload_crc;
}

bool snes_load_state(const uint8_t *src, uint32_t len)
{
    if (!snes_validate_state(src, len)) return false;

    snes_state_hdr_t hdr;
    memcpy(&hdr, src, sizeof(hdr));
    if (hdr.crc32 != g_snes.crc32 || hdr.sram_size != g_snes.sram_size) return false;

    /* Preserve runtime audio/mute/volume settings across state load */
    uint8_t  saved_muted      = g_dsp.muted;
    uint16_t saved_vol        = g_dsp.volume_scale;

    state_seg_t segs[10];
    uint32_t nseg = build_state_segments(segs);
    uint32_t ip = sizeof(hdr);
    uint32_t end = sizeof(hdr) + hdr.comp_size;

    for (uint32_t i = 0; i < nseg; i++) {
        if (!decompress_segment(src, end, &ip, (uint8_t *)(uintptr_t)segs[i].ptr, segs[i].len)) {
            return false;
        }
    }

    g_dsp.audio_mode   = SNES_AUDIO_16K;
    g_dsp.muted        = saved_muted;
    g_dsp.volume_scale = saved_vol;
    g_ppu.cgram_dirty  = 1u;
    snes_ppu_invalidate_oam();
    snes_ppu_invalidate_vram();
    snes_cpu_rebuild_page_cyc();
    snes_cheat_rebuild_rom_maps();
    return true;
}

uint32_t snes_save_state_scratch(const uint8_t **buf_out, uint32_t max_len)
{
    uint32_t cap = (uint32_t)sizeof(g_block_cache);
    if (max_len < cap) cap = max_len;
    uint8_t *scratch = (uint8_t *)g_block_cache;
    uint32_t len = snes_save_state(scratch, cap);
    if (buf_out) *buf_out = (len > 0u) ? scratch : NULL;
    return len;
}

void snes_save_state_scratch_done(void)
{
    /* Repopulate .snesx LRU cache cleanly on subsequent reads */
    snes_mem_rebuild_base_map();
    snes_cheat_rebuild_rom_maps();
}
