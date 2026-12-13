/*
 * NEC uPD4990A Serial Real-Time Clock / Calendar for Neo Geo MVS
 * (Clean lean port of FBNeo neo_upd4990a.cpp; <80 B DTCM, zero libc/time.h dependency)
 */

#include <string.h>
#include "mvs_upd4990a.h"

#ifdef TARGET_GNW
#define RTC_DTCM_VAR __attribute__((section(".dtcm_mvs")))
#else
#define RTC_DTCM_VAR
#endif

static mvs_upd4990a_t rtc RTC_DTCM_VAR;

void mvs_upd4990a_init(uint32_t ticks_per_sec,
                       uint32_t year, uint32_t month, uint32_t day, uint32_t weekday,
                       uint32_t hour, uint32_t min, uint32_t sec)
{
    memset(&rtc, 0, sizeof(rtc));
    rtc.one_second = ticks_per_sec ? ticks_per_sec : 12000000u;
    rtc.interval   = rtc.one_second / 64u;
    rtc.year       = year % 100u;
    rtc.month      = (month >= 1u && month <= 12u) ? month : 1u;
    rtc.day        = (day >= 1u && day <= 31u) ? day : 1u;
    rtc.weekday    = weekday % 7u;
    rtc.hours      = hour % 24u;
    rtc.minutes    = min % 60u;
    rtc.seconds    = sec % 60u;
}

void mvs_upd4990a_tick(uint32_t delta_ticks)
{
    if (!delta_ticks || !rtc.one_second) return;

    if (rtc.tp_mode != 2) {
        rtc.tp_count += delta_ticks;
        if (rtc.tp_mode == 1) {
            if (rtc.tp_count >= rtc.interval) {
                rtc.tp_mode = 0;
                rtc.tp_count %= rtc.interval;
                rtc.tp = (rtc.tp_count >= (rtc.interval >> 1)) ? 1u : 0u;
            }
        } else {
            if (rtc.tp_count >= rtc.interval) {
                rtc.tp_count %= rtc.interval;
            }
            rtc.tp = (rtc.tp_count >= (rtc.interval >> 1)) ? 1u : 0u;
        }
    }

    rtc.count += delta_ticks;
    while (rtc.count >= rtc.one_second) {
        rtc.count -= rtc.one_second;
        if (++rtc.seconds >= 60u) {
            rtc.seconds = 0;
            if (++rtc.minutes >= 60u) {
                rtc.minutes = 0;
                if (++rtc.hours >= 24u) {
                    rtc.hours = 0;
                    if (++rtc.weekday >= 7u) rtc.weekday = 0;
                    static const uint8_t month_days[13] = {
                        0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
                    };
                    uint32_t mlen = month_days[rtc.month <= 12u ? rtc.month : 1u];
                    if (rtc.month == 2u && (rtc.year & 3u) == 0u) mlen = 29u;
                    if (++rtc.day > mlen) {
                        rtc.day = 1;
                        if (++rtc.month > 12u) {
                            rtc.month = 1;
                            if (++rtc.year >= 100u) rtc.year = 0;
                        }
                    }
                }
            }
        }
    }
}

void mvs_upd4990a_write(uint8_t clk, uint8_t stb, uint8_t data)
{
    clk  = clk  ? 1u : 0u;
    stb  = stb  ? 1u : 0u;
    data = data ? 1u : 0u;

    if (stb && !rtc.prev_stb) {
        static const uint32_t tp_hz[4]  = { 64u, 256u, 2048u, 4096u };
        static const uint32_t tp_sec[4] = { 1u, 10u, 30u, 60u };

        switch (rtc.command & 0x0fu) {
        case 0x00: /* Register hold */
            rtc.mode     = 0;
            rtc.tp_mode  = 0;
            rtc.interval = rtc.one_second / 64u;
            rtc.tp_count %= rtc.interval;
            break;
        case 0x01: /* Register shift */
            rtc.mode = 1;
            break;
        case 0x02: /* Time set & counter hold */
            rtc.mode    = 2;
            rtc.seconds = ((rtc.reg[0] >>  0) & 0x0fu) + ((rtc.reg[0] >>  4) & 0x0fu) * 10u;
            rtc.minutes = ((rtc.reg[0] >>  8) & 0x0fu) + ((rtc.reg[0] >> 12) & 0x0fu) * 10u;
            rtc.hours   = ((rtc.reg[0] >> 16) & 0x0fu) + ((rtc.reg[0] >> 20) & 0x0fu) * 10u;
            rtc.day     = ((rtc.reg[0] >> 24) & 0x0fu) + ((rtc.reg[0] >> 28) & 0x0fu) * 10u;
            rtc.weekday = ((rtc.reg[1] >>  0) & 0x0fu);
            rtc.month   = ((rtc.reg[1] >>  4) & 0x0fu);
            rtc.year    = ((rtc.reg[1] >>  8) & 0x0fu) + ((rtc.reg[1] >> 12) & 0x0fu) * 10u;
            if (rtc.month < 1u || rtc.month > 12u) rtc.month = 1u;
            if (rtc.day < 1u || rtc.day > 31u)     rtc.day = 1u;
            break;
        case 0x03: /* Time read (load BCD shift register) */
            rtc.mode   = 0;
            rtc.reg[0] = ((rtc.seconds % 10u) <<  0) | ((rtc.seconds / 10u) <<  4)
                       | ((rtc.minutes % 10u) <<  8) | ((rtc.minutes / 10u) << 12)
                       | ((rtc.hours   % 10u) << 16) | ((rtc.hours   / 10u) << 20)
                       | ((rtc.day     % 10u) << 24) | ((rtc.day     / 10u) << 28);
            rtc.reg[1] = ((rtc.weekday & 0x0fu) << 0)
                       | ((rtc.month   & 0x0fu) << 4)
                       | ((rtc.year % 10u) <<  8) | ((rtc.year / 10u) << 12);
            break;
        case 0x04: case 0x05: case 0x06: case 0x07:
            rtc.tp_mode  = 0;
            rtc.interval = rtc.one_second / tp_hz[rtc.command & 3u];
            if (rtc.interval == 0) rtc.interval = 1u;
            rtc.tp_count %= rtc.interval;
            break;
        case 0x08: case 0x09: case 0x0a: case 0x0b:
            rtc.tp_mode  = 0;
            rtc.interval = tp_sec[rtc.command & 3u] * rtc.one_second;
            rtc.tp_count = 0;
            break;
        case 0x0c: /* Interval reset */
            rtc.tp_mode = 1;
            rtc.tp      = 1;
            break;
        case 0x0d: /* Interval start */
            rtc.tp_mode = 0;
            break;
        case 0x0e: /* Interval stop */
            rtc.tp_mode = 2;
            break;
        default:
            break;
        }
    }

    if (!stb && clk && !rtc.prev_clk) {
        if (rtc.mode == 1) {
            rtc.reg[0] >>= 1;
            if (rtc.reg[1] & 1u) rtc.reg[0] |= (1u << 31);
            rtc.reg[1] = (rtc.reg[1] >> 1) & 0x7fffu;
            if (rtc.command & 1u) rtc.reg[1] |= (1u << 15);
        }
        rtc.command = (rtc.command >> 1) & 7u;
        if (data) rtc.command |= 8u;
    }

    rtc.prev_clk = clk;
    rtc.prev_stb = stb;
}

uint8_t mvs_upd4990a_read(void)
{
    uint8_t out_bit;
    if (rtc.mode == 0) {
        out_bit = (rtc.count >= (rtc.one_second >> 1)) ? 1u : 0u;
    } else {
        out_bit = (uint8_t)(rtc.reg[0] & 1u);
    }
    return (uint8_t)((out_bit << 1) | rtc.tp);
}

void mvs_upd4990a_get_state(mvs_upd4990a_t *out) { *out = rtc; }
void mvs_upd4990a_set_state(const mvs_upd4990a_t *in) { rtc = *in; }
