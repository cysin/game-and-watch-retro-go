#include <stdio.h>
#include <stdbool.h>

#include <stm32h7xx_hal.h>

#include "bq24072.h"
#include "main.h"
#include "utils.h"

#define BQ24072_POLL_INTERVAL_S 10u
#define BQ24072_ADC_TIMEOUT_S    2u

/*
 * Calibrated 16-bit ADC1_INP4 (PC4) -> Li-Ion SOC lookup table derived directly from
 * Nintendo's stock Zelda Game & Watch firmware (int.bin @ 0x0800319a..0x080031da):
 *   Discharging (PE7=HIGH): 10661 (cutoff), 10693 (low), 11445 (1->2), 11727 (2->3), 12166 (3->full)
 *   Charging    (PE7=LOW):  10850,          10881,       11633,        11916,        12355  (+189 IR rise)
 */
#define BQ24072_CHARGE_OFFSET_ADC 189u

typedef struct {
    uint16_t adc;
    uint8_t  pct;
} batt_curve_pt_t;

static const batt_curve_pt_t k_liion_curve[] = {
    { 10661u,   0u }, /* Stock Zelda Level 0 cutoff (~3.50 V) */
    { 10693u,   5u }, /* Stock Zelda Level 1 critical low */
    { 11100u,  15u }, /* Lower knee */
    { 11445u,  25u }, /* Stock Zelda Level 2 (1->2 bars, ~3.75 V) */
    { 11727u,  50u }, /* Stock Zelda Level 3 (2->3 bars, ~3.85 V plateau mid) */
    { 11960u,  70u }, /* Upper plateau */
    { 12166u,  85u }, /* Stock Zelda Level 4 (3->full bars, ~3.99 V) */
    { 12520u, 100u }, /* Full charge OCV (~4.12 V; charging = 12709) */
};

typedef enum {
    BQ24072_PIN_CHG,
    BQ24072_PIN_PGOOD,
    BQ24072_PIN_COUNT
} bq24072_pin_t;

// PE7 - CHG (active low)
// PE8 - CE
// PA2 - PGOOD (active low)
// PC4 - Battery voltage divider (ADC1_INP4)

static const struct {
    uint32_t      pin;
    GPIO_TypeDef *bank;
} bq_pins[BQ24072_PIN_COUNT] = {
    [BQ24072_PIN_CHG]   = { .pin = GPIO_PIN_7, .bank = GPIOE },
    [BQ24072_PIN_PGOOD] = { .pin = GPIO_PIN_2, .bank = GPIOA },
};

extern ADC_HandleTypeDef hadc1;

static struct {
    volatile uint16_t raw_value;
    uint32_t          ema_x16;        /* 4-bit fixed-point EMA on raw 16-bit ADC */
    bool              ema_seeded;
    volatile bool     charging;
    volatile bool     power_good;
    struct {
        int             percent;
        bq24072_state_t state;
        bool            valid;
    } last;
} bq24072_data;

static uint32_t          bq24072_last_poll_s    = 0;
static uint32_t          bq24072_busy_start_s   = 0;
static volatile uint32_t bq24072_poll_count     = 0;
static volatile bool     bq24072_adc_busy       = false;
static volatile bool     bq24072_adc_done       = false;
static volatile bool     bq24072_poll_requested = false;
static volatile uint8_t  bq24072_inhibit_depth  = 0;
static bool              bq24072_initialized    = false;

static int bq24072_adc_to_percent(uint16_t adc, bool charging)
{
    if (charging) {
        adc = (adc > BQ24072_CHARGE_OFFSET_ADC) ? (uint16_t)(adc - BQ24072_CHARGE_OFFSET_ADC) : 0u;
    }
    const size_t n = sizeof(k_liion_curve) / sizeof(k_liion_curve[0]);
    if (adc <= k_liion_curve[0].adc) {
        return 0;
    }
    if (adc >= k_liion_curve[n - 1].adc) {
        return 100;
    }
    for (size_t i = 0; i + 1 < n; i++) {
        uint16_t a0 = k_liion_curve[i].adc;
        uint16_t a1 = k_liion_curve[i + 1].adc;
        if (adc <= a1) {
            uint32_t p0 = k_liion_curve[i].pct;
            uint32_t p1 = k_liion_curve[i + 1].pct;
            return (int)(p0 + ((uint32_t)(adc - a0) * (p1 - p0) + (uint32_t)(a1 - a0) / 2u) / (uint32_t)(a1 - a0));
        }
    }
    return 100;
}

static void bq24072_update_ema(uint16_t raw)
{
    if (raw == 0u) {
        return;
    }
    if (!bq24072_data.ema_seeded) {
        bq24072_data.ema_x16 = (uint32_t)raw << 4;
        bq24072_data.ema_seeded = true;
    } else {
        /* alpha = 2/16 = 1/8 (~80s smoothing window at 10s polls, fast enough to track discharge) */
        int32_t cur = (int32_t)(bq24072_data.ema_x16 >> 4);
        int32_t diff = (int32_t)raw - cur;
        int32_t next = (int32_t)bq24072_data.ema_x16 + diff * 2;
        if (next < 0) next = 0;
        bq24072_data.ema_x16 = (uint32_t)next;
    }
}

static void bq24072_finish_adc_thread(bool timed_out)
{
    /*
     * Match stock Zelda firmware: keep ADC1 enabled (ADEN=1) and ADC12 AHB1 clock enabled
     * across polls so calibration/analog state is never disturbed by repeated ADDIS/clock-gate.
     * Gate ADC12 only in CSleep (AHB1LPENR) between polls. Abort via HAL_ADC_Stop_IT only on timeout.
     */
    if (timed_out) {
        HAL_ADC_Stop_IT(&hadc1);
    }
    RCC->AHB1LPENR &= ~RCC_AHB1LPENR_ADC12LPEN;
    if (!timed_out) {
        bq24072_update_ema(bq24072_data.raw_value);
    }
    bq24072_adc_done = false;
    bq24072_adc_busy = false;
}

void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *hadc)
{
    /*
     * NEVER disable ADC12 clock or call blocking HAL_ADC_Stop_IT() here!
     * HAL_ADC_IRQHandler() clears ADC_FLAG_EOC | ADC_FLAG_EOS AFTER this callback returns.
     */
    bq24072_data.raw_value = (uint16_t)HAL_ADC_GetValue(hadc);
    bq24072_poll_count++;
    bq24072_adc_done = true;
}

int32_t bq24072_init(void)
{
    bq24072_handle_power_good();
    bq24072_handle_charging();
    bq24072_last_poll_s = uptime_get();
    bq24072_initialized = true;

    /* Take initial calibrated 64x-oversampled reading (~6.6 ms) */
    bq24072_poll();
    uint32_t t0 = HAL_GetTick();
    while (bq24072_adc_busy && !bq24072_adc_done && (HAL_GetTick() - t0) < 30u) {
        __NOP();
    }
    if (bq24072_adc_done || bq24072_adc_busy) {
        bq24072_finish_adc_thread(!bq24072_adc_done);
    }

    return 0;
}

void bq24072_handle_power_good(void)
{
    bool pg = (HAL_GPIO_ReadPin(bq_pins[BQ24072_PIN_PGOOD].bank, bq_pins[BQ24072_PIN_PGOOD].pin) == GPIO_PIN_RESET);
    if (pg != bq24072_data.power_good) {
        bq24072_data.power_good = pg;
        bq24072_poll_requested = true;
    }
}

void bq24072_handle_charging(void)
{
    bool chg = (HAL_GPIO_ReadPin(bq_pins[BQ24072_PIN_CHG].bank, bq_pins[BQ24072_PIN_CHG].pin) == GPIO_PIN_RESET);
    if (chg != bq24072_data.charging) {
        bq24072_data.charging = chg;
        bq24072_poll_requested = true;
    }
}

bq24072_state_t bq24072_get_state(void)
{
    if (bq24072_data.power_good) {
        return bq24072_data.charging ? BQ24072_STATE_CHARGING : BQ24072_STATE_FULL;
    }
    return bq24072_data.charging ? BQ24072_STATE_MISSING : BQ24072_STATE_DISCHARGING;
}

uint16_t bq24072_get_raw_adc(void)
{
    return bq24072_data.raw_value;
}

uint16_t bq24072_get_ema_adc(void)
{
    return bq24072_data.ema_seeded ? (uint16_t)(bq24072_data.ema_x16 >> 4) : bq24072_data.raw_value;
}

uint32_t bq24072_get_millivolts(void)
{
    uint32_t adc = bq24072_get_ema_adc();
    /* PC4 pin voltage in mV (VDDA = 1800 mV, 16-bit full-scale = 65535) */
    return (adc * 1800UL + 32767UL) / 65535UL;
}

uint32_t bq24072_get_poll_count(void)
{
    return bq24072_poll_count;
}

int bq24072_get_percent(void)
{
    bq24072_state_t st = bq24072_get_state();
    if (st == BQ24072_STATE_MISSING) {
        return 0;
    }
    if (st == BQ24072_STATE_FULL) {
        return 100;
    }
    if (bq24072_data.raw_value == 0u) {
        return 0;
    }
    return bq24072_adc_to_percent(bq24072_data.raw_value, st == BQ24072_STATE_CHARGING);
}

int bq24072_get_percent_filtered(void)
{
    bq24072_state_t state = bq24072_get_state();

    if (state == BQ24072_STATE_MISSING) {
        bq24072_data.last.state = state;
        bq24072_data.last.percent = 0;
        bq24072_data.last.valid = true;
        return 0;
    }
    if (state == BQ24072_STATE_FULL) {
        bq24072_data.last.state = state;
        bq24072_data.last.percent = 100;
        bq24072_data.last.valid = true;
        return 100;
    }

    uint16_t ema = bq24072_get_ema_adc();
    if (ema == 0u) {
        return 0;
    }

    int percent = bq24072_adc_to_percent(ema, state == BQ24072_STATE_CHARGING);

    if (!bq24072_data.last.valid || state != bq24072_data.last.state) {
        bq24072_data.last.state = state;
        bq24072_data.last.percent = percent;
        bq24072_data.last.valid = true;
        return percent;
    }

    if (state == BQ24072_STATE_DISCHARGING) {
        /* Stock Zelda behavior (0x080033a4): never bounce upward while discharging */
        if (percent < bq24072_data.last.percent) {
            bq24072_data.last.percent = percent;
        }
        return bq24072_data.last.percent;
    }

    /* Charging: smooth +/-2% hysteresis deadband so percentage rises cleanly */
    int delta = percent - bq24072_data.last.percent;
    if (delta >= 2 || delta <= -2 || percent == 0 || percent == 100) {
        bq24072_data.last.percent = percent;
    }
    return bq24072_data.last.percent;
}

void bq24072_set_inhibit(bool inhibit)
{
    if (inhibit) {
        if (bq24072_inhibit_depth < 255u) {
            bq24072_inhibit_depth++;
        }
    } else if (bq24072_inhibit_depth > 0u) {
        bq24072_inhibit_depth--;
    }
}

void bq24072_request_poll(void)
{
    bq24072_poll_requested = true;
}

void bq24072_poll(void)
{
    if (bq24072_adc_busy) {
        return;
    }
    /* Defensively refresh charger GPIOs on every poll in case an EXTI edge was missed */
    bq24072_data.power_good = (HAL_GPIO_ReadPin(bq_pins[BQ24072_PIN_PGOOD].bank, bq_pins[BQ24072_PIN_PGOOD].pin) == GPIO_PIN_RESET);
    bq24072_data.charging   = (HAL_GPIO_ReadPin(bq_pins[BQ24072_PIN_CHG].bank, bq_pins[BQ24072_PIN_CHG].pin) == GPIO_PIN_RESET);

    bq24072_adc_done = false;
    bq24072_adc_busy = true;
    bq24072_busy_start_s = uptime_get();
    __HAL_RCC_ADC12_CLK_ENABLE();
    RCC->AHB1LPENR |= RCC_AHB1LPENR_ADC12LPEN;
    __DSB();
    if (HAL_ADC_Start_IT(&hadc1) != HAL_OK) {
        RCC->AHB1LPENR &= ~RCC_AHB1LPENR_ADC12LPEN;
        bq24072_adc_busy = false;
    }
}

void bq24072_poll_if_due(void)
{
    if (!bq24072_initialized) {
        return;
    }
    /* Always complete pending teardown cleanly in Thread mode */
    if (bq24072_adc_done) {
        bq24072_finish_adc_thread(false);
        return;
    }
    uint32_t now = uptime_get();
    if (bq24072_adc_busy) {
        if ((uint32_t)(now - bq24072_busy_start_s) >= BQ24072_ADC_TIMEOUT_S) {
            bq24072_finish_adc_thread(true);
        }
        return;
    }
    if (bq24072_inhibit_depth > 0u) {
        return;
    }
    if (bq24072_poll_requested || (uint32_t)(now - bq24072_last_poll_s) >= BQ24072_POLL_INTERVAL_S) {
        bq24072_poll_requested = false;
        bq24072_last_poll_s = now;
        bq24072_poll();
    }
}
