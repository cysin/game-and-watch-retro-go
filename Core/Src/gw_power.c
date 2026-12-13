#include "gw_power.h"
#include "main.h"
#include "bq24072.h"
#include "gw_audio.h"
#include "gw_flash.h"
#include "gw_lcd.h"

extern SPI_HandleTypeDef hspi2;

typedef struct {
    uint16_t sysclk_mhz;
    uint8_t  vos_num;        /* 3 = VOS3, 2 = VOS2, 1 = VOS1, 0 = VOS0 */
    uint32_t vos_reg;        /* PWR_REGULATOR_VOLTAGE_SCALE* */
    uint8_t  use_pll1;       /* 0 = HSI 64MHz direct (PLL1 OFF), 1 = PLL1 */
    uint16_t plln;
    uint8_t  pllp;
    uint8_t  pllq;           /* 0 = keep OSPI on CLKP 64MHz */
    uint32_t flash_latency;  /* RM0455 safe FLASH_LATENCY_* */
} power_tier_cfg_t;

static const power_tier_cfg_t power_tiers[POWER_TIER_COUNT] = {
    /* P0:  64 MHz HSI, VOS3 (~1.0V), PLL1 OFF, OSPI 64 MHz CLKP, 2 WS */
    {  64, 3, PWR_REGULATOR_VOLTAGE_SCALE3, 0,   0, 2, 0, FLASH_LATENCY_2 },
    /* P1:  88 MHz,     VOS3 (~1.0V), VCO 352M, OSPI 64 MHz CLKP, 3 WS */
    {  88, 3, PWR_REGULATOR_VOLTAGE_SCALE3, 1,  88, 4, 0, FLASH_LATENCY_3 },
    /* P2: 160 MHz,     VOS2 (~1.1V), VCO 320M, OSPI 80 MHz PLLQ, 4 WS */
    { 160, 2, PWR_REGULATOR_VOLTAGE_SCALE2, 1,  80, 2, 4, FLASH_LATENCY_4 },
    /* P3: 224 MHz,     VOS1 (~1.2V), VCO 448M, OSPI 74.67 MHz,   5 WS (<=84 MHz MX25U51245G dummy=6 spec) */
    { 224, 1, PWR_REGULATOR_VOLTAGE_SCALE1, 1, 112, 2, 6, FLASH_LATENCY_5 },
    /* P4: 280 MHz,     VOS0 (~1.3V), VCO 560M, OSPI 80.00 MHz,   6 WS (<=84 MHz MX25U51245G dummy=6 spec) */
    { 280, 0, PWR_REGULATOR_VOLTAGE_SCALE0, 1, 140, 2, 7, FLASH_LATENCY_6 },
};

static power_tier_t current_power_tier = POWER_TIER_P4_280M;

void power_enter_emu_mode(void)
{
    /* JPEG and DMA2D clocks are never enabled on boot */
}

power_tier_t power_get_tier(void)
{
    return current_power_tier;
}

uint16_t power_get_sysclk_mhz(void)
{
    return power_tiers[current_power_tier].sysclk_mhz;
}

uint8_t power_get_vos_level(void)
{
    return power_tiers[current_power_tier].vos_num;
}

void power_set_tier(power_tier_t tier)
{
    if (tier >= POWER_TIER_COUNT)
        tier = POWER_TIER_P4_280M;
    if (tier == current_power_tier)
        return;

    const power_tier_cfg_t *cur = &power_tiers[current_power_tier];
    const power_tier_cfg_t *dst = &power_tiers[tier];

    RCC_OscInitTypeDef RCC_OscInitStruct = {0};
    RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};
    RCC_PeriphCLKInitTypeDef PeriphClkInitStruct = {0};

    bq24072_set_inhibit(true);
    wdog_refresh();
    OSPI_DisableMemoryMappedMode();

    /* Switch OSPI clock to HSI (64 MHz) before reconfiguring PLL1 */
    PeriphClkInitStruct.PeriphClockSelection = RCC_PERIPHCLK_OSPI;
    PeriphClkInitStruct.OspiClockSelection = RCC_OSPICLKSOURCE_CLKP;
    HAL_RCCEx_PeriphCLKConfig(&PeriphClkInitStruct);

    /* Switch SYSCLK to HSI (64 MHz) with >= 3 WS (safe for 64 MHz at all VOS0..VOS3) */
    if (cur->use_pll1) {
        RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_SYSCLK;
        RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
        HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_3);
    } else if (dst->vos_num > cur->vos_num) {
        __HAL_FLASH_SET_LATENCY(FLASH_LATENCY_3);
    }

    /* Raise core voltage BEFORE starting/ramping PLL1 when moving to a higher voltage scale */
    if (dst->vos_num < cur->vos_num) {
        __HAL_PWR_VOLTAGESCALING_CONFIG(dst->vos_reg);
        while (!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY)) {}
    }

    if (!dst->use_pll1) {
        /* P0 (64 MHz HSI, VOS3): turn PLL1 completely OFF to save ~3-4 mA static VCO draw */
        RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_NONE;
        RCC_OscInitStruct.PLL.PLLState = RCC_PLL_OFF;
        HAL_RCC_OscConfig(&RCC_OscInitStruct);

        if (dst->vos_num > cur->vos_num) {
            __HAL_PWR_VOLTAGESCALING_CONFIG(dst->vos_reg);
            while (!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY)) {}
        }

        __HAL_FLASH_SET_LATENCY(dst->flash_latency);
        while (__HAL_FLASH_GET_LATENCY() != dst->flash_latency) {}
        current_power_tier = tier;
    } else {
        /* Reconfigure PLL1 for P1..P4 */
        RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_NONE;
        RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
        RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;
        RCC_OscInitStruct.PLL.PLLM = 16;
        RCC_OscInitStruct.PLL.PLLN = dst->plln;
        RCC_OscInitStruct.PLL.PLLP = dst->pllp;
        RCC_OscInitStruct.PLL.PLLQ = dst->pllq ? dst->pllq : 6;
        RCC_OscInitStruct.PLL.PLLR = 2;
        RCC_OscInitStruct.PLL.PLLRGE = RCC_PLL1VCIRANGE_2;
        RCC_OscInitStruct.PLL.PLLVCOSEL = RCC_PLL1VCOWIDE;
        RCC_OscInitStruct.PLL.PLLFRACN = 0;

        if (HAL_RCC_OscConfig(&RCC_OscInitStruct) == HAL_OK) {
            /* Lower core voltage while still safely on HSI 64 MHz (3 WS) */
            if (dst->vos_num > cur->vos_num) {
                __HAL_PWR_VOLTAGESCALING_CONFIG(dst->vos_reg);
                while (!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY)) {}
            }

            RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK
                                        | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2
                                        | RCC_CLOCKTYPE_D3PCLK1 | RCC_CLOCKTYPE_D1PCLK1;
            RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
            RCC_ClkInitStruct.SYSCLKDivider = RCC_SYSCLK_DIV1;
            RCC_ClkInitStruct.AHBCLKDivider = RCC_HCLK_DIV1;
            RCC_ClkInitStruct.APB3CLKDivider = RCC_APB3_DIV2;
            RCC_ClkInitStruct.APB1CLKDivider = RCC_APB1_DIV2;
            RCC_ClkInitStruct.APB2CLKDivider = RCC_APB2_DIV2;
            RCC_ClkInitStruct.APB4CLKDivider = RCC_APB4_DIV2;
            HAL_RCC_ClockConfig(&RCC_ClkInitStruct, dst->flash_latency);

#if !defined(EXTFLASH_SAFE_64MHZ) || (EXTFLASH_SAFE_64MHZ == 0)
            if (dst->pllq != 0) {
                PeriphClkInitStruct.PeriphClockSelection = RCC_PERIPHCLK_OSPI;
                PeriphClkInitStruct.OspiClockSelection = RCC_OSPICLKSOURCE_PLL;
                HAL_RCCEx_PeriphCLKConfig(&PeriphClkInitStruct);
            }
#endif
            current_power_tier = tier;
        } else {
            current_power_tier = POWER_TIER_P0_64M;
        }
    }

    OSPI_EnableMemoryMappedMode();
    bq24072_set_inhibit(false);
    wdog_refresh();
}

void power_set_audio_csleep_clocks(bool enable)
{
    if (enable) {
        RCC->AHB1LPENR |= RCC_AHB1LPENR_DMA1LPEN;
        RCC->AHB2LPENR |= RCC_AHB2LPENR_AHBSRAM1LPEN;
        RCC->APB2LPENR |= RCC_APB2LPENR_SAI1LPEN;
    } else {
        RCC->AHB1LPENR &= ~RCC_AHB1LPENR_DMA1LPEN;
        RCC->AHB2LPENR &= ~RCC_AHB2LPENR_AHBSRAM1LPEN;
        RCC->APB2LPENR &= ~RCC_APB2LPENR_SAI1LPEN;
    }
}

void power_configure_csleep_gating(void)
{
    /* Disable unused 64 KB AHBSRAM2 (0x30010000..0x3001FFFF has 0 allocations) */
    __HAL_RCC_AHBSRAM2_CLK_DISABLE();

    /*
     * Configure CSleep (__WFI) peripheral clock gating (*LPENR):
     * Keep ONLY buses/memories required while CPU sleeps:
     *   - AXISRAM1 + AXISRAM2 (LTDC DMA framebuffer reads)
     *   - FLASH + DTCM1/2 + ITCM (instant zero-jitter ISR wakeup)
     *   - LTDC + WWDG1 + DAC1/2 (LCD backlight) + RTC + SYSCFG
     *   - DMA1 + AHBSRAM1 + SAI1 are toggled dynamically by power_set_audio_csleep_clocks()
     */
    RCC->AHB3LPENR = RCC_AHB3LPENR_AXISRAM1LPEN | RCC_AHB3LPENR_AXISRAM2LPEN
                   | RCC_AHB3LPENR_FLASHLPEN | RCC_AHB3LPENR_DTCM1LPEN
                   | RCC_AHB3LPENR_DTCM2LPEN | RCC_AHB3LPENR_ITCMLPEN;

    RCC->AHB1LPENR &= ~(RCC_AHB1LPENR_DMA2LPEN | RCC_AHB1LPENR_ADC12LPEN
                      | RCC_AHB1LPENR_CRCLPEN | RCC_AHB1LPENR_USB1OTGHSLPEN
                      | RCC_AHB1LPENR_USB1OTGHSULPILPEN);

    RCC->AHB2LPENR &= ~(RCC_AHB2LPENR_DCMI_PSSILPEN | RCC_AHB2LPENR_CRYPLPEN
                      | RCC_AHB2LPENR_HASHLPEN | RCC_AHB2LPENR_RNGLPEN
                      | RCC_AHB2LPENR_SDMMC2LPEN | RCC_AHB2LPENR_BDMA1LPEN
                      | RCC_AHB2LPENR_AHBSRAM2LPEN);

    RCC->AHB4LPENR  = RCC_AHB4LPENR_BKPRAMLPEN;
    RCC->APB3LPENR  = RCC_APB3LPENR_LTDCLPEN | RCC_APB3LPENR_WWDGLPEN;
    RCC->APB1LLPENR = RCC_APB1LLPENR_DAC12LPEN;
    RCC->APB1HLPENR = 0U;
    RCC->APB2LPENR &= RCC_APB2LPENR_SAI1LPEN;
    RCC->APB4LPENR  = RCC_APB4LPENR_DAC2LPEN | RCC_APB4LPENR_RTCAPBLPEN
                    | RCC_APB4LPENR_SYSCFGLPEN;
}

void GW_EnterDeepSleep(void)
{
    audio_stop_playing();
    HAL_PWR_EnableWakeUpPin(PWR_WAKEUP_PIN1_LOW);
    lcd_backlight_off();
    boot_magic_set(BOOT_MAGIC_STANDBY);

    /* Delay 500 ms at low-power P0 in __WFI to allow debugger attach if stuck in suspend-loop */
    power_set_tier(POWER_TIER_P0_64M);
    for (int i = 0; i < 10; i++) {
        wdog_refresh();
        uint32_t t0 = HAL_GetTick();
        while ((HAL_GetTick() - t0) < 50u) {
            __WFI();
        }
    }

    lcd_deinit(&hspi2);
    HAL_PWR_EnterSTANDBYMode();

    while (1) {
        HAL_NVIC_SystemReset();
    }
}

void gw_reboot_to_bank(uint32_t vector_addr)
{
    /* Dual-boot bootloader handoff at the top 8 bytes of DTCM RAM */
    *((volatile uint32_t *)0x2001FFF8U) = 0x544F4F42U; /* "BOOT" */
    *((volatile uint32_t *)0x2001FFFCU) = vector_addr;
    __DSB();
    NVIC_SystemReset();
    while (1) {}
}
