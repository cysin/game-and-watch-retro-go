/*
 * test_gen.c — Comprehensive Automated Verification Suite for Sega Genesis gen_core
 *
 * Tests:
 *   1. Read-only XIP mmap (mprotect PROT_READ) boot & 68K hardware quirks:
 *      WRAM mirror ($E00010 -> $FF0010), broken MD TAS non-writeback, STOP + V-Int/H-Int, SRAM.
 *   2. Z80 BUSREQ/RESET + Z80 execution heartbeat + YM2612 FM + Timer A + PSG White Noise.
 *   3. VDP H40 (320x224) Window + Plane A/B + Shadow/Highlight + Sprites + DMA + H32 scaling.
 *   4. 6-Button Controller (MXYZ + Mode) 4-phase TH protocol.
 *   5. XIP-Safe Cheats on PROT_READ ROM: Game Genie (XXXX-XXXX), PAR 16-bit & 8-bit, WRAM, toggle.
 *   6. .mdx LZ4-HC vs raw .md 100% byte-exact framebuffer + audio equivalence.
 *   7. Streaming LZSS2K+RLE SaveState bit-exact V+A parity & < 96 KB size budget.
 *   8. Zero-Decode Mute 120-frame soak + host FPS throughput benchmark.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <unistd.h>

#include "gen.h"
#include "gen_internal.h"

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        return 1; \
    } \
} while (0)

static uint32_t crc32_buf(const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= b[i];
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
        }
    }
    return ~crc;
}

/* Load a file into a page-aligned PROT_READ mmap buffer (simulates read-only OSPI XIP!) */
static uint8_t *load_readonly_xip(const char *path, uint32_t *size_out, size_t *map_len_out)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }

    long pg = sysconf(_SC_PAGESIZE);
    size_t map_len = ((size_t)sz + (size_t)pg - 1u) & ~((size_t)pg - 1u);
    void *mem = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) { fclose(f); return NULL; }
    if (fread(mem, 1, (size_t)sz, f) != (size_t)sz) {
        munmap(mem, map_len);
        fclose(f);
        return NULL;
    }
    fclose(f);

    if (mprotect(mem, map_len, PROT_READ) != 0) {
        perror("mprotect PROT_READ");
        munmap(mem, map_len);
        return NULL;
    }
    *size_out = (uint32_t)sz;
    *map_len_out = map_len;
    return (uint8_t *)mem;
}

static uint16_t s_fb[320 * 240];
static int16_t  s_aud[1088];

static uint16_t wram_rd16(uint32_t addr)
{
    return *(const uint16_t *)(g_gen_wram + (addr & 0xFFFEu));
}

static uint8_t wram_rd8(uint32_t addr)
{
    return g_gen_wram[(addr & 0xFFFFu) ^ 1u];
}

/* Encode a 24-bit addr + 16-bit data pair into an MD Game Genie XXXX-XXXX string */
static void encode_md_gg(uint32_t addr, uint16_t data, char out[10])
{
    static const char alpha[33] = "ABCDEFGHJKLMNPRSTVWXYZ0123456789";
    uint8_t n[8];
    n[0] = (uint8_t)((data >> 3) & 0x1Fu);
    n[1] = (uint8_t)(((data & 0x07u) << 2) | ((addr >> 14) & 0x03u));
    n[2] = (uint8_t)((addr >> 9) & 0x1Fu);
    n[3] = (uint8_t)(((addr >> 20) & 0x0Fu) | (((addr >> 8) & 0x01u) << 4));
    n[4] = (uint8_t)((((addr >> 16) & 0x0Fu) << 1) | ((data >> 12) & 0x01u));
    n[5] = (uint8_t)((((data >> 8) & 0x0Fu) << 1) | ((data >> 15) & 0x01u));
    n[6] = (uint8_t)((((data >> 13) & 0x03u) << 3) | ((addr >> 5) & 0x07u));
    n[7] = (uint8_t)(addr & 0x1Fu);
    out[0] = alpha[n[0]]; out[1] = alpha[n[1]]; out[2] = alpha[n[2]]; out[3] = alpha[n[3]];
    out[4] = '-';
    out[5] = alpha[n[4]]; out[6] = alpha[n[5]]; out[7] = alpha[n[6]]; out[8] = alpha[n[7]];
    out[9] = '\0';
}

int main(int argc, char **argv)
{
    const char *md_path  = (argc > 1) ? argv[1] : "build/synth_gen.md";
    const char *mdx_path = (argc > 2) ? argv[2] : "build/synth_gen.mdx";

    uint32_t md_size = 0, mdx_size = 0;
    size_t   md_map  = 0, mdx_map  = 0;
    uint8_t *md_rom  = load_readonly_xip(md_path, &md_size, &md_map);
    uint8_t *mdx_rom = load_readonly_xip(mdx_path, &mdx_size, &mdx_map);
    CHECK(md_rom != NULL && mdx_rom != NULL, "Failed to mmap PROT_READ test ROMs");

    printf("=== [1] Raw .md PROT_READ Boot & Hardware Accuracy ===\n");
    CHECK(gen_init(md_rom, md_size), "gen_init(raw .md) failed");

    gen_rom_info_t info;
    gen_get_rom_info(&info);
    printf("Title='%s', rom=%u B, sram=%u B, crc=0x%08X, pal=%u, mdx=%u\n",
           info.title, info.rom_size, info.sram_size, info.crc32, info.is_pal, info.is_mdx);
    CHECK(info.sram_size == 8192u, "Expected 8 KB logical odd-byte SRAM");
    CHECK(gen_get_audio_rate() == GEN_AUDIO_FREQ_NTSC, "Expected NTSC 53267 Hz");

    /* Press 6-button X + Y + Z + Mode to verify 4-phase TH protocol */
    gen_set_pad_type(GEN_PAD_6BTN);
    gen_set_joypad(GEN_BTN_X | GEN_BTN_Z | GEN_BTN_MODE, 0u);

    const uint32_t aud_per_f = 888u; /* 53267 / 60 */
    uint32_t raw_fb_crc = 0u, raw_aud_crc = 0u;
    int64_t  aud_energy = 0;

    for (int f = 0; f < 30; f++) {
        gen_run_frame(s_fb, 320u, s_aud, aud_per_f);
        for (uint32_t i = 0; i < aud_per_f; i++) {
            int32_t s = s_aud[i];
            aud_energy += (s < 0) ? -s : s;
        }
    }
    raw_fb_crc  = crc32_buf(s_fb, sizeof(s_fb));
    raw_aud_crc = crc32_buf(s_aud, aud_per_f * sizeof(int16_t));

    /* Check 68K hardware quirks & interrupts */
    uint16_t mirror_val = wram_rd16(0xFF0010u);
    uint8_t  tas_val    = wram_rd8(0xFF0012u);
    uint16_t vint_cnt   = wram_rd16(0xFF0004u);
    uint16_t hint_cnt   = wram_rd16(0xFF0008u);
    uint16_t rom_word   = wram_rd16(0xFF0020u);
    uint8_t  z80_hb     = g_gen_zram[0x1800u];
    uint8_t  pad_p3_hi  = wram_rd8(0xFF0030u); /* ?1CB MXYZ (active low) */
    uint8_t  pad_p2_lo  = wram_rd8(0xFF0031u); /* ?0SA 0000 */
    uint8_t  pad_p3_lo  = wram_rd8(0xFF0032u); /* ?0SA 1111 */

    printf("WRAM mirror=0x%04X, TAS=0x%02X, VInt=%u, HInt=%u, ROMword=0x%04X, Z80_hb=%u\n",
           mirror_val, tas_val, vint_cnt, hint_cnt, rom_word, z80_hb);
    printf("6-btn pad: p2_lo=0x%02X, p3_hi=0x%02X, p3_lo=0x%02X | audio_energy=%lld\n",
           pad_p2_lo, pad_p3_hi, pad_p3_lo, (long long)aud_energy);

    CHECK(mirror_val == 0xCAFEu, "68K WRAM mirror $E00010 -> $FF0010 failed");
    CHECK(tas_val == 0x55u, "MD broken TAS non-writeback quirk failed (should remain 0x55)");
    CHECK(vint_cnt >= 28u && vint_cnt <= 31u, "V-Int counter mismatch");
    CHECK(hint_cnt >= 150u, "H-Int counter did not fire as expected");
    CHECK(rom_word == 0x1234u, "ROM constant word read failed");
    CHECK(z80_hb > 0u, "Z80 sound driver did not execute in ZRAM");
    CHECK(g_gen_sram[0] == 0xA5u && g_gen_sram[1] == 0x5Au && gen_sram_is_dirty(),
          "Odd-byte SRAM write/dirty tracking failed");
    CHECK((g_ym.status & 0x01u) != 0u, "YM2612 Timer A overflow flag not set");
    CHECK(aud_energy > 500000, "YM2612 + PSG White Noise audio energy too low");
    CHECK((pad_p2_lo & 0x0Fu) == 0x00u, "6-button phase 2 signature (0000) failed");
    CHECK((pad_p3_lo & 0x0Fu) == 0x0Fu, "6-button phase 3 signature (1111) failed");
    /* Pressed: Mode(bit3=0), X(bit2=0), Y(bit1=1), Z(bit0=0) -> low nibble = 0b0010 = 0x2 */
    CHECK((pad_p3_hi & 0x0Fu) == 0x02u, "6-button MXYZ decode mismatch");

    /* Check framebuffer has rich non-uniform colors (H40, Window, Planes, Sprites, S/H) */
    uint32_t unique_samples = 0u;
    for (int i = 1; i < 320 * 240; i++) {
        if (s_fb[i] != s_fb[i - 1]) unique_samples++;
    }
    printf("VDP H40 framebuffer transitions=%u, fb_crc=0x%08X, aud_crc=0x%08X\n",
           unique_samples, raw_fb_crc, raw_aud_crc);
    CHECK(unique_samples > 2000u, "VDP framebuffer appears blank or uniform");

    /* Test H32 scaling modes & repaint */
    g_vdp.reg[12] &= (uint8_t)~1u; /* Switch to H32 */
    gen_set_scale_mode(GEN_SCALE_1_1);
    gen_repaint(s_fb, 320u);
    uint32_t h32_11_crc = crc32_buf(s_fb, sizeof(s_fb));
    gen_set_scale_mode(GEN_SCALE_FULL);
    gen_repaint(s_fb, 320u);
    uint32_t h32_full_crc = crc32_buf(s_fb, sizeof(s_fb));
    CHECK(h32_11_crc != h32_full_crc, "H32 1:1 and FULL scaling produced identical output");
    g_vdp.reg[12] |= 1u; /* Restore H40 */

    /* === [2] XIP-Safe Cheats on PROT_READ ROM === */
    printf("=== [2] XIP-Safe Cheats (Game Genie, PAR 16/8-bit, WRAM) ===\n");
    CHECK(gen_cheat_set(0, "SCRA-MBLE", true), "Known GG SCRA-MBLE failed to parse");
    CHECK(g_gen.cheats[0].addr == 0x059C44u && g_gen.cheats[0].val == 0xB078u,
          "Known GG SCRA-MBLE decoded wrong addr/val");

    char gg_code[10];
    encode_md_gg(0x000F00u, 0x7777u, gg_code);
    printf("Encoded GG for 000F00:7777 -> %s\n", gg_code);
    gen_cheat_clear();
    CHECK(gen_cheat_set(0, gg_code, true), "Generated GG code failed to parse");
    CHECK(gen_cheat_set(1, "FF0040:ABCD", true), "WRAM PAR 16-bit failed to parse");
    gen_cheat_commit();
    gen_run_frame(s_fb, 320u, s_aud, aud_per_f);
    CHECK(wram_rd16(0xFF0020u) == 0x7777u, "Game Genie ROM patch did not take effect on PROT_READ ROM");
    CHECK(wram_rd16(0xFF0040u) == 0xABCDu, "WRAM PAR cheat did not apply");

    /* PAR 16-bit & 8-bit ROM cheat */
    CHECK(gen_cheat_set(0, "000F00:BEEF", true), "PAR 16-bit failed");
    gen_cheat_commit();
    gen_run_frame(s_fb, 320u, s_aud, aud_per_f);
    CHECK(wram_rd16(0xFF0020u) == 0xBEEFu, "PAR 16-bit ROM patch failed");

    CHECK(gen_cheat_set(0, "000F01:99", true), "PAR 8-bit failed");
    gen_cheat_commit();
    gen_run_frame(s_fb, 320u, s_aud, aud_per_f);
    CHECK(wram_rd16(0xFF0020u) == 0x1299u, "PAR 8-bit ROM patch failed");

    /* Disable all cheats -> original 0x1234 must return cleanly */
    gen_cheat_clear();
    gen_cheat_commit();
    gen_run_frame(s_fb, 320u, s_aud, aud_per_f);
    CHECK(wram_rd16(0xFF0020u) == 0x1234u, "Cheat disable did not restore original ROM word");
    printf("XIP PROT_READ cheats: PASS (0 SIGSEGV!)\n");

    /* === [3] .mdx LZ4-HC vs Raw .md Byte-Exact Equivalence === */
    printf("=== [3] .mdx LZ4-HC vs Raw .md Equivalence ===\n");
    CHECK(gen_init(mdx_rom, mdx_size), "gen_init(.mdx) failed");
    gen_get_rom_info(&info);
    CHECK(info.is_mdx == 1u, "Expected is_mdx == 1");
    gen_set_pad_type(GEN_PAD_6BTN);
    gen_set_joypad(GEN_BTN_X | GEN_BTN_Z | GEN_BTN_MODE, 0u);
    for (int f = 0; f < 30; f++) {
        gen_run_frame(s_fb, 320u, s_aud, aud_per_f);
    }
    uint32_t mdx_fb_crc  = crc32_buf(s_fb, sizeof(s_fb));
    uint32_t mdx_aud_crc = crc32_buf(s_aud, aud_per_f * sizeof(int16_t));
    printf("mdx_fb_crc=0x%08X (raw=0x%08X), mdx_aud_crc=0x%08X (raw=0x%08X)\n",
           mdx_fb_crc, raw_fb_crc, mdx_aud_crc, raw_aud_crc);
    CHECK(mdx_fb_crc == raw_fb_crc, ".mdx framebuffer CRC differs from raw .md!");
    CHECK(mdx_aud_crc == raw_aud_crc, ".mdx audio CRC differs from raw .md!");

    /* === [4] Streaming Zero-Heap LZSS2K+RLE SaveState Bit-Exact Parity === */
    printf("=== [4] SaveState Bit-Exact V+A Parity (< 96 KB) ===\n");
    const uint8_t *ss_ptr = NULL;
    uint32_t ss_len = gen_save_state_scratch(&ss_ptr, 96u * 1024u);
    CHECK(ss_len > 0u && ss_len < 96u * 1024u && ss_ptr != NULL, "SaveState failed or exceeded 96 KB");
    uint8_t *ss_copy = (uint8_t *)malloc(ss_len);
    CHECK(ss_copy != NULL, "malloc failed");
    memcpy(ss_copy, ss_ptr, ss_len);
    gen_save_state_scratch_done();
    printf("Compressed SaveState size: %u B (%.1f KB / 96 KB slot)\n",
           ss_len, (double)ss_len / 1024.0);
    CHECK(gen_validate_state(ss_copy, ss_len), "gen_validate_state failed");

    /* Run 30 reference frames after save */
    for (int f = 0; f < 30; f++) gen_run_frame(s_fb, 320u, s_aud, aud_per_f);
    uint32_t ref_fb_crc  = crc32_buf(s_fb, sizeof(s_fb));
    uint32_t ref_aud_crc = crc32_buf(s_aud, aud_per_f * sizeof(int16_t));

    /* Scramble RAM/VRAM/ZRAM/YM to prove LoadState restores everything */
    memset(g_gen_wram, 0xAA, sizeof(g_gen_wram));
    memset(g_gen_vram, 0x55, sizeof(g_gen_vram));
    memset(g_gen_zram, 0x33, sizeof(g_gen_zram));
    CHECK(gen_load_state(ss_copy, ss_len), "gen_load_state failed");

    for (int f = 0; f < 30; f++) gen_run_frame(s_fb, 320u, s_aud, aud_per_f);
    uint32_t load_fb_crc  = crc32_buf(s_fb, sizeof(s_fb));
    uint32_t load_aud_crc = crc32_buf(s_aud, aud_per_f * sizeof(int16_t));
    printf("SaveState parity: fb=0x%08X vs 0x%08X, aud=0x%08X vs 0x%08X\n",
           load_fb_crc, ref_fb_crc, load_aud_crc, ref_aud_crc);
    CHECK(load_fb_crc == ref_fb_crc, "SaveState framebuffer parity mismatch!");
    CHECK(load_aud_crc == ref_aud_crc, "SaveState audio parity mismatch!");
    free(ss_copy);

    /* === [5] Zero-Decode Mute Soak & Host Throughput Benchmark === */
    printf("=== [5] Zero-Decode Mute Soak (120 f) & Throughput Benchmark ===\n");
    uint16_t vint_before = wram_rd16(0xFF0004u);
    gen_set_mute(true);
    for (int f = 0; f < 120; f++) {
        gen_run_frame(s_fb, 320u, s_aud, aud_per_f);
        for (uint32_t i = 0; i < aud_per_f; i++) {
            CHECK(s_aud[i] == 0, "Muted audio output was non-zero!");
        }
    }
    uint16_t vint_after = wram_rd16(0xFF0004u);
    CHECK((uint16_t)(vint_after - vint_before) >= 118u, "CPU stalled during muted soak");

    gen_set_mute(false);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    const int bench_frames = 300;
    for (int f = 0; f < bench_frames; f++) {
        gen_run_frame(s_fb, 320u, s_aud, aud_per_f);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (double)(t1.tv_sec - t0.tv_sec) + 1e-9 * (double)(t1.tv_nsec - t0.tv_nsec);
    gen_stats_t st;
    gen_get_stats(&st);
    printf("Host Throughput (300 frames, VDP+68K+Z80+YM2612+PSG @ 53.3 kHz): %.1f FPS (%.2f ms/f)\n",
           (double)bench_frames / secs, (secs * 1000.0) / (double)bench_frames);
    printf("Cache stats: hits=%u, misses=%u, dsp_clips=%u\n",
           st.cache_hits, st.cache_misses, st.dsp_clips);

    /* === [6] Advanced Hardware Unit Checks (DMA Fill/Copy, YM Pan/SSG/CSM, VDP Modes) === */
    printf("=== [6] Advanced VDP/YM2612/SSF2 Hardware Unit Checks ===\n");

    /* 6a. VDP DMA Fill & DMA Copy */
    gen_vdp_ctrl_write(0x8F01u); /* Auto-inc = 1 */
    gen_vdp_ctrl_write(0x9310u); /* Len = 16 */
    gen_vdp_ctrl_write(0x9400u);
    gen_vdp_ctrl_write(0x9780u); /* Mode = DMA Fill */
    gen_vdp_ctrl_write(0x4000u); /* Dest VRAM $4000 */
    gen_vdp_ctrl_write(0x0081u); /* Trigger DMA Fill */
    gen_vdp_data_write(0xAB12u); /* Initial word 0xAB12, fill byte 0xAB */
    CHECK(g_gen_vram[0x4002u ^ 1u] == 0xABu && g_gen_vram[0x400Fu ^ 1u] == 0xABu,
          "VDP DMA Fill failed");

    gen_vdp_ctrl_write(0x9310u); /* Len = 16 */
    gen_vdp_ctrl_write(0x9400u);
    gen_vdp_ctrl_write(0x9500u); /* Src = $4000 */
    gen_vdp_ctrl_write(0x9640u);
    gen_vdp_ctrl_write(0x97C0u); /* Mode = DMA Copy */
    gen_vdp_ctrl_write(0x4100u); /* Dest VRAM $4100 */
    gen_vdp_ctrl_write(0x00C1u); /* Trigger DMA Copy */
    CHECK(g_gen_vram[0x4102u ^ 1u] == 0xABu && g_gen_vram[0x410Fu ^ 1u] == 0xABu,
          "VDP DMA Copy failed");

    /* 6a2. YM7101 DMA Fill exact adjacent-byte polarity (Contra Hard Corps HScroll trick!) */
    gen_vdp_ctrl_write(0x8F02u); /* Auto-inc = 2 */
    gen_vdp_ctrl_write(0x9304u); /* Len = 4 */
    gen_vdp_ctrl_write(0x9400u);
    gen_vdp_ctrl_write(0x9780u); /* DMA Fill */
    gen_vdp_ctrl_write(0x4200u); /* Even dest $4200 -> fills adjacent odd big-endian (low) bytes with 0x34 */
    gen_vdp_ctrl_write(0x0081u);
    gen_vdp_data_write(0x3412u); /* Initial word=$3412 at $4200; fill=0x34 to low byte of $4202..$4208 */
    gen_vdp_ctrl_write(0x9304u);
    gen_vdp_ctrl_write(0x9400u);
    gen_vdp_ctrl_write(0x9780u);
    gen_vdp_ctrl_write(0x4201u); /* Odd dest $4201 -> fills adjacent even big-endian (high) bytes with 0x12 */
    gen_vdp_ctrl_write(0x0081u);
    gen_vdp_data_write(0x1234u); /* Fill=0x12 to high byte of $4202..$4208 -> exact word 0x1234! */
    CHECK(((const uint16_t *)g_gen_vram)[0x4202u >> 1] == 0x1234u &&
          ((const uint16_t *)g_gen_vram)[0x4204u >> 1] == 0x1234u,
          "VDP DMA Fill byte-order polarity swapped (Contra Hard Corps regression!)");

    /* 6b. YM2612 Panning Mute (pan=0x00 MUST silence channel!) + SSG-EG + CSM */
    gen_ym_reset();
    gen_psg_reset();
    gen_ym_write(0, 0xB4u); gen_ym_write(1, 0x00u); /* CH0 pan OFF */
    gen_ym_write(0, 0xB0u); gen_ym_write(1, 0x07u);
    gen_ym_write(0, 0x30u); gen_ym_write(1, 0x01u);
    gen_ym_write(0, 0x40u); gen_ym_write(1, 0x00u);
    gen_ym_write(0, 0x50u); gen_ym_write(1, 0x1Fu);
    gen_ym_write(0, 0xA4u); gen_ym_write(1, 0x22u);
    gen_ym_write(0, 0xA0u); gen_ym_write(1, 0x84u);
    gen_ym_write(0, 0x28u); gen_ym_write(1, 0xF0u); /* Key ON CH0 */
    g_gen.aud_ym_pos = 0u;
    g_gen.aud_frame_len = 256u;
    gen_ym_finish_frame(s_aud, 256u);
    int64_t pan_off_sum = 0;
    for (int i = 0; i < 256; i++) pan_off_sum += (s_aud[i] < 0) ? -s_aud[i] : s_aud[i];
    CHECK(pan_off_sum == 0, "YM2612 muted-panning channel leaked audio!");

    /* Enable CH0 pan L+R + SSG-EG repeat (0x08) -> must produce sound */
    gen_ym_write(0, 0x90u); gen_ym_write(1, 0x08u); /* SSG-EG enable */
    gen_ym_write(0, 0xB4u); gen_ym_write(1, 0xC0u); /* Pan L+R */
    g_gen.aud_ym_pos = 0u;
    gen_ym_finish_frame(s_aud, 256u);
    int64_t pan_on_sum = 0;
    for (int i = 0; i < 256; i++) pan_on_sum += (s_aud[i] < 0) ? -s_aud[i] : s_aud[i];
    CHECK(pan_on_sum > 10000, "YM2612 SSG-EG panned channel produced silence");

    /* CSM mode Timer A trigger on CH3 (ch[2]) */
    gen_ym_write(0, 0x24u); gen_ym_write(1, 0xFFu);
    gen_ym_write(0, 0x25u); gen_ym_write(1, 0x03u);
    gen_ym_write(0, 0x27u); gen_ym_write(1, 0x95u); /* CSM (0x80) + TA run/enable/clear */
    gen_ym_sync_timers(400);
    CHECK((g_ym.slot_mask & (0xFu << 8)) != 0u, "YM2612 CSM Timer A failed to key-on CH3");

    /* 6c. VDP Right Window + 2-Cell V-Scroll + Interlace Mode 2 smoke test */
    g_vdp.reg[11] |= 0x04u; /* 2-cell V-scroll */
    g_vdp.reg[12] |= 0x06u; /* Interlace Mode 2 */
    g_vdp.reg[17]  = 0x90u; /* Right-side Window from col 32 */
    g_vdp.reg[18]  = 0x00u;
    gen_repaint(s_fb, 320u);
    CHECK(crc32_buf(s_fb, sizeof(s_fb)) != 0u, "VDP Interlace2+RightWin+2CellVScroll failed");

    /* 6d. SSF2 Bank Register ($A130F3..$A130FF) */
    gen_m68k_write8(0x00A130F3u, 0x03u);
    CHECK((g_gen.cart_flags & MDX_FLAG_SSF2) && g_gen.ssf2_banks[1] == 3u,
          "SSF2 bank register write failed");
    printf("Advanced VDP/YM2612/SSF2 checks: PASS!\n");

    munmap(md_rom, md_map);
    munmap(mdx_rom, mdx_map);
    printf("ALL GENESIS CORE TESTS PASSED!\n");
    return 0;
}
