#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t seconds, minutes, hours;
    uint32_t day, month, year, weekday;
    int32_t  mode, tp_mode;
    uint32_t reg[2];
    uint32_t command;
    uint32_t count, tp_count, interval;
    uint32_t one_second;
    uint8_t  tp, prev_clk, prev_stb, pad;
} mvs_upd4990a_t;

void    mvs_upd4990a_init(uint32_t ticks_per_sec,
                          uint32_t year, uint32_t month, uint32_t day, uint32_t weekday,
                          uint32_t hour, uint32_t min, uint32_t sec);
void    mvs_upd4990a_tick(uint32_t delta_ticks);
void    mvs_upd4990a_write(uint8_t clk, uint8_t stb, uint8_t data);
uint8_t mvs_upd4990a_read(void);

void    mvs_upd4990a_get_state(mvs_upd4990a_t *out);
void    mvs_upd4990a_set_state(const mvs_upd4990a_t *in);

#ifdef __cplusplus
}
#endif
