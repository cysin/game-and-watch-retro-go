/*
 * gen_ym2612.c — Hybrid YM2612 (OPN2) FM + DAC Synthesizer for STM32H7B0
 *
 * Combines PicoDrive's channel-at-a-time loop, 24-bit slot_mask silent-channel skip,
 * decoupled hardware timers, and fast DAC with compact 1.5 KB DTCM sin+pow+lfo LUTs,
 * full SSG-EG, CSM mode, CH3 3-slot mode, proper L/R panning, and Zero-Decode Mute.
 */

#include "gen_internal.h"

#define EG_OFF 0u
#define EG_REL 1u
#define EG_SUS 2u
#define EG_DEC 3u
#define EG_ATT 4u

/* ================= Compact 1.5 KB DTCM LUTs (vs 336 KB PicoDrive!) ================= */
static GEN_DTCM uint16_t s_sin_tab[256];       /* 512 B: 12-bit quarter-wave log-sin */
static GEN_DTCM uint16_t s_pow_tab[256];       /* 512 B: 11-bit exp2 table */
static GEN_DTCM int8_t   s_lfo_pm_tab[56][8];  /* 448 B: LFO PM delta table */
static uint8_t           s_tables_ready = 0u;

/* Hardware OPN2 constant tables (tiny, Flash/rodata) */
static const uint8_t k_reg_slot[4] = { 0u, 2u, 1u, 3u }; /* Reg offset -> S1,S2,S3,S4 */

static const uint16_t k_sl_tab[16] = {
    0u, 32u, 64u, 96u, 128u, 160u, 192u, 224u,
    256u, 288u, 320u, 352u, 384u, 416u, 448u, 992u
};

/* OPN2 Detune table (4 positive rows x 32 keycodes) */
static const uint8_t k_dt_tab[4][32] = {
    { 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0 },
    { 0,0,0,0,1,1,1,1, 1,1,1,1,2,2,2,2, 2,3,3,3,4,4,4,5, 5,6,6,7,8,8,8,8 },
    { 1,1,1,1,2,2,2,2, 2,3,3,3,4,4,4,5, 5,6,6,7,8,8,9,10,11,12,13,14,16,16,16,16 },
    { 2,2,2,2,2,3,3,3, 4,4,4,5,5,6,6,7, 8,8,9,10,11,12,13,14,16,17,19,20,22,22,22,22 }
};

/* Envelope rate shift (indexed by effective rate 0..63) */
static const uint8_t k_eg_shift[64] = {
    11,11,11,11, 10,10,10,10, 9,9,9,9, 8,8,8,8,
     7, 7, 7, 7,  6, 6, 6, 6, 5,5,5,5, 4,4,4,4,
     3, 3, 3, 3,  2, 2, 2, 2, 1,1,1,1, 0,0,0,0,
     0, 0, 0, 0,  0, 0, 0, 0, 0,0,0,0, 0,0,0,0
};

/* Envelope increment row index (indexed by effective rate 0..63) */
static const uint8_t k_eg_row[64] = {
    18,18, 0, 0,  0, 1, 2, 3,  0, 1, 2, 3,  0, 1, 2, 3,
     0, 1, 2, 3,  0, 1, 2, 3,  0, 1, 2, 3,  0, 1, 2, 3,
     0, 1, 2, 3,  0, 1, 2, 3,  0, 1, 2, 3,  0, 1, 2, 3,
     4, 5, 6, 7,  8, 9,10,11, 12,13,14,15, 16,16,16,16
};

static const uint8_t k_eg_inc[19][8] = {
    { 0,1,0,1,0,1,0,1 }, { 0,1,0,1,1,1,0,1 }, { 0,1,1,1,0,1,1,1 }, { 0,1,1,1,1,1,1,1 },
    { 1,1,1,1,1,1,1,1 }, { 1,1,1,2,1,1,1,2 }, { 1,2,1,2,1,2,1,2 }, { 1,2,2,2,1,2,2,2 },
    { 2,2,2,2,2,2,2,2 }, { 2,2,2,4,2,2,2,4 }, { 2,4,2,4,2,4,2,4 }, { 2,4,4,4,2,4,4,4 },
    { 4,4,4,4,4,4,4,4 }, { 4,4,4,8,4,4,4,8 }, { 4,8,4,8,4,8,4,8 }, { 4,8,8,8,4,8,8,8 },
    { 8,8,8,8,8,8,8,8 }, { 16,16,16,16,16,16,16,16 }, { 0,0,0,0,0,0,0,0 }
};

/* LFO sample periods (in native 53.27 kHz samples per LFO step) */
static const uint8_t k_lfo_period[8] = { 108u, 77u, 71u, 67u, 62u, 44u, 8u, 5u };

/* LFO AM attenuation shifts (ams 0..3 -> 8=off, 3, 1, 0) */
static const uint8_t k_ams_shift[4] = { 8u, 3u, 1u, 0u };

/* LFO PM base magnitudes (pms 0..7, fnum top 3 bits 0..7) */
static const uint8_t k_lfo_pm_base[8][8] = {
    { 0, 0, 0, 0, 0, 0, 0, 0 },
    { 0, 0, 0, 0, 1, 1, 1, 1 },
    { 0, 0, 0, 1, 1, 1, 2, 2 },
    { 0, 0, 1, 1, 2, 2, 3, 3 },
    { 0, 0, 1, 2, 2, 2, 3, 4 },
    { 0, 0, 2, 3, 4, 4, 5, 6 },
    { 0, 0, 4, 6, 8, 8,10,12 },
    { 0, 0, 8,12,16,16,20,24 }
};

/* Exact precomputed YM2612 quarter-wave log-sin & exp2 ROMs (0 libm / 0 IntFlash overhead) */
static const GEN_FLASH_CONST uint16_t k_ym_sin_rom[256] = {
    2137,1731,1543,1419,1326,1252,1190,1137,1091,1050,1013, 979, 949, 920, 894, 869,
     846, 825, 804, 785, 767, 749, 732, 717, 701, 687, 672, 659, 646, 633, 621, 609,
     598, 587, 576, 566, 556, 546, 536, 527, 518, 509, 501, 492, 484, 476, 468, 461,
     453, 446, 439, 432, 425, 418, 411, 405, 399, 392, 386, 380, 375, 369, 363, 358,
     352, 347, 341, 336, 331, 326, 321, 316, 311, 307, 302, 297, 293, 289, 284, 280,
     276, 271, 267, 263, 259, 255, 251, 248, 244, 240, 236, 233, 229, 226, 222, 219,
     215, 212, 209, 205, 202, 199, 196, 193, 190, 187, 184, 181, 178, 175, 172, 169,
     167, 164, 161, 159, 156, 153, 151, 148, 146, 143, 141, 138, 136, 134, 131, 129,
     127, 125, 122, 120, 118, 116, 114, 112, 110, 108, 106, 104, 102, 100,  98,  96,
      94,  92,  91,  89,  87,  85,  83,  82,  80,  78,  77,  75,  74,  72,  70,  69,
      67,  66,  64,  63,  62,  60,  59,  57,  56,  55,  53,  52,  51,  49,  48,  47,
      46,  45,  43,  42,  41,  40,  39,  38,  37,  36,  35,  34,  33,  32,  31,  30,
      29,  28,  27,  26,  25,  24,  23,  23,  22,  21,  20,  20,  19,  18,  17,  17,
      16,  15,  15,  14,  13,  13,  12,  12,  11,  10,  10,   9,   9,   8,   8,   7,
       7,   7,   6,   6,   5,   5,   5,   4,   4,   4,   3,   3,   3,   2,   2,   2,
       2,   1,   1,   1,   1,   1,   1,   1,   0,   0,   0,   0,   0,   0,   0,   0
};

static const GEN_FLASH_CONST uint16_t k_ym_pow_rom[256] = {
    2042,2037,2031,2026,2020,2015,2010,2004,1999,1993,1988,1983,1977,1972,1966,1961,
    1956,1951,1945,1940,1935,1930,1924,1919,1914,1909,1904,1898,1893,1888,1883,1878,
    1873,1868,1863,1858,1853,1848,1843,1838,1833,1828,1823,1818,1813,1808,1803,1798,
    1794,1789,1784,1779,1774,1769,1765,1760,1755,1750,1746,1741,1736,1732,1727,1722,
    1717,1713,1708,1704,1699,1694,1690,1685,1681,1676,1672,1667,1663,1658,1654,1649,
    1645,1640,1636,1631,1627,1623,1618,1614,1609,1605,1601,1596,1592,1588,1584,1579,
    1575,1571,1566,1562,1558,1554,1550,1545,1541,1537,1533,1529,1525,1520,1516,1512,
    1508,1504,1500,1496,1492,1488,1484,1480,1476,1472,1468,1464,1460,1456,1452,1448,
    1444,1440,1436,1433,1429,1425,1421,1417,1413,1409,1406,1402,1398,1394,1391,1387,
    1383,1379,1376,1372,1368,1364,1361,1357,1353,1350,1346,1342,1339,1335,1332,1328,
    1324,1321,1317,1314,1310,1307,1303,1300,1296,1292,1289,1286,1282,1279,1275,1272,
    1268,1265,1261,1258,1255,1251,1248,1244,1241,1238,1234,1231,1228,1224,1221,1218,
    1214,1211,1208,1205,1201,1198,1195,1192,1188,1185,1182,1179,1176,1172,1169,1166,
    1163,1160,1157,1154,1150,1147,1144,1141,1138,1135,1132,1129,1126,1123,1120,1117,
    1114,1111,1108,1105,1102,1099,1096,1093,1090,1087,1084,1081,1078,1075,1072,1069,
    1066,1064,1061,1058,1055,1052,1049,1046,1044,1041,1038,1035,1032,1030,1027,1024
};

void gen_ym_init_tables(void)
{
    if (s_tables_ready) return;

    memcpy(s_sin_tab, k_ym_sin_rom, sizeof(s_sin_tab));
    memcpy(s_pow_tab, k_ym_pow_rom, sizeof(s_pow_tab));

    /* Compact 448-byte LFO PM table: [pms*7 + fnum_hi - 1][quarter_step] */
    for (int pms = 1; pms < 8; pms++) {
        for (int fh = 0; fh < 8; fh++) {
            int row = (pms - 1) * 8 + fh;
            int base = k_lfo_pm_base[pms][fh];
            s_lfo_pm_tab[row][0] = 0;
            s_lfo_pm_tab[row][1] = (int8_t)(base >> 2);
            s_lfo_pm_tab[row][2] = (int8_t)(base >> 1);
            s_lfo_pm_tab[row][3] = (int8_t)((base * 3) >> 2);
            s_lfo_pm_tab[row][4] = (int8_t)base;
            s_lfo_pm_tab[row][5] = (int8_t)base;
            s_lfo_pm_tab[row][6] = (int8_t)((base * 3) >> 2);
            s_lfo_pm_tab[row][7] = (int8_t)(base >> 1);
        }
    }

    s_tables_ready = 1u;
}

/* ================= Frequency, Keycode & Envelope Helpers ================= */
static inline uint8_t ym_calc_keycode(uint16_t fnum, uint8_t block)
{
    /* OPN2 keycode: bits 4:2 = block, bit 1 = fnum bit 10,
     * bit 0 = (fnum bit 10 && (fnum bits 9..7 != 0)) || (!fnum bit 10 && (fnum bits 9..7 == 7)) */
    uint8_t n4 = (uint8_t)((fnum >> 10) & 1u);
    uint8_t n3_1 = (uint8_t)((fnum >> 7) & 7u);
    uint8_t n0 = n4 ? (uint8_t)(n3_1 != 0u) : (uint8_t)(n3_1 == 7u);
    return (uint8_t)((block << 2) | (n4 << 1) | n0);
}

static void ym_update_slot_freq(ym_slot_t *s, uint16_t fnum, uint8_t block, uint8_t keycode)
{
    uint32_t base = ((uint32_t)fnum << block) >> 1;
    int32_t dt_val = k_dt_tab[s->dt & 3u][keycode & 31u];
    if (s->dt & 4u) dt_val = -dt_val;
    uint32_t freq = (uint32_t)((int32_t)base + dt_val) & 0x1FFFFu;
    if (s->mul == 0u) s->incr = (freq >> 1) & 0xFFFFFu;
    else              s->incr = (freq * s->mul) & 0xFFFFFu;
    s->ksr = keycode >> s->ksr_shift;
}

static void ym_refresh_ch_freq(int ch_idx)
{
    ym_ch_t *ch = &g_ym.ch[ch_idx];
    bool ch3_special = (ch_idx == 2) && ((g_ym.mode & 0xC0u) != 0u);
    if (ch3_special) {
        /* CH3 special mode: S1->ch3[0], S2->ch3[1], S3->ch3[2], S4->ch.fnum */
        ym_update_slot_freq(&ch->slot[0], g_ym.ch3_fnum[0], g_ym.ch3_block[0], g_ym.ch3_keycode[0]);
        ym_update_slot_freq(&ch->slot[1], g_ym.ch3_fnum[1], g_ym.ch3_block[1], g_ym.ch3_keycode[1]);
        ym_update_slot_freq(&ch->slot[2], g_ym.ch3_fnum[2], g_ym.ch3_block[2], g_ym.ch3_keycode[2]);
        ym_update_slot_freq(&ch->slot[3], ch->fnum, ch->block, ch->keycode);
    } else {
        for (int s = 0; s < 4; s++) {
            ym_update_slot_freq(&ch->slot[s], ch->fnum, ch->block, ch->keycode);
        }
    }
}

static void ym_key_on(int ch_idx, int s_idx)
{
    ym_slot_t *s = &g_ym.ch[ch_idx].slot[s_idx];
    uint32_t bit = 1u << (ch_idx * 4 + s_idx);
    if (!s->key_on) {
        s->key_on   = 1u;
        s->phase    = 0u;
        s->ssg_inv  = (uint8_t)((s->ssg_eg & 0x0Cu) == 0x0Cu ? 1u : 0u);
        uint8_t ar_eff = s->ar ? (uint8_t)((s->ar << 1) + s->ksr) : 0u;
        if (ar_eff >= 62u) {
            s->eg_out   = 0;
            s->eg_state = (s->sl == 0u) ? EG_SUS : EG_DEC;
        } else {
            s->eg_state = EG_ATT;
        }
        g_ym.slot_mask |= bit;
    }
}

static void ym_key_off(int ch_idx, int s_idx)
{
    ym_slot_t *s = &g_ym.ch[ch_idx].slot[s_idx];
    if (s->key_on) {
        s->key_on = 0u;
        if (s->eg_state > EG_REL) {
            if (s->ssg_inv) {
                s->eg_out = (512 - s->eg_out) & 1023;
                s->ssg_inv = 0u;
            }
            s->eg_state = EG_REL;
        }
    }
}

/* ================= Hardware Timers & Register Writes ================= */
void gen_ym_sync_timers(int32_t m68k_cycles)
{
    if (m68k_cycles <= 0) return;

    /* Timer A (mode bit 0 = run, bit 2 = enable flag) */
    if (g_ym.mode & 0x01u) {
        g_ym.ta_cnt -= m68k_cycles;
        if (g_ym.ta_cnt <= 0) {
            int32_t period = (1024 - (int32_t)g_ym.ta_load) * 144;
            if (period < 144) period = 144;
            while (g_ym.ta_cnt <= 0) g_ym.ta_cnt += period;
            if (g_ym.mode & 0x04u) g_ym.status |= 0x01u;
            /* CSM mode (mode bits 7:6 == 10b): key-on CH3 slots on Timer A overflow */
            if ((g_ym.mode & 0xC0u) == 0x80u) {
                for (int s = 0; s < 4; s++) {
                    if (!g_ym.ch[2].slot[s].key_on) {
                        ym_key_on(2, s);
                        g_ym.ch[2].slot[s].key_on = 0u; /* Immediate auto-release after trigger */
                    }
                }
            }
        }
    }

    /* Timer B (mode bit 1 = run, bit 3 = enable flag) */
    if (g_ym.mode & 0x02u) {
        g_ym.tb_cnt -= m68k_cycles;
        if (g_ym.tb_cnt <= 0) {
            int32_t period = (256 - (int32_t)g_ym.tb_load) * 16 * 144;
            if (period < 2304) period = 2304;
            while (g_ym.tb_cnt <= 0) g_ym.tb_cnt += period;
            if (g_ym.mode & 0x08u) g_ym.status |= 0x02u;
        }
    }
}

uint8_t gen_ym_read_status(void)
{
    uint8_t st = g_ym.status & 0x03u;
    if ((int32_t)gen_m68k_cycles_now() < g_ym.busy_until) {
        st |= 0x80u;
    }
    return st;
}

static void ym_write_reg(uint32_t bank, uint8_t reg, uint8_t val)
{
    g_ym.regs[(bank << 8) | reg] = val;

    /* Global registers (bank 0, 0x20..0x2F) */
    if (bank == 0u && reg < 0x30u) {
        switch (reg) {
        case 0x22u: /* LFO */
            g_ym.lfo_en   = (val & 0x08u) ? 1u : 0u;
            g_ym.lfo_freq = val & 0x07u;
            if (!g_ym.lfo_en) {
                g_ym.lfo_am = 0u;
                g_ym.lfo_pm_idx = 0;
            }
            break;
        case 0x24u: /* Timer A MSB */
            g_ym.ta_load = (uint16_t)((g_ym.ta_load & 0x003u) | ((uint16_t)val << 2));
            break;
        case 0x25u: /* Timer A LSB */
            g_ym.ta_load = (uint16_t)((g_ym.ta_load & 0x3FCu) | (val & 0x03u));
            break;
        case 0x26u: /* Timer B */
            g_ym.tb_load = val;
            break;
        case 0x27u: { /* Timers & CH3 mode */
            uint8_t old_mode = g_ym.mode;
            g_ym.mode = val;
            if (val & 0x10u) g_ym.status &= (uint8_t)~0x01u; /* Reset TA flag */
            if (val & 0x20u) g_ym.status &= (uint8_t)~0x02u; /* Reset TB flag */
            if (!(old_mode & 0x01u) && (val & 0x01u)) {
                g_ym.ta_cnt = (1024 - (int32_t)g_ym.ta_load) * 144;
            }
            if (!(old_mode & 0x02u) && (val & 0x02u)) {
                g_ym.tb_cnt = (256 - (int32_t)g_ym.tb_load) * 16 * 144;
            }
            if ((old_mode ^ val) & 0xC0u) {
                ym_refresh_ch_freq(2);
            }
            break;
        }
        case 0x28u: { /* Key On / Off */
            uint8_t ch_low = val & 3u;
            if (ch_low == 3u) break;
            int ch_idx = (val & 4u) ? (int)(ch_low + 3u) : (int)ch_low;
            for (int s = 0; s < 4; s++) {
                if (val & (0x10u << s)) ym_key_on(ch_idx, s);
                else                    ym_key_off(ch_idx, s);
            }
            break;
        }
        case 0x2Au: /* DAC Data */
            g_ym.dac_val = (int16_t)(((int32_t)val - 128) << 5);
            break;
        case 0x2Bu: /* DAC Enable */
            g_ym.dac_en = (val & 0x80u) ? 1u : 0u;
            break;
        default:
            break;
        }
        return;
    }

    /* Operator registers (0x30..0x9F) */
    if (reg >= 0x30u && reg < 0xA0u) {
        uint8_t ch_low = reg & 3u;
        if (ch_low == 3u) return;
        int ch_idx = (int)(bank * 3u + ch_low);
        int s_idx  = (int)k_reg_slot[(reg >> 2) & 3u];
        ym_slot_t *s = &g_ym.ch[ch_idx].slot[s_idx];
        uint32_t bit = 1u << (ch_idx * 4 + s_idx);

        switch (reg & 0xF0u) {
        case 0x30u: /* DT1 / MUL */
            s->dt  = (val >> 4) & 7u;
            s->mul = val & 0x0Fu;
            ym_refresh_ch_freq(ch_idx);
            break;
        case 0x40u: /* TL */
            s->tl = (uint16_t)((val & 0x7Fu) << 3);
            break;
        case 0x50u: /* RS / AR */
            s->ksr_shift = (uint8_t)(3u - ((val >> 6) & 3u));
            s->ar = val & 0x1Fu;
            ym_refresh_ch_freq(ch_idx);
            break;
        case 0x60u: /* AM / D1R */
            s->am_on = (val & 0x80u) ? 1u : 0u;
            s->dr    = val & 0x1Fu;
            break;
        case 0x70u: /* D2R (SR) */
            s->sr = val & 0x1Fu;
            break;
        case 0x80u: /* D1L (SL) / RR */
            s->sl = (uint8_t)(val >> 4);
            s->rr = val & 0x0Fu;
            break;
        case 0x90u: /* SSG-EG */
            s->ssg_eg = val & 0x0Fu;
            if (s->ssg_eg & 0x08u) g_ym.ssg_mask |= bit;
            else                   g_ym.ssg_mask &= ~bit;
            break;
        default:
            break;
        }
        return;
    }

    /* Channel registers (0xA0..0xBF) */
    if (reg >= 0xA0u && reg < 0xC0u) {
        uint8_t ch_low = reg & 3u;
        if (ch_low == 3u) return;
        int ch_idx = (int)(bank * 3u + ch_low);
        ym_ch_t *ch = &g_ym.ch[ch_idx];

        switch (reg & 0xFCu) {
        case 0xA0u: { /* F-Num LSB (commits latched MSB!) */
            uint8_t msb = g_ym.regs[(bank << 8) | (reg + 4u)];
            ch->fnum    = (uint16_t)(((uint16_t)(msb & 7u) << 8) | val);
            ch->block   = (msb >> 3) & 7u;
            ch->keycode = ym_calc_keycode(ch->fnum, ch->block);
            ym_refresh_ch_freq(ch_idx);
            break;
        }
        case 0xA4u:
            /* Latched in regs[] until 0xA0..A2 write */
            break;
        case 0xA8u: { /* CH3 special slots F-Num LSB (bank 0 only) */
            if (bank == 0u) {
                /* 0xA8 -> slot 2 (S3), 0xA9 -> slot 0 (S1), 0xAA -> slot 1 (S2) */
                static const uint8_t k_ch3_map[3] = { 2u, 0u, 1u };
                uint8_t idx = k_ch3_map[ch_low];
                uint8_t msb = g_ym.regs[reg + 4u];
                g_ym.ch3_fnum[idx]    = (uint16_t)(((uint16_t)(msb & 7u) << 8) | val);
                g_ym.ch3_block[idx]   = (msb >> 3) & 7u;
                g_ym.ch3_keycode[idx] = ym_calc_keycode(g_ym.ch3_fnum[idx], g_ym.ch3_block[idx]);
                ym_refresh_ch_freq(2);
            }
            break;
        }
        case 0xACu:
            /* Latched in regs[] until 0xA8..AA write */
            break;
        case 0xB0u: /* FB / Algo */
            ch->algo = val & 7u;
            ch->fb   = (val >> 3) & 7u;
            break;
        case 0xB4u: /* Pan / AMS / PMS */
            ch->pan = val & 0xC0u;
            ch->ams = k_ams_shift[(val >> 4) & 3u];
            ch->pms = val & 7u;
            break;
        default:
            break;
        }
    }
}

void gen_ym_write(uint32_t port, uint8_t val)
{
    uint32_t bank = (port >> 1) & 1u;
    if ((port & 1u) == 0u) {
        g_ym.addr_latch[bank] = val;
        return;
    }

    /* Catch up FM/DAC stream before mutating state (skipped when muted!) */
    if (!g_gen.muted) {
        gen_ym_catchup(gen_m68k_cycles_now());
    }

    ym_write_reg(bank, g_ym.addr_latch[bank], val);
    g_ym.busy_until = (int32_t)gen_m68k_cycles_now() + 32;
}

/* ================= ITCM Core FM Synthesis Engine ================= */
static inline int32_t ym_op_eval(uint32_t phase_10, int32_t atten_10)
{
    if (atten_10 >= 832) return 0;
    if (atten_10 < 0) atten_10 = 0;
    uint32_t q = phase_10 & 0xFFu;
    if (phase_10 & 0x100u) q ^= 0xFFu;
    uint32_t log_val = (uint32_t)s_sin_tab[q] + ((uint32_t)atten_10 << 2);
    uint32_t shift   = log_val >> 8;
    if (shift >= 13u) return 0;
    int32_t amp = (int32_t)(((uint32_t)s_pow_tab[log_val & 0xFFu] << 1) >> shift);
    return (phase_10 & 0x200u) ? -amp : amp;
}

static inline void ym_step_eg_slot(ym_slot_t *s, uint16_t eg_cnt, uint32_t bit)
{
    uint8_t state = s->eg_state;
    if (state == EG_OFF) return;

    uint8_t raw_rate = 0u;
    if (state == EG_ATT)      raw_rate = s->ar;
    else if (state == EG_DEC) raw_rate = s->dr;
    else if (state == EG_SUS) raw_rate = s->sr;
    else                      raw_rate = (uint8_t)((s->rr << 1) | 1u);

    uint8_t rate = 0u;
    if (raw_rate != 0u) {
        rate = (uint8_t)((raw_rate << 1) + s->ksr);
        if (rate > 63u) rate = 63u;
    }

    uint8_t sh = k_eg_shift[rate];
    if ((eg_cnt & ((1u << sh) - 1u)) != 0u) return;

    uint32_t inc = k_eg_inc[k_eg_row[rate]][(eg_cnt >> sh) & 7u];

    if (state == EG_ATT) {
        if (rate >= 62u) {
            s->eg_out = 0;
        } else {
            s->eg_out += (int32_t)((~s->eg_out * (int32_t)inc) >> 4);
        }
        if (s->eg_out <= 0) {
            s->eg_out   = 0;
            s->eg_state = (s->sl == 0u) ? EG_SUS : EG_DEC;
        }
    } else {
        if ((s->ssg_eg & 0x08u) && state >= EG_SUS) {
            inc <<= 2; /* SSG-EG decays 4x faster */
        }
        s->eg_out += (int32_t)inc;
        if (state == EG_DEC && s->eg_out >= (int32_t)k_sl_tab[s->sl]) {
            s->eg_state = EG_SUS;
        }
        if ((s->ssg_eg & 0x08u) && state >= EG_SUS && s->eg_out >= 512) {
            if (s->ssg_eg & 0x01u) {
                /* Hold mode */
                if (s->ssg_eg & 0x02u) s->ssg_inv ^= 1u;
                s->eg_out = s->ssg_inv ? 0 : 1023;
            } else {
                /* Repeat mode */
                if (s->ssg_eg & 0x02u) s->ssg_inv ^= 1u;
                s->eg_out = 0;
                if (s->ar != 0u) {
                    s->eg_state = EG_ATT;
                } else {
                    s->eg_state = (s->sl == 0u) ? EG_SUS : EG_DEC;
                }
            }
        } else if (s->eg_out >= 1023) {
            s->eg_out = 1023;
            if (state == EG_REL) {
                s->eg_state = EG_OFF;
                g_ym.slot_mask &= ~bit;
            }
        }
    }
}

/* Tight ITCM YM2612 renderer (0 stack buffer, skips silent channels via slot_mask!) */
static GEN_ITCM void ym_render_span(int16_t *dst, uint32_t count)
{
    if (count == 0u) return;

    int32_t dac_base = 0;
    if (g_ym.dac_en && (g_ym.ch[5].pan & 0xC0u)) {
        dac_base = (g_ym.dac_val * 3 + g_ym.dac_prev) >> 2;
        g_ym.dac_prev = g_ym.dac_val;
        if ((g_ym.ch[5].pan & 0xC0u) != 0xC0u) dac_base >>= 1;
    }

    const uint32_t active_mask = g_ym.slot_mask;
    if (active_mask == 0u) {
        int32_t v = dac_base;
        if (v > 32767) v = 32767;
        else if (v < -32768) v = -32768;
        int16_t s = (int16_t)v;
        for (uint32_t i = 0; i < count; i++) dst[i] = s;
        return;
    }

    const uint32_t lfo_period = k_lfo_period[g_ym.lfo_freq & 7u];
    const bool lfo_en = g_ym.lfo_en != 0u;
    const bool ch6_fm = !g_ym.dac_en;

    uint8_t live_chs[6];
    int n_live = 0;
    for (int c = 0; c < 6; c++) {
        if (c == 5 && !ch6_fm) continue;
        if ((active_mask & (0xFu << (c * 4))) != 0u) {
            live_chs[n_live++] = (uint8_t)c;
        }
    }

    for (uint32_t i = 0; i < count; i++) {
        /* Step LFO */
        if (lfo_en) {
            if (++g_ym.lfo_cnt >= lfo_period) {
                g_ym.lfo_cnt = 0u;
                g_ym.lfo_step = (g_ym.lfo_step + 1u) & 127u;
                uint32_t s = g_ym.lfo_step;
                g_ym.lfo_am = (uint8_t)((s < 64u) ? (s << 1) : ((127u - s) << 1));
                g_ym.lfo_pm_idx = (int8_t)(s >> 2); /* 0..31 */
            }
        }

        /* Step global EG prescaler (divide by 3) */
        bool eg_tick = false;
        if (++g_ym.eg_sub >= 3u) {
            g_ym.eg_sub = 0u;
            g_ym.eg_cnt = (uint16_t)((g_ym.eg_cnt + 1u) & 4095u);
            if (g_ym.eg_cnt == 0u) g_ym.eg_cnt = 1u;
            eg_tick = true;
        }

        int32_t sum = dac_base;
        for (int k = 0; k < n_live; k++) {
            int c = live_chs[k];
            ym_ch_t *ch = &g_ym.ch[c];

            /* Update EG even if channel is panned off (preserves envelope timing!) */
            if (eg_tick) {
                uint32_t base_bit = 1u << (c * 4);
                ym_step_eg_slot(&ch->slot[0], g_ym.eg_cnt, base_bit);
                ym_step_eg_slot(&ch->slot[1], g_ym.eg_cnt, base_bit << 1);
                ym_step_eg_slot(&ch->slot[2], g_ym.eg_cnt, base_bit << 2);
                ym_step_eg_slot(&ch->slot[3], g_ym.eg_cnt, base_bit << 3);
            }

            /* Compute LFO PM delta for this channel if active */
            int32_t pm_delta = 0;
            if (lfo_en && ch->pms != 0u) {
                int row = (int)(ch->pms - 1u) * 8 + (int)((ch->fnum >> 8) & 7u);
                int idx = g_ym.lfo_pm_idx;
                int q = idx & 7;
                int8_t d = s_lfo_pm_tab[row][(idx & 8) ? (7 - q) : q];
                pm_delta = (idx & 16) ? -(int32_t)d : (int32_t)d;
                pm_delta = (pm_delta << ch->block) >> 1;
            }

            /* Advance 4 operator phases */
            uint32_t p0 = ch->slot[0].phase; ch->slot[0].phase = (p0 + ch->slot[0].incr + (uint32_t)pm_delta) & 0xFFFFFu;
            uint32_t p1 = ch->slot[1].phase; ch->slot[1].phase = (p1 + ch->slot[1].incr + (uint32_t)pm_delta) & 0xFFFFFu;
            uint32_t p2 = ch->slot[2].phase; ch->slot[2].phase = (p2 + ch->slot[2].incr + (uint32_t)pm_delta) & 0xFFFFFu;
            uint32_t p3 = ch->slot[3].phase; ch->slot[3].phase = (p3 + ch->slot[3].incr + (uint32_t)pm_delta) & 0xFFFFFu;

            /* Proper L/R panning: pan == 0x00 is SILENT! */
            uint8_t pan = ch->pan & 0xC0u;
            if (pan == 0u) continue;

            uint32_t am_base = (lfo_en && ch->ams < 8u) ? ((uint32_t)g_ym.lfo_am >> ch->ams) : 0u;

            /* Compute effective attenuation per slot (including SSG inversion & AM) */
            int32_t a0 = (ch->slot[0].ssg_inv ? ((512 - ch->slot[0].eg_out) & 1023) : ch->slot[0].eg_out)
                       + ch->slot[0].tl + (ch->slot[0].am_on ? (int32_t)am_base : 0);
            int32_t a1 = (ch->slot[1].ssg_inv ? ((512 - ch->slot[1].eg_out) & 1023) : ch->slot[1].eg_out)
                       + ch->slot[1].tl + (ch->slot[1].am_on ? (int32_t)am_base : 0);
            int32_t a2 = (ch->slot[2].ssg_inv ? ((512 - ch->slot[2].eg_out) & 1023) : ch->slot[2].eg_out)
                       + ch->slot[2].tl + (ch->slot[2].am_on ? (int32_t)am_base : 0);
            int32_t a3 = (ch->slot[3].ssg_inv ? ((512 - ch->slot[3].eg_out) & 1023) : ch->slot[3].eg_out)
                       + ch->slot[3].tl + (ch->slot[3].am_on ? (int32_t)am_base : 0);

            /* OP1 self-feedback */
            int32_t fb_mod = ch->fb ? ((ch->op1_out[0] + ch->op1_out[1]) >> (10u - ch->fb)) : 0;
            int32_t o0 = ym_op_eval((p0 >> 10) + (uint32_t)fb_mod, a0);
            ch->op1_out[1] = ch->op1_out[0];
            ch->op1_out[0] = o0;

            int32_t o1, o2, o3, ch_out;
            int32_t mem = ch->mem_val;

            switch (ch->algo) {
            case 0u: /* S1 -> S2 -> S3 -> S4 */
                o1 = ym_op_eval((p1 >> 10) + (uint32_t)(o0 >> 1), a1);
                o2 = ym_op_eval((p2 >> 10) + (uint32_t)(mem >> 1), a2);
                ch->mem_val = o1;
                o3 = ym_op_eval((p3 >> 10) + (uint32_t)(o2 >> 1), a3);
                ch_out = o3;
                break;
            case 1u: /* (S1 + S2) -> S3 -> S4 */
                o1 = ym_op_eval((p1 >> 10), a1);
                o2 = ym_op_eval((p2 >> 10) + (uint32_t)(mem >> 1), a2);
                ch->mem_val = o0 + o1;
                o3 = ym_op_eval((p3 >> 10) + (uint32_t)(o2 >> 1), a3);
                ch_out = o3;
                break;
            case 2u: /* (S1 + (S2 -> S3)) -> S4 */
                o1 = ym_op_eval((p1 >> 10), a1);
                o2 = ym_op_eval((p2 >> 10) + (uint32_t)(mem >> 1), a2);
                ch->mem_val = o1;
                o3 = ym_op_eval((p3 >> 10) + (uint32_t)((o0 + o2) >> 1), a3);
                ch_out = o3;
                break;
            case 3u: /* ((S1 -> S2) + S3) -> S4 */
                o1 = ym_op_eval((p1 >> 10) + (uint32_t)(o0 >> 1), a1);
                o2 = ym_op_eval((p2 >> 10), a2);
                o3 = ym_op_eval((p3 >> 10) + (uint32_t)((mem + o2) >> 1), a3);
                ch->mem_val = o1;
                ch_out = o3;
                break;
            case 4u: /* (S1 -> S2) + (S3 -> S4) */
                o1 = ym_op_eval((p1 >> 10) + (uint32_t)(o0 >> 1), a1);
                o2 = ym_op_eval((p2 >> 10), a2);
                o3 = ym_op_eval((p3 >> 10) + (uint32_t)(o2 >> 1), a3);
                ch_out = o1 + o3;
                break;
            case 5u: /* S1 -> (S2 + S3 + S4) */
                o1 = ym_op_eval((p1 >> 10) + (uint32_t)(mem >> 1), a1);
                o2 = ym_op_eval((p2 >> 10) + (uint32_t)(o0 >> 1), a2);
                o3 = ym_op_eval((p3 >> 10) + (uint32_t)(o0 >> 1), a3);
                ch->mem_val = o0;
                ch_out = o1 + o2 + o3;
                break;
            case 6u: /* (S1 -> S2) + S3 + S4 */
                o1 = ym_op_eval((p1 >> 10) + (uint32_t)(o0 >> 1), a1);
                o2 = ym_op_eval((p2 >> 10), a2);
                o3 = ym_op_eval((p3 >> 10), a3);
                ch_out = o1 + o2 + o3;
                break;
            default: /* 7: S1 + S2 + S3 + S4 */
                o1 = ym_op_eval((p1 >> 10), a1);
                o2 = ym_op_eval((p2 >> 10), a2);
                o3 = ym_op_eval((p3 >> 10), a3);
                ch_out = o0 + o1 + o2 + o3;
                break;
            }

            /* 9-bit YM2612 DAC ladder truncation + mono pan weight */
            ch_out = (ch_out / 32) * 32;
            if (pan != 0xC0u) ch_out >>= 1;
            sum += ch_out;
        }

        int32_t v = sum;
        if (v > 32767) v = 32767;
        else if (v < -32768) v = -32768;
        dst[i] = (int16_t)v;
    }
}

void gen_ym_catchup(uint32_t m68k_cyc_in_frame)
{
    if (g_gen.muted || g_gen.aud_frame_len == 0u) return;
    uint32_t target = (uint32_t)(((uint64_t)m68k_cyc_in_frame << 16) / g_gen.aud_cyc_per_smp);
    if (target > g_gen.aud_frame_len) target = g_gen.aud_frame_len;
    if (target > g_gen.aud_ym_pos) {
        ym_render_span(&g_gen_aud_ym[g_gen.aud_ym_pos], target - g_gen.aud_ym_pos);
        g_gen.aud_ym_pos = target;
    }
}

void gen_ym_finish_frame(int16_t *out, uint32_t total_samples)
{
    if (total_samples > 1088u) total_samples = 1088u;
    if (g_gen.muted) {
        memset(out, 0, total_samples * sizeof(int16_t));
        g_gen.aud_ym_pos = total_samples;
        return;
    }
    if (total_samples > g_gen.aud_ym_pos) {
        ym_render_span(&g_gen_aud_ym[g_gen.aud_ym_pos], total_samples - g_gen.aud_ym_pos);
        g_gen.aud_ym_pos = total_samples;
    }
    if (out != g_gen_aud_ym) {
        memcpy(out, g_gen_aud_ym, total_samples * sizeof(int16_t));
    }
}

void gen_ym_reset(void)
{
    gen_ym_init_tables();
    memset(&g_ym, 0, sizeof(g_ym));
    g_ym.eg_cnt = 1u;
    for (int c = 0; c < 6; c++) {
        g_ym.ch[c].pan = 0xC0u; /* L + R enabled by default */
        g_ym.ch[c].ams = 8u;
        for (int s = 0; s < 4; s++) {
            g_ym.ch[c].slot[s].eg_out    = 1023;
            g_ym.ch[c].slot[s].eg_state  = EG_OFF;
            g_ym.ch[c].slot[s].ksr_shift = 3u;
            g_ym.ch[c].slot[s].tl        = 127u << 3;
        }
    }
    g_ym.ta_cnt = 1024 * 144;
    g_ym.tb_cnt = 256 * 16 * 144;
}

void gen_ym_post_load(void)
{
    gen_ym_init_tables();
    /* Rebuild slot_mask & ssg_mask from serialized slot states */
    uint32_t sm = 0u, gm = 0u;
    for (int c = 0; c < 6; c++) {
        ym_refresh_ch_freq(c);
        for (int s = 0; s < 4; s++) {
            uint32_t bit = 1u << (c * 4 + s);
            if (g_ym.ch[c].slot[s].eg_state != EG_OFF) sm |= bit;
            if (g_ym.ch[c].slot[s].ssg_eg & 0x08u)     gm |= bit;
        }
    }
    g_ym.slot_mask = sm;
    g_ym.ssg_mask  = gm;
}
