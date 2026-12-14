/*
 * gen_machine.c — Sega Genesis / Mega Drive Master Timing Loop, Z80 Sync,
 *                 Q12 EMA/DC-Block Mixer & Public gen.h API
 */

#include "gen_internal.h"

/* Sub-scanline M68K cycle tracking (0-wait DTCM) */
static GEN_DTCM uint32_t s_slice_base_cyc = 0u;
static GEN_DTCM int32_t  s_slice_req_cyc  = 0;

uint32_t gen_m68k_cycles_now(void)
{
    if (s_slice_req_cyc > 0) {
        int32_t done = s_slice_req_cyc - C68K_GEN.ICount;
        if (done < 0) done = 0;
        return s_slice_base_cyc + (uint32_t)done;
    }
    return g_gen.frame_m68k_cyc;
}

static inline void m68k_run_cycles(int32_t cyc)
{
    if (cyc <= 0) return;
    s_slice_base_cyc = g_gen.frame_m68k_cyc;
    s_slice_req_cyc  = cyc;
    int32_t ran = C68k_GEN_Exec(&C68K_GEN, cyc);
    s_slice_req_cyc  = 0;
    if (ran < 0) ran = 0;
    g_gen.frame_m68k_cyc += (uint32_t)ran;
}

/* Exact 7/15 Z80 synchronization with PicoDrive's EI ExtraCycles loop fix */
void gen_z80_sync(void)
{
    uint32_t target = (uint32_t)(((uint64_t)gen_m68k_cycles_now() * 7u) / 15u);
    if (target <= g_gen.z80_cyc_done) return;

    int32_t delta = (int32_t)(target - g_gen.z80_cyc_done);
    if (g_gen.z80_busreq || g_gen.z80_reset) {
        g_gen.z80_cyc_done = target;
        return;
    }

    int32_t remain = delta;
    while (remain > 0) {
        int32_t ran = Cz80_GEN_Exec(&CZ80_GEN, remain);
        if (ran <= 0) break;
        remain -= ran;
    }
    g_gen.z80_cyc_done = target;
}

/* ================= Pure Integer Q12 EMA Low-Pass + DC-Block + Soft-Knee Mixer ================= */
GEN_ITCM void gen_audio_mix_frame(int16_t *out, uint32_t count)
{
    if (!out || count == 0u) return;
    if (g_gen.muted) {
        memset(out, 0, count * sizeof(int16_t));
        return;
    }

    int32_t lp = g_ym.mix_lp_prev;
    int32_t dc = g_ym.mix_dc_prev;
    const int32_t vol = (int32_t)g_gen.volume_scale;

    for (uint32_t i = 0; i < count; i++) {
        /* Mix YM2612 + PSG (PSG weighted slightly softer for authentic Model 1 balance) */
        int32_t raw = (int32_t)g_gen_aud_ym[i] + (((int32_t)g_gen_aud_psg[i] * 3) >> 2);

        /* Authentic Genesis Model 1 gentle low-pass (~14 kHz @ 53.27 kHz -> alpha ~0.62) */
        lp += ((raw - lp) * 2560) >> 12;

        /* Gentle high-pass DC blocker (cutoff ~5 Hz -> alpha ~1/1024) */
        dc += (lp - dc) >> 10;
        int32_t s = lp - dc;

        /* Apply master volume (0..255) */
        s = (s * vol) >> 8;

        /* Soft-knee limiter above +/-28000 (eliminates hard wrap/clipping!) */
        if (s > 28000) {
            s = 28000 + ((s - 28000) >> 2);
            if (s > 32767) { s = 32767; g_gen.stats.dsp_clips++; }
        } else if (s < -28000) {
            s = -28000 + ((s + 28000) >> 2);
            if (s < -32768) { s = -32768; g_gen.stats.dsp_clips++; }
        }
        out[i] = (int16_t)s;
    }

    g_ym.mix_lp_prev = lp;
    g_ym.mix_dc_prev = dc;
}

/* ================= Public Lifecycle & Frame Execution ================= */
bool gen_init(const uint8_t *rom_data, uint32_t rom_size)
{
    if (!gen_mem_init(rom_data, rom_size)) return false;

    gen_ym_init_tables();

    /* Wire C68K_GEN */
    C68k_GEN_Init(&C68K_GEN);
    C68k_GEN_Set_Fast_GEN_Bus(&C68K_GEN, g_gen_wram, gen_m68k_fetch_miss);
    C68k_GEN_Set_ReadB(&C68K_GEN, gen_m68k_read8);
    C68k_GEN_Set_ReadW(&C68K_GEN, gen_m68k_read16);
    C68k_GEN_Set_WriteB(&C68K_GEN, gen_m68k_write8);
    C68k_GEN_Set_WriteW(&C68K_GEN, gen_m68k_write16);
    C68k_GEN_Set_IRQ_Callback(&C68K_GEN, gen_vdp_irq_ack);

    /* Wire CZ80_GEN */
    Cz80_GEN_Init(&CZ80_GEN);
    Cz80_GEN_Set_Fetch(&CZ80_GEN, 0x0000u, 0x1FFFu, (uintptr_t)g_gen_zram);
    Cz80_GEN_Set_Fetch(&CZ80_GEN, 0x2000u, 0x3FFFu, (uintptr_t)g_gen_zram);
    Cz80_GEN_Set_ReadB(&CZ80_GEN, gen_z80_read8);
    Cz80_GEN_Set_WriteB(&CZ80_GEN, gen_z80_write8);

    gen_cheat_clear();
    gen_reset(true);
    return true;
}

void gen_reset(bool hard)
{
    if (hard) {
        gen_mem_reset();
    } else {
        g_gen.z80_busreq = 0u;
        g_gen.z80_reset  = 1u;
        g_gen.z80_bank   = 0u;
    }

    gen_vdp_reset();
    gen_ym_reset();
    gen_psg_reset();

    /* Ensure page 0 is loaded for initial SP/PC vector reads */
    (void)gen_rom_get_page(0u);
    C68k_GEN_Reset(&C68K_GEN);
    Cz80_GEN_Reset(&CZ80_GEN);

    g_gen.frame_m68k_cyc = 0u;
    g_gen.z80_cyc_done   = 0u;
    g_gen.z80_bus_steal  = 0u;
    g_gen.refresh_frac   = 0u;
    s_slice_req_cyc      = 0;
    g_gen.stats.frame_count = 0u;
    g_gen.stats.dsp_clips   = 0u;
}

void gen_run_frame(uint16_t *fb, uint32_t fb_stride,
                   int16_t *audio_out, uint32_t audio_samples)
{
    const int total_lines = g_gen.is_pal ? GEN_LINES_PAL : GEN_LINES_NTSC;
    const int act_lines   = (g_gen.is_pal && (g_vdp.reg[1] & 0x08u)) ? 240 : 224;

    g_gen.fb            = fb;
    g_gen.fb_stride     = fb_stride;
    g_gen.frame_m68k_cyc = 0u;
    g_gen.z80_cyc_done  = 0u;
    g_gen.aud_ym_pos    = 0u;
    g_gen.aud_psg_pos   = 0u;
    g_gen.aud_frame_len = (audio_samples > 1088u) ? 1088u : audio_samples;

    uint32_t frame_m68k_total = (uint32_t)total_lines * GEN_M68K_CYCLES_LINE;
    g_gen.aud_cyc_per_smp = (g_gen.aud_frame_len > 0u)
        ? (uint32_t)(((uint64_t)frame_m68k_total << 16) / g_gen.aud_frame_len)
        : (144u << 16);

    /* Keep VDP bg-DMA timer relative to current frame */
    if (g_vdp.dma_end_cyc > (int32_t)frame_m68k_total) {
        g_vdp.dma_end_cyc -= (int32_t)frame_m68k_total;
    } else {
        g_vdp.dma_end_cyc = 0;
    }
    g_ym.busy_until = 0;

    gen_vdp_frame_start();

    for (int y = 0; y < total_lines; y++) {
        /* Exact 488.5 M68K cycles/line minus Z80->68K bus stealing */
        int32_t line_cyc = GEN_M68K_CYCLES_LINE + (y & 1);
        if (g_gen.z80_bus_steal > 0u) {
            uint32_t steal = (g_gen.z80_bus_steal > 64u) ? 64u : g_gen.z80_bus_steal;
            g_gen.z80_bus_steal -= steal;
            line_cyc -= (int32_t)steal;
        }

        if (y == act_lines) {
            /* VBlank entry: authentic 112-cycle lag before V-Int + Z80 V-Int pulse */
            m68k_run_cycles(GEN_VINT_LAG_CYCLES);
            gen_vdp_line_events(y);
            gen_cheat_apply_wram();

            /* Pulse Z80 V-Int for 1 scanline (even if BUSREQ is held, clears on next line) */
            gen_z80_sync();
            Cz80_GEN_Set_IRQ(&CZ80_GEN, 0, ASSERT_LINE);

            m68k_run_cycles(line_cyc - GEN_VINT_LAG_CYCLES);
            gen_z80_sync();
            Cz80_GEN_Set_IRQ(&CZ80_GEN, 0, CLEAR_LINE);
        } else {
            m68k_run_cycles(line_cyc);
            gen_vdp_line_events(y);
            if ((y & 1) == 1) {
                gen_z80_sync();
            }
        }

        /* Tick decoupled YM2612 Timers A & B (always runs even when muted!) */
        gen_ym_sync_timers(line_cyc);
    }

    gen_z80_sync();

    /* Finish native YM2612 + PSG audio & run Q12 LP/DC mixer */
    if (audio_out && g_gen.aud_frame_len > 0u) {
        gen_ym_finish_frame(g_gen_aud_ym, g_gen.aud_frame_len);
        gen_psg_finish_frame(g_gen_aud_psg, g_gen.aud_frame_len);
        gen_audio_mix_frame(audio_out, g_gen.aud_frame_len);
    }

    g_gen.stats.frame_count++;
}

void gen_repaint(uint16_t *fb, uint32_t fb_stride)
{
    if (!fb) return;
    g_gen.fb        = fb;
    g_gen.fb_stride = fb_stride;
    int act_lines   = (g_gen.is_pal && (g_vdp.reg[1] & 0x08u)) ? 240 : 224;

    if (g_vdp.dirty & VDP_DIRTY_PAL) gen_vdp_rebuild_palette();
    for (int y = 0; y < act_lines; y++) {
        gen_vdp_render_line(y);
    }
    if (act_lines == 224) {
        uint16_t bg = g_vdp.high_pal[g_vdp.reg[7] & 0x3Fu];
        uint32_t bg32 = (uint32_t)bg | ((uint32_t)bg << 16);
        for (int y = 0; y < 8; y++) {
            uint32_t *top = (uint32_t *)(fb + (uint32_t)y * fb_stride);
            uint32_t *bot = (uint32_t *)(fb + (uint32_t)(y + 232) * fb_stride);
            for (int x = 0; x < 160; x++) { top[x] = bg32; bot[x] = bg32; }
        }
    }
}

/* ================= Public Config & Introspection API ================= */
void gen_set_joypad(uint16_t p1_mask, uint16_t p2_mask)
{
    g_gen.pad_state[0] = p1_mask;
    g_gen.pad_state[1] = p2_mask;
}

void gen_set_pad_type(uint8_t pad_type)
{
    g_gen.pad_type = (pad_type == GEN_PAD_3BTN) ? GEN_PAD_3BTN : GEN_PAD_6BTN;
}

void gen_set_region(uint8_t region)
{
    g_gen.region_override = region;
    switch (region) {
    case GEN_REGION_NTSC_US: g_gen.is_pal = 0u; g_gen.is_jp = 0u; break;
    case GEN_REGION_NTSC_JP: g_gen.is_pal = 0u; g_gen.is_jp = 1u; break;
    case GEN_REGION_PAL:     g_gen.is_pal = 1u; g_gen.is_jp = 0u; break;
    default:
        g_gen.is_pal = (g_gen.cart_flags & MDX_FLAG_PAL) ? 1u : 0u;
        g_gen.is_jp  = (g_gen.cart_flags & MDX_FLAG_JP) ? 1u : 0u;
        break;
    }
}

void gen_set_scale_mode(uint8_t mode)
{
    g_gen.scale_mode = (mode == GEN_SCALE_1_1) ? GEN_SCALE_1_1 : GEN_SCALE_FULL;
}

void gen_set_mute(bool muted)
{
    g_gen.muted = muted ? 1u : 0u;
}

void gen_set_volume_scale(uint16_t scale_0_255)
{
    g_gen.volume_scale = (scale_0_255 > 255u) ? 255u : scale_0_255;
}

void gen_get_rom_info(gen_rom_info_t *out)
{
    if (!out) return;
    memcpy(out->title, g_gen.title, sizeof(out->title));
    out->rom_size   = g_gen.rom_size;
    out->sram_size  = g_gen.sram_size;
    out->crc32      = g_gen.crc32;
    out->is_pal     = g_gen.is_pal;
    out->is_jp      = g_gen.is_jp;
    out->is_mdx     = g_gen.is_mdx;
    out->has_eeprom = g_gen.eeprom.type != 0u ? 1u : 0u;
    out->has_ssf2   = (g_gen.cart_flags & MDX_FLAG_SSF2) ? 1u : 0u;
    out->has_jcart  = (g_gen.cart_flags & MDX_FLAG_JCART) ? 1u : 0u;
}

void gen_get_stats(gen_stats_t *out)
{
    if (out) *out = g_gen.stats;
}

uint32_t gen_get_audio_rate(void)
{
    return g_gen.is_pal ? GEN_AUDIO_FREQ_PAL : GEN_AUDIO_FREQ_NTSC;
}

bool gen_is_pal(void)
{
    return g_gen.is_pal != 0u;
}

uint8_t *gen_sram_data(void)       { return g_gen_sram; }
uint32_t gen_sram_size(void)       { return g_gen.sram_size; }
bool     gen_sram_is_dirty(void)   { return g_gen.sram_dirty != 0u; }
void     gen_sram_clear_dirty(void){ g_gen.sram_dirty = 0u; }
