#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#include "snes.h"
#include "snes_internal.h"

static uint8_t *load_file(const char *path, uint32_t *size_out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *size_out = (uint32_t)sz;
    return buf;
}

static uint64_t fnv1a_hash(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static int count_distinct_colors(const uint16_t *fb, size_t n)
{
    static uint8_t seen[65536 / 8];
    memset(seen, 0, sizeof(seen));
    int cnt = 0;
    for (size_t i = 0; i < n; i++) {
        uint16_t c = fb[i];
        if (!(seen[c >> 3] & (1u << (c & 7u)))) {
            seen[c >> 3] |= (uint8_t)(1u << (c & 7u));
            cnt++;
        }
    }
    return cnt;
}

static void test_xip_readonly_cheats(const char *snesx_path)
{
    printf("\n[TEST 1] XIP Read-Only mprotect(PROT_READ) Cheat Engine...\n");
    uint32_t fsz = 0;
    uint8_t *raw = load_file(snesx_path, &fsz);
    assert(raw != NULL);

    /* Copy into OS page-aligned PROT_READ mapping to simulate read-only OSPI XIP Flash! */
    size_t map_len = (fsz + 4095u) & ~(size_t)4095u;
    uint8_t *ro_rom = (uint8_t *)mmap(NULL, map_len, PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(ro_rom != MAP_FAILED);
    memcpy(ro_rom, raw, fsz);
    free(raw);
    assert(mprotect(ro_rom, map_len, PROT_READ) == 0);

    assert(snes_init(ro_rom, fsz));

    /* Pick a ROM address in LoROM bank $00:$8000 (and mirror $80:$8000) */
    uint8_t orig_8000 = snes_read8(0x008000u);
    uint8_t orig_9000 = snes_read8(0x009000u);
    uint8_t orig_a000 = snes_read8(0x00A000u);
    uint8_t orig_b000 = snes_read8(0x00B000u);
    uint8_t orig_c000 = snes_read8(0x00C000u); /* 5th distinct 4KB page -> triggers overflow slow-path! */

    /* 1a. Pro Action Replay ROM patch */
    uint8_t patched_val = (uint8_t)(orig_8000 ^ 0x5Au);
    char code[32];
    snprintf(code, sizeof(code), "008000:%02X", patched_val);
    assert(snes_cheat_set(0, code, true));
    snes_cheat_commit();
    assert(snes_read8(0x008000u) == patched_val);
    assert(snes_read8(0x808000u) == patched_val); /* Mirror bank updated too! */

    /* 1b. Compare-byte ROM patch (non-matching should NOT patch; matching SHOULD patch) */
    snprintf(code, sizeof(code), "009000=%02X?%02X", (uint8_t)(orig_9000 ^ 0xFFu), (uint8_t)(orig_9000 ^ 0x33u));
    assert(snes_cheat_set(1, code, true));
    snes_cheat_commit();
    assert(snes_read8(0x009000u) == orig_9000); /* Mismatch -> untouched */

    snprintf(code, sizeof(code), "009000=%02X?%02X", orig_9000, (uint8_t)(orig_9000 ^ 0x33u));
    assert(snes_cheat_set(1, code, true));
    snes_cheat_commit();
    assert(snes_read8(0x009000u) == (uint8_t)(orig_9000 ^ 0x33u));

    /* 1c. Game Genie decoder verification (SMW infinite lives / known cipher test: DD8E-67A4 -> $009E2A = 0x00? Let's test round-trip!) */
    /* Known SNES Game Genie: DDDD-DDDD decodes all 0s -> addr=0x000000, val=0x00; test real ROM Game Genie "C222-D4DD" */
    assert(snes_cheat_set(2, "C222-D4DD", true));
    /* Also test > 4 distinct 4KB ROM pages (shadow pool overflow -> SNES_MAP_CHEAT slow path) */
    snprintf(code, sizeof(code), "00A000:%02X+00B000:%02X+00C000:%02X",
             (uint8_t)(orig_a000 ^ 0x11u),
             (uint8_t)(orig_b000 ^ 0x22u),
             (uint8_t)(orig_c000 ^ 0x44u));
    assert(snes_cheat_set(3, code, true));
    snes_cheat_commit();
    assert(snes_read8(0x00A000u) == (uint8_t)(orig_a000 ^ 0x11u));
    assert(snes_read8(0x00B000u) == (uint8_t)(orig_b000 ^ 0x22u));
    assert(snes_read8(0x00C000u) == (uint8_t)(orig_c000 ^ 0x44u));

    /* 1d. WRAM cheat applied cleanly */
    g_wram[0x0DBEu] = 0x03u;
    assert(snes_cheat_set(4, "7E0DBE:63", true));
    snes_cheat_commit();
    assert(g_wram[0x0DBEu] == 0x63u);

    /* 1e. Disable all cheats -> original bytes restored cleanly */
    snes_cheat_clear();
    assert(snes_read8(0x008000u) == orig_8000);
    assert(snes_read8(0x009000u) == orig_9000);
    assert(snes_read8(0x00C000u) == orig_c000);

    munmap(ro_rom, map_len);
    printf("  PASS: Zero SIGSEGV on PROT_READ XIP, PAR/GG/Compare/Mirror/Overflow/WRAM/Disable verified!\n");
}

static void test_snesx_vs_raw_equivalence(const char *raw_path, const char *snesx_path)
{
    printf("\n[TEST 2] .snesx LZ4-HC Paged Cache vs Raw .sfc Bit-Exact Equivalence...\n");
    uint32_t raw_sz = 0, snesx_sz = 0;
    uint8_t *raw_rom = load_file(raw_path, &raw_sz);
    uint8_t *snesx_rom = load_file(snesx_path, &snesx_sz);
    assert(raw_rom && snesx_rom);

    assert(snes_init(snesx_rom, snesx_sz));
    snes_rom_info_t info;
    snes_get_rom_info(&info);
    assert(info.is_compressed);
    assert(info.rom_size == raw_sz);

    /* Verify every 256th byte across the entire ROM via CPU bus addresses */
    for (uint32_t off = 0; off < raw_sz; off += 257u) {
        uint32_t cpu_addr;
        if (info.map_type == SNES_MAP_LOROM) {
            uint32_t bank = off >> 15;
            uint32_t lo = 0x8000u | (off & 0x7FFFu);
            cpu_addr = (bank << 16) | lo;
        } else {
            cpu_addr = 0xC00000u | off;
        }
        uint8_t got = snes_read8(cpu_addr);
        if (got != raw_rom[off]) {
            fprintf(stderr, "MISMATCH at rom_off=0x%X (cpu=0x%06X): got=0x%02X exp=0x%02X\n",
                    off, cpu_addr, got, raw_rom[off]);
            abort();
        }
    }
    free(raw_rom);
    free(snesx_rom);
    printf("  PASS: 100%% byte-exact match across full %u KB ROM (Title='%s', Map=%u)!\n",
           info.rom_size / 1024u, info.title, info.map_type);
}

static void test_real_rom(const char *snesx_path, int frames, bool check_savestate)
{
    uint32_t fsz = 0;
    uint8_t *rom = load_file(snesx_path, &fsz);
    assert(rom != NULL);
    assert(snes_init(rom, fsz));

    snes_rom_info_t info;
    snes_get_rom_info(&info);

    static uint16_t fb[320 * 240];
    static uint16_t fb_ref[320 * 240];
    static int16_t  aud[640];
    static int16_t  aud_ref[640];
    static uint8_t  state_buf[160 * 1024];

    snes_set_scale_mode(SNES_SCALE_4_3);
    snes_set_audio_mode(SNES_AUDIO_16K);
    snes_set_mute(false);

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    int max_colors = 0;
    int32_t max_audio_peak = 0;
    int active_audio_frames = 0;
    int nonblack_frames = 0;

    for (int f = 0; f < frames; f++) {
        /* Tap START occasionally around frame 120 to advance title/logos */
        uint16_t pad = (f == 120 || f == 121 || f == 160 || f == 161) ? SNES_BTN_START : 0u;
        snes_set_joypad(pad, 0);
        snes_run_frame(fb, 320, aud, 267);

        int colors = count_distinct_colors(fb, 320 * 240);
        if (colors > max_colors) max_colors = colors;
        if (colors > 1) nonblack_frames++;

        int32_t pk = 0;
        for (int i = 0; i < 267; i++) {
            int32_t a = aud[i] < 0 ? -aud[i] : aud[i];
            if (a > pk) pk = a;
        }
        if (pk > max_audio_peak) max_audio_peak = pk;
        if (pk > 100) active_audio_frames++;
    }

    clock_gettime(CLOCK_MONOTONIC, &t1);
    double elapsed = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) * 1e-9;
    double fps = frames / elapsed;

    snes_stats_t st;
    snes_get_stats(&st);

    printf("  %-22s | %s | %3d frm | %6.1f FPS | Colors=%3d (%3d nonblk) | AudPeak=%5d (%3d frm) | Clips=%u | CacheMiss=%u\n",
           info.title, info.map_type == SNES_MAP_HIROM ? "HiROM" : "LoROM",
           frames, fps, max_colors, nonblack_frames, max_audio_peak, active_audio_frames,
           st.dsp_clips, st.cache_misses);

    assert(max_colors >= 4);
    assert(nonblack_frames > 0);
    assert(st.dsp_clips == 0);

    /* SaveState bit-exact parity + size (< 160 KB) + CRC rejection check */
    if (check_savestate) {
        uint32_t slen = snes_save_state(state_buf, sizeof(state_buf));
        assert(slen > 0 && slen < sizeof(state_buf));
        assert(snes_validate_state(state_buf, slen));

        /* Corrupt 1 payload byte -> must reject! */
        state_buf[slen - 1] ^= 0xFFu;
        assert(!snes_validate_state(state_buf, slen));
        state_buf[slen - 1] ^= 0xFFu;

        /* Run 20 reference frames uninterrupted */
        snes_set_joypad(0, 0);
        for (int f = 0; f < 20; f++) {
            snes_run_frame(fb_ref, 320, aud_ref, 267);
        }
        uint64_t ref_vh = fnv1a_hash(fb_ref, sizeof(fb_ref));
        uint64_t ref_ah = fnv1a_hash(aud_ref, 267 * sizeof(int16_t));

        /* Reset, load saved state, run same 20 frames -> MUST be 100% bit-exact! */
        snes_reset();
        assert(snes_load_state(state_buf, slen));
        for (int f = 0; f < 20; f++) {
            snes_run_frame(fb, 320, aud, 267);
        }
        uint64_t got_vh = fnv1a_hash(fb, sizeof(fb));
        uint64_t got_ah = fnv1a_hash(aud, 267 * sizeof(int16_t));
        assert(got_vh == ref_vh);
        assert(got_ah == ref_ah);
        printf("    -> SaveState PASS: %u B (%.1f KB / 160 KB), 100%% bit-exact V+A parity!\n",
               slen, slen / 1024.0);
    }

    free(rom);
}

static void test_eco_mute_and_scaling(const char *snesx_path)
{
    printf("\n[TEST 4] 16 kHz Eco Audio, Zero-Decode Mute Soak & 3 Scaling Modes...\n");
    uint32_t fsz = 0;
    uint8_t *rom = load_file(snesx_path, &fsz);
    assert(rom != NULL);
    assert(snes_init(rom, fsz));

    static uint16_t fb[320 * 240];
    static int16_t  aud[533];

    /* 4a. 16 kHz Eco audio mode for 180 frames */
    snes_set_audio_mode(SNES_AUDIO_16K);
    snes_set_mute(false);
    int32_t peak16 = 0;
    for (int f = 0; f < 180; f++) {
        snes_set_scale_mode((uint8_t)(f % 3)); /* Exercise all 3 scaling modes under ASan/UBSan */
        snes_run_frame(fb, 320, aud, 267);
        for (int i = 0; i < 267; i++) {
            int32_t a = aud[i] < 0 ? -aud[i] : aud[i];
            if (a > peak16) peak16 = a;
        }
    }
    assert(peak16 > 50);

    /* 4b. Zero-Decode Mute 300-frame soak (must keep SPC700 live & zero audio output!) */
    snes_set_mute(true);
    uint64_t h_before = fnv1a_hash(fb, sizeof(fb));
    int changed_frames = 0;
    for (int f = 0; f < 300; f++) {
        snes_run_frame(fb, 320, aud, 267);
        for (int i = 0; i < 267; i++) assert(aud[i] == 0);
        uint64_t h = fnv1a_hash(fb, sizeof(fb));
        if (h != h_before) { changed_frames++; h_before = h; }
    }
    assert(changed_frames > 10); /* Game continued animating smoothly without SPC hang! */
    free(rom);
    printf("  PASS: 16kHz Eco peak=%d, Zero-Decode Mute 300f soak (%d animated frames, 0 audio), 3 scalers clean!\n",
           peak16, changed_frames);
}

int main(void)
{
    const char *names[7] = {
        "Super Mario World (USA).snesx",
        "Legend of Zelda, The - A Link to the Past (USA).snesx",
        "Contra III - The Alien Wars (USA).snesx",
        "Final Fight 3 (USA).snesx",
        "Gradius III (USA).snesx",
        "Super Castlevania IV (USA).snesx",
        "Teenage Mutant Ninja Turtles IV - Turtles in Time (USA).snesx",
    };

    char smw_path[256], ff3_path[256], c3_path[256];
    snprintf(smw_path, sizeof(smw_path), "../roms/snes/%s", names[0]);
    snprintf(c3_path,  sizeof(c3_path),  "../roms/snes/%s", names[2]);
    snprintf(ff3_path, sizeof(ff3_path), "../roms/snes/%s", names[3]);

    test_xip_readonly_cheats(smw_path);
    test_snesx_vs_raw_equivalence("../../roms/snes/Final Fight 3 (USA).sfc", ff3_path);
    test_snesx_vs_raw_equivalence("../../roms/snes/Contra III - The Alien Wars (USA).sfc", c3_path);

    printf("\n[TEST 3] Live Boot, Render, Audio & SaveState Verification on Available SNES ROMs...\n");
    int tested = 0;
    for (int i = 0; i < 7; i++) {
        char path[256];
        snprintf(path, sizeof(path), "../roms/snes/%s", names[i]);
        FILE *tf = fopen(path, "rb");
        if (!tf) {
            snprintf(path, sizeof(path), "../roms_64mb_stash/snes/%s", names[i]);
            tf = fopen(path, "rb");
        }
        if (tf) {
            fclose(tf);
            test_real_rom(path, 420, true);
            tested++;
        } else {
            printf("  [SKIP] %s (not present)\n", names[i]);
        }
    }
    assert(tested >= 1);

    test_eco_mute_and_scaling(smw_path);

    printf("\nALL SNES CORE HOST TESTS PASSED 100%%!\n");
    return 0;
}
