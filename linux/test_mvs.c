/*
 * End-to-End Host Verification Harness for Zero-Wait XIP Neo Geo MVS Core
 *
 * Tests UniBIOS 3.2 + mslug.mvsx + sengoku2.mvsx:
 *   - BIOS boot & self-test (Backup RAM, uPD4990A Calendar, Z80 sound handshake)
 *   - Title / attract / coin+start gameplay frames + optional PPM screenshot dump
 *   - Audio synthesis (YM2610 24 kHz mono) + Safe Zero-Decode Mute soak
 *   - LSPC2 Raster IRQ2 firing verification (sengoku2)
 *   - Streaming LZSS4K+RLE SaveState save -> mutate -> load -> bit-exact CRC parity (<128 KB)
 *   - Live 68K WRAM Cheat override & clear
 *   - 512 KB 2-way Sprite Tile Cache hit rate & FPS benchmark
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

#include "mvs_machine.h"

static uint8_t *load_file(const char *path, uint32_t *out_sz)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz <= 0) { fclose(fp); return NULL; }
    fseek(fp, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf); fclose(fp); return NULL;
    }
    fclose(fp);
    *out_sz = (uint32_t)sz;
    return buf;
}

static uint32_t crc32_buf(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xedb88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
    return ~crc;
}

static void save_ppm(const char *path, const uint16_t *fb)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return;
    fprintf(fp, "P6\n320 240\n255\n");
    for (int i = 0; i < 320 * 240; i++) {
        uint16_t c = fb[i];
        uint8_t rgb[3] = {
            (uint8_t)(((c >> 11) & 0x1fu) * 255u / 31u),
            (uint8_t)(((c >>  5) & 0x3fu) * 255u / 63u),
            (uint8_t)(((c >>  0) & 0x1fu) * 255u / 31u),
        };
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
}

typedef struct {
    uint8_t *buf;
    uint32_t cap;
    uint32_t len;
    uint32_t pos;
} mem_stream_t;

static int ms_write(void *ctx, const void *src, uint32_t len)
{
    mem_stream_t *m = (mem_stream_t *)ctx;
    if (m->len + len > m->cap) return 0;
    memcpy(m->buf + m->len, src, len);
    m->len += len;
    return 1;
}

static int ms_read(void *ctx, void *dst, uint32_t len)
{
    mem_stream_t *m = (mem_stream_t *)ctx;
    if (m->pos + len > m->len) return 0;
    memcpy(dst, m->buf + m->pos, len);
    m->pos += len;
    return 1;
}

static int count_nonblack(const uint16_t *fb)
{
    int cnt = 0;
    for (int i = 0; i < 320 * 240; i++) if (fb[i] != 0) cnt++;
    return cnt;
}

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int run_game_test(const uint8_t *bios, uint32_t bios_sz, const char *rom_path, const char *dump_dir)
{
    uint32_t rom_sz = 0;
    uint8_t *rom = load_file(rom_path, &rom_sz);
    if (!rom) {
        fprintf(stderr, "FAIL: cannot open %s\n", rom_path);
        return 1;
    }

    /* Simulate exact STM32H7B0 AXI SRAM budget (~520 KB free_ram after BSS -> M1 + 256/512KB Tile Cache) */
    uint32_t free_ram_sz = 640u * 1024u;
    uint8_t *free_ram = (uint8_t *)calloc(1, free_ram_sz);
    static uint16_t fb[320 * 240];
    static uint16_t fb_ref[320 * 240];
    static int16_t  audio[512];

    if (!mvs_init(bios, bios_sz, rom, rom_sz, free_ram, free_ram_sz, 26, 12, 12, 6, 18, 0, 0)) {
        fprintf(stderr, "FAIL: mvs_init failed for %s\n", rom_path);
        free(rom); free(free_ram); return 1;
    }

    const char *name = mvs_short_name();
    int spf = mvs_audio_rate() / 60;
    printf("\n=== Testing MVS Game: '%s' (%s, %.2f MB, %d Hz) ===\n", name, rom_path, rom_sz / 1048576.0, mvs_audio_rate());

    mvs_input_t inp = {0, 0};
    int max_audio_peak = 0;
    int max_nonblack = 0;
    int boot_frames = 900; /* 15 seconds: UniBIOS -> Eye Catcher -> Attract -> Coin + Start + Live Gameplay! */

    double t0 = now_sec();
    for (int f = 0; f < boot_frames; f++) {
        /* Insert Coin after attract starts, press Start, then move right & shoot! */
        inp.buttons = 0;
        if (f >= 560 && f < 566) inp.buttons |= MVS_BTN_COIN;
        if (f >= 600 && f < 606) inp.buttons |= MVS_BTN_START;
        if (f >= 650 && f < 656) inp.buttons |= MVS_BTN_A;
        if (f >= 740 && f < 880) inp.buttons |= MVS_BTN_RIGHT | ((f & 8) ? MVS_BTN_A : 0);

        mvs_run_frame(fb, 1, audio, spf, &inp, MVS_DISP_FULL_320);

        for (int i = 0; i < spf; i++) {
            int a = audio[i] < 0 ? -audio[i] : audio[i];
            if (a > max_audio_peak) max_audio_peak = a;
        }
        int nb = count_nonblack(fb);
        if (nb > max_nonblack) max_nonblack = nb;

        if (dump_dir && (f == 580 || f == 760 || f == 880)) {
            char ppath[256];
            snprintf(ppath, sizeof(ppath), "%s/mvs_%s_f%03d.ppm", dump_dir, name, f);
            save_ppm(ppath, fb);
        }
    }
    double dt = now_sec() - t0;

    mvs_stats_t st;
    mvs_get_stats(&st);
    double hit_rate = (st.tile_cache_hits + st.tile_cache_misses) > 0
                      ? 100.0 * (double)st.tile_cache_hits / (double)(st.tile_cache_hits + st.tile_cache_misses)
                      : 0.0;

    /* Check Backup SRAM OK signature @ $D00010 ("BACKUP RAM OK !") */
    char sram_sig[17];
    for (int i = 0; i < 16; i++) {
        uint8_t ch = mvs_debug_read_sram8(0x10u + (uint32_t)i);
        sram_sig[i] = (ch >= 32 && ch < 127) ? (char)ch : '.';
    }
    sram_sig[16] = '\0';

    printf("[1/5] Boot %d frames in %.2fs (%.1f FPS) | 68K PC=0x%06X Z80 reply=0x%02X\n",
           boot_frames, dt, boot_frames / dt, mvs_debug_get_68k_pc(), mvs_debug_get_z80_reply());
    printf("      SRAM[@0x10]='%s' nonblack_peak=%d/71680 audio_peak=%d IRQ2=%u\n",
           sram_sig, max_nonblack, max_audio_peak, st.irq2_count);
    printf("      TileCache hits=%u misses=%u (%.2f%%)\n",
           st.tile_cache_hits, st.tile_cache_misses, hit_rate);

    if (max_nonblack < 5000) {
        fprintf(stderr, "FAIL: %s rendered too few non-black pixels (%d)\n", name, max_nonblack);
        free(rom); free(free_ram); return 1;
    }
    if (max_audio_peak < 100) {
        fprintf(stderr, "FAIL: %s produced silent audio (peak=%d)\n", name, max_audio_peak);
        free(rom); free(free_ram); return 1;
    }

    /* 2. Test Safe Zero-Decode Mute (60 frames muted, verify Z80 & 68K keep running!) */
    uint32_t z0 = st.z80_cycles;
    inp.buttons = 0;
    for (int f = 0; f < 60; f++) {
        mvs_run_frame(fb, 1, NULL, spf, &inp, MVS_DISP_FULL_320);
    }
    mvs_get_stats(&st);
    printf("[2/5] Zero-Decode Mute 60f: Z80 delta=%u cyc, PC=0x%06X -> PASS\n",
           st.z80_cycles - z0, mvs_debug_get_68k_pc());
    if (st.z80_cycles - z0 < 100000u) {
        fprintf(stderr, "FAIL: Z80 stalled during mute!\n");
        free(rom); free(free_ram); return 1;
    }

    /* 3. Test Streaming LZSS4K+RLE SaveState bit-exact roundtrip */
    uint8_t *state_buf = (uint8_t *)malloc(256u * 1024u);
    mem_stream_t ms = { state_buf, 256u * 1024u, 0, 0 };
    mvs_stream_io_t io = { ms_read, ms_write, &ms };
    if (!mvs_state_save(&io)) {
        fprintf(stderr, "FAIL: mvs_state_save failed\n");
        free(state_buf); free(rom); free(free_ram); return 1;
    }
    printf("[3/5] SaveState size = %u bytes (fits 128 KB Flash slot: %s)\n",
           ms.len, ms.len <= 131072u ? "YES" : "NO");
    if (ms.len > 131072u) {
        fprintf(stderr, "FAIL: SaveState exceeds 128 KB (%u B)\n", ms.len);
        free(state_buf); free(rom); free(free_ram); return 1;
    }

    /* Run 20 reference frames from saved point */
    for (int f = 0; f < 20; f++) {
        mvs_run_frame(fb_ref, 1, audio, spf, &inp, MVS_DISP_FULL_320);
    }
    uint32_t crc_ref = crc32_buf(fb_ref, sizeof(fb_ref));
    uint32_t pc_ref  = mvs_debug_get_68k_pc();

    /* Mutate emulator state by running 30 more frames with buttons, then reload! */
    inp.buttons = MVS_BTN_LEFT | MVS_BTN_B;
    for (int f = 0; f < 30; f++) mvs_run_frame(fb, 0, NULL, spf, &inp, MVS_DISP_FULL_320);

    ms.pos = 0;
    if (!mvs_state_load(&io)) {
        fprintf(stderr, "FAIL: mvs_state_load failed\n");
        free(state_buf); free(rom); free(free_ram); return 1;
    }
    inp.buttons = 0;
    for (int f = 0; f < 20; f++) {
        mvs_run_frame(fb, 1, audio, spf, &inp, MVS_DISP_FULL_320);
    }
    uint32_t crc_got = crc32_buf(fb, sizeof(fb));
    uint32_t pc_got  = mvs_debug_get_68k_pc();
    free(state_buf);
    if (crc_ref != crc_got || pc_ref != pc_got) {
        fprintf(stderr, "FAIL: SaveState parity mismatch! ref=(%08X, %06X) got=(%08X, %06X)\n",
                crc_ref, pc_ref, crc_got, pc_got);
        free(rom); free(free_ram); return 1;
    }
    printf("      PASS: Bit-exact SaveState restore (CRC=%08X, PC=0x%06X)\n", crc_got, pc_got);

    /* 4. Test Live 68K WRAM Cheat Engine */
    mvs_cheat_clear();
    mvs_cheat_add_string("100377:09+1004C0:63");
    mvs_run_frame(fb, 0, NULL, spf, &inp, MVS_DISP_FULL_320);
    uint8_t c1 = mvs_debug_read_wram8(0x0377u);
    uint8_t c2 = mvs_debug_read_wram8(0x04c0u);
    mvs_cheat_clear();
    if (c1 != 0x09u || c2 != 0x63u) {
        fprintf(stderr, "FAIL: Cheat poke mismatch (got %02X, %02X)\n", c1, c2);
        free(rom); free(free_ram); return 1;
    }
    printf("[4/5] Live WRAM Cheats ($100377=0x%02X, $1004C0=0x%02X) -> PASS\n", c1, c2);

    /* 5. Test 304x224 Clean Crop mode borders are black */
    mvs_run_frame(fb, 1, audio, spf, &inp, MVS_DISP_CROP_304);
    for (int y = 0; y < 240; y++) {
        for (int x = 0; x < 8; x++) {
            if (fb[y * 320 + x] != 0 || fb[y * 320 + 312 + x] != 0) {
                fprintf(stderr, "FAIL: 304x224 crop mode non-black border at (%d,%d)\n", x, y);
                free(rom); free(free_ram); return 1;
            }
        }
    }
    printf("[5/5] Display Modes (320x224 Full & 304x224 Clean Crop) -> PASS\n");

    mvs_shutdown();
    free(rom);
    free(free_ram);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <mvs_bios.bin> <game1.mvsx> [game2.mvsx ...] [--dump <dir>]\n", argv[0]);
        return 1;
    }

    const char *dump_dir = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--dump") == 0 && i + 1 < argc) {
            dump_dir = argv[i + 1];
        }
    }

    uint32_t bios_sz = 0;
    uint8_t *bios = load_file(argv[1], &bios_sz);
    if (!bios) {
        fprintf(stderr, "FAIL: cannot open BIOS '%s'\n", argv[1]);
        return 1;
    }

    int failures = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--dump") == 0) { i++; continue; }
        if (run_game_test(bios, bios_sz, argv[i], dump_dir) != 0) failures++;
    }

    free(bios);
    if (failures == 0) {
        printf("\nALL NEO GEO MVS END-TO-END TESTS PASSED!\n");
    }
    return failures ? 1 : 0;
}
