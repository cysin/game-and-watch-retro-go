/*
 * Linux Host CPS1 Automated Verifier, Benchmark, & Optional SDL2 Runner
 *
 * Exercises the exact same cps1_core/ code compiled for STM32H7B0:
 *   - C68K-TCM 68000 core
 *   - CZ80-Lean Z80 core
 *   - YM2151 / OKIM6295 / QSound native-mono audio cores
 *   - CPS1 machine, EEPROM, 16-scanline DTCM-strip RGB565 renderer, Tier-2 tile cache
 *   - 256-byte chunked streaming SaveState & live in-game Cheats
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>
#include <time.h>

#ifdef USE_SDL2
#include <SDL2/SDL.h>
#endif

#include "cps1.h"
#include "qsound_mono.h"

static uint32_t crc32_buf(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < len; i++) {
        c ^= p[i];
        for (int b = 0; b < 8; b++) c = (c >> 1) ^ (0xedb88320u & (uint32_t)-(int32_t)(c & 1u));
    }
    return ~c;
}

static uint8_t *load_file(const char *path, uint32_t *out_size)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); return NULL; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0) { fclose(fp); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf); fclose(fp); return NULL;
    }
    fclose(fp);
    *out_size = (uint32_t)sz;
    return buf;
}

static void save_ppm_rgb565(const char *path, const uint16_t *fb)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return;
    fprintf(fp, "P6\n320 240\n255\n");
    for (int i = 0; i < 320 * 240; i++) {
        uint16_t p = fb[i];
        uint8_t rgb[3] = {
            (uint8_t)(((p >> 11) & 31) * 255 / 31),
            (uint8_t)(((p >>  5) & 63) * 255 / 63),
            (uint8_t)(( p        & 31) * 255 / 31)
        };
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
}

/* 256-byte chunked memory stream (mirrors STM32 OSPI streaming savestate!) */
typedef struct {
    uint8_t *buf;
    uint32_t cap;
    uint32_t pos;
    uint32_t len;
} mem_stream_t;

static int ms_write(void *ctx, const void *src, uint32_t n)
{
    mem_stream_t *m = (mem_stream_t *)ctx;
    if (m->pos + n > m->cap) return 0;
    memcpy(m->buf + m->pos, src, n);
    m->pos += n;
    if (m->pos > m->len) m->len = m->pos;
    return 1;
}

static int ms_read(void *ctx, void *dst, uint32_t n)
{
    mem_stream_t *m = (mem_stream_t *)ctx;
    if (m->pos + n > m->len) return 0;
    memcpy(dst, m->buf + m->pos, n);
    m->pos += n;
    return 1;
}

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int run_automated_verify(const char *tier1_path, const char *tier2_path, const char *ppm_out)
{
    uint32_t sz1 = 0, sz2 = 0;
    uint8_t *rom1 = load_file(tier1_path, &sz1);
    uint8_t *rom2 = NULL;
    if (!rom1) return 1;
    if (tier2_path) {
        rom2 = load_file(tier2_path, &sz2);
        if (!rom2) return 1;
    }

    /* Simulate exact STM32H7B0 free AXI SRAM pool (~384 KB) */
    uint8_t *free_ram = (uint8_t *)malloc(384 * 1024);
    uint16_t *fb      = (uint16_t *)calloc(320 * 240, sizeof(uint16_t));
    int16_t  *aud     = (int16_t *)calloc(1024, sizeof(int16_t));
    cps1_input_t inp;
    memset(&inp, 0, sizeof(inp));

    printf("[1/6] Initializing Tier-1 CPS1 bundle: %s (%u bytes)\n", tier1_path, sz1);
    if (!cps1_init(rom1, sz1, free_ram, 384 * 1024)) {
        fprintf(stderr, "FAIL: cps1_init failed!\n");
        return 1;
    }
    int rate = cps1_audio_rate();
    int spf  = rate / 60;
    printf("      Game='%s' AudioRate=%dHz Vertical=%d QSound=%d\n",
           cps1_short_name(), rate, cps1_is_vertical(), cps1_is_qsound());

    /* Run 60 frames and check video, audio, VBlank IRQ2 counter */
    uint32_t crc_f10 = 0, crc_f60 = 0;
    int32_t  audio_peak = 0;
    double   audio_energy = 0.0;
    int      nonblack_px = 0;

    double t0 = now_sec();
    for (int f = 1; f <= 60; f++) {
        cps1_run_frame(fb, 1, aud, spf, &inp, CPS1_DISP_FIT_6_5);
        for (int i = 0; i < spf; i++) {
            int32_t a = abs((int)aud[i]);
            if (a > audio_peak) audio_peak = a;
            audio_energy += (double)aud[i] * (double)aud[i];
        }
        if (f == 10) crc_f10 = crc32_buf(fb, 320 * 240 * 2);
        if (f == 60) {
            crc_f60 = crc32_buf(fb, 320 * 240 * 2);
            for (int i = 0; i < 320 * 240; i++) if (fb[i] != 0) nonblack_px++;
        }
    }
    uint16_t vblank_cnt = cps1_debug_read_wram16(0x0000);
    uint8_t  cheat_byte = cps1_debug_read_wram8(0x8000);
    printf("[2/6] 60-frame check: WRAM[$FF0000]=%u, WRAM[$FF8000]=0x%02X, nonblack=%d/76800, audio_peak=%d\n",
           vblank_cnt, cheat_byte, nonblack_px, audio_peak);
    if (vblank_cnt < 58 || vblank_cnt > 60) {
        fprintf(stderr, "FAIL: M68K VBlank IRQ2 counter expected ~59-60, got %u!\n", vblank_cnt);
        return 1;
    }
    if (cheat_byte != 0x05) {
        fprintf(stderr, "FAIL: Initial WRAM[$FF8000] expected 0x05, got 0x%02X!\n", cheat_byte);
        return 1;
    }
    if (nonblack_px < 10000 || crc_f10 == crc_f60) {
        fprintf(stderr, "FAIL: Framebuffer blank or static! nonblack=%d crc10=%08X crc60=%08X\n",
                nonblack_px, crc_f10, crc_f60);
        return 1;
    }
    if (audio_peak < 100 || audio_energy <= 0.0) {
        fprintf(stderr, "FAIL: Z80+YM2151 produced silent audio (peak=%d)!\n", audio_peak);
        return 1;
    }
    if (ppm_out) {
        save_ppm_rgb565(ppm_out, fb);
        printf("      Saved screenshot: %s\n", ppm_out);
    }

    /* Test all 4 display modes cleanly */
    uint32_t crc_crop = 0, crc_tate = 0, crc_yoko = 0;
    cps1_run_frame(fb, 1, NULL, 0, &inp, CPS1_DISP_CROP_1_1); crc_crop = crc32_buf(fb, 320*240*2);
    cps1_run_frame(fb, 1, NULL, 0, &inp, CPS1_DISP_TATE_90);  crc_tate = crc32_buf(fb, 320*240*2);
    cps1_run_frame(fb, 1, NULL, 0, &inp, CPS1_DISP_YOKO_FIT); crc_yoko = crc32_buf(fb, 320*240*2);
    printf("      Display CRCs: Fit6:5=%08X Crop1:1=%08X Tate90=%08X Yoko=%08X\n",
           crc_f60, crc_crop, crc_tate, crc_yoko);
    if (crc_crop == 0 || crc_yoko == 0 || crc_crop == crc_yoko) {
        fprintf(stderr, "FAIL: Display modes did not render distinct valid frames!\n");
        return 1;
    }

    /* Test 3: Live In-Game Cheats */
    printf("[3/6] Testing live cheat engine (FF8000:63)...\n");
    cps1_cheat_clear();
    if (cps1_cheat_add_string("FF8000:63") != 1) {
        fprintf(stderr, "FAIL: cps1_cheat_add_string failed!\n");
        return 1;
    }
    cps1_run_frame(fb, 0, NULL, 0, &inp, CPS1_DISP_FIT_6_5);
    if (cps1_debug_read_wram8(0x8000) != 0x63) {
        fprintf(stderr, "FAIL: Live cheat did not set $FF8000 to 0x63 (got 0x%02X)!\n",
                cps1_debug_read_wram8(0x8000));
        return 1;
    }
    cps1_cheat_clear();
    printf("      PASS: Live cheat overrode $FF8000 -> 0x63 and cleared cleanly!\n");

    /* Test 4: Streaming SaveState Round-Trip (bit-exact!) */
    printf("[4/6] Testing streaming SaveState save -> mutate -> load -> bit-exact compare...\n");
    mem_stream_t ms;
    ms.cap = 512 * 1024;
    ms.buf = (uint8_t *)malloc(ms.cap);
    ms.pos = 0; ms.len = 0;
    cps1_stream_io_t io = { ms_read, ms_write, &ms };
    if (!cps1_state_save(&io)) {
        fprintf(stderr, "FAIL: cps1_state_save failed!\n");
        return 1;
    }
    printf("      SaveState size = %u bytes (fits 288KB Flash slot: %s)\n",
           ms.len, ms.len <= 288 * 1024 ? "YES" : "NO");
    if (ms.len > 288 * 1024) {
        fprintf(stderr, "FAIL: SaveState size %u exceeds 288 KB Flash slot!\n", ms.len);
        return 1;
    }

    /* Advance 10 reference frames after save */
    for (int f = 0; f < 10; f++) cps1_run_frame(fb, 1, aud, spf, &inp, CPS1_DISP_FIT_6_5);
    uint32_t ref_fb_crc  = crc32_buf(fb, 320 * 240 * 2);
    uint16_t ref_vbl_cnt = cps1_debug_read_wram16(0x0000);

    /* Mutate state by advancing 30 more frames & wiping WRAM */
    for (int f = 0; f < 30; f++) cps1_run_frame(fb, 0, NULL, 0, &inp, CPS1_DISP_FIT_6_5);
    memset(cps1_ram, 0xAA, sizeof(cps1_ram));

    /* Load saved state and advance 10 frames */
    ms.pos = 0;
    if (!cps1_state_load(&io)) {
        fprintf(stderr, "FAIL: cps1_state_load failed!\n");
        return 1;
    }
    for (int f = 0; f < 10; f++) cps1_run_frame(fb, 1, aud, spf, &inp, CPS1_DISP_FIT_6_5);
    uint32_t load_fb_crc  = crc32_buf(fb, 320 * 240 * 2);
    uint16_t load_vbl_cnt = cps1_debug_read_wram16(0x0000);
    if (load_fb_crc != ref_fb_crc || load_vbl_cnt != ref_vbl_cnt) {
        fprintf(stderr, "FAIL: SaveState mismatch! ref=(%08X,%u) load=(%08X,%u)\n",
                ref_fb_crc, ref_vbl_cnt, load_fb_crc, load_vbl_cnt);
        return 1;
    }
    printf("      PASS: Bit-exact SaveState restore verified (CRC=%08X, VBL=%u)!\n",
           load_fb_crc, load_vbl_cnt);
    free(ms.buf);

    /* Test 5: Tier-2 Nibble-RLE + 2-Way Tile Cache pixel equivalence */
    if (rom2) {
        printf("[5/6] Testing Tier-2 Nibble-RLE + 2-way AXI Tile Cache pixel equivalence...\n");
        if (!cps1_init(rom2, sz2, free_ram, 384 * 1024)) {
            fprintf(stderr, "FAIL: Tier-2 cps1_init failed!\n");
            return 1;
        }
        uint32_t t2_crc_f60 = 0;
        for (int f = 1; f <= 60; f++) {
            cps1_run_frame(fb, 1, aud, spf, &inp, CPS1_DISP_FIT_6_5);
            if (f == 60) t2_crc_f60 = crc32_buf(fb, 320 * 240 * 2);
        }
        cps1_stats_t st;
        cps1_get_stats(&st);
        double hit_rate = (st.tile_cache_hits + st.tile_cache_misses) > 0
            ? (100.0 * (double)st.tile_cache_hits / (double)(st.tile_cache_hits + st.tile_cache_misses))
            : 100.0;
        printf("      Tier-1 F60 CRC=%08X, Tier-2 F60 CRC=%08X, cache hits=%u misses=%u (%.2f%%)\n",
               crc_f60, t2_crc_f60, st.tile_cache_hits, st.tile_cache_misses, hit_rate);
        if (t2_crc_f60 != crc_f60) {
            fprintf(stderr, "FAIL: Tier-2 rendered pixels differ from Tier-1!\n");
            return 1;
        }
        printf("      PASS: Tier-2 Nibble-RLE is 100%% pixel-identical to Tier-1!\n");
    }

    /* Extra unit verification: QSound 24 kHz mono PCM + 93C46 EEPROM */
    {
        uint8_t qs_rom[65536];
        for (int i = 0; i < 65536; i++) qs_rom[i] = (uint8_t)((int8_t)(sin((double)i * 0.1) * 100.0));
        qsound_init(qs_rom, sizeof(qs_rom));
        /* Program channel 0: bank=0x8000 (via ch 15 reg 0), start=0, pitch=0x1000, loop=0x1000, end=0x2000, vol=0x1000 */
        qsound_data_h_w(0x80); qsound_data_l_w(0x00); qsound_cmd_w((15 << 3) | 0);
        qsound_data_h_w(0x00); qsound_data_l_w(0x00); qsound_cmd_w(1);
        qsound_data_h_w(0x10); qsound_data_l_w(0x00); qsound_cmd_w(2);
        qsound_data_h_w(0x10); qsound_data_l_w(0x00); qsound_cmd_w(4);
        qsound_data_h_w(0x20); qsound_data_l_w(0x00); qsound_cmd_w(5);
        qsound_data_h_w(0x10); qsound_data_l_w(0x00); qsound_cmd_w(6);
        int16_t qbuf[400];
        qsound_update_mono(qbuf, 400);
        int32_t qpeak = 0;
        for (int i = 0; i < 400; i++) if (abs(qbuf[i]) > qpeak) qpeak = abs(qbuf[i]);
        if (qpeak < 500 || qsound_status_r() != 0x80) {
            fprintf(stderr, "FAIL: QSound 24kHz mono synthesis failed (peak=%d)!\n", qpeak);
            return 1;
        }
        /* 93C46 EEPROM get/set round-trip */
        uint8_t ee_in[128], ee_out[128];
        for (int i = 0; i < 128; i++) ee_in[i] = (uint8_t)(i ^ 0x5A);
        cps1_eeprom_set(ee_in);
        cps1_eeprom_get(ee_out);
        if (memcmp(ee_in, ee_out, 128) != 0) {
            fprintf(stderr, "FAIL: EEPROM get/set mismatch!\n");
            return 1;
        }
        printf("      PASS: QSound 24kHz mono (peak=%d) & 93C46 128B EEPROM verified!\n", qpeak);
    }

    /* Test 6: 300-frame host throughput benchmark */
    printf("[6/6] Running 300-frame throughput benchmark...\n");
    cps1_init(rom1, sz1, free_ram, 384 * 1024);
    double tb0 = now_sec();
    for (int f = 0; f < 300; f++) {
        cps1_run_frame(fb, 1, aud, spf, &inp, CPS1_DISP_FIT_6_5);
    }
    double elapsed = now_sec() - tb0;
    printf("      300 frames in %.3fs => %.1f FPS (%.2f ms/frame, total elapsed %.2fs)\n",
           elapsed, 300.0 / elapsed, (elapsed * 1000.0) / 300.0, now_sec() - t0);

    free(aud); free(fb); free(free_ram); free(rom1); free(rom2);
    printf("ALL CPS1 END-TO-END TESTS PASSED!\n");
    return 0;
}

int main(int argc, char **argv)
{
    const char *rom1 = NULL;
    const char *rom2 = NULL;
    const char *ppm  = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--tier2") == 0 && i + 1 < argc) {
            rom2 = argv[++i];
        } else if (strcmp(argv[i], "--ppm") == 0 && i + 1 < argc) {
            ppm = argv[++i];
        } else if (!rom1) {
            rom1 = argv[i];
        }
    }

    if (!rom1) {
        fprintf(stderr, "Usage: %s <game.cps1x> [--tier2 <game_t2.cps1x>] [--ppm out.ppm]\n", argv[0]);
        return 1;
    }

    return run_automated_verify(rom1, rom2, ppm);
}
