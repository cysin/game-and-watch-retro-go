#include <assert.h>

#include "odroid_system.h"
#include "odroid_display.h"
#include "gw_lcd.h"

static const uint8_t backlightLevels[] = {128, 130, 133, 139, 149, 162, 178, 198, 222, 255};
static odroid_display_backlight_t backlightLevel = ODROID_BACKLIGHT_LEVEL6;
static bool display_dimmed = false;
static odroid_display_scaling_t scalingMode = ODROID_DISPLAY_SCALING_FULL;
static odroid_display_filter_t filterMode = ODROID_DISPLAY_FILTER_SHARP;

void odroid_display_write_rect(short left, short top, short width, short height, short stride, const uint16_t* buffer)
{
    if (width <= 0 || height <= 0 || left >= GW_LCD_WIDTH || top >= GW_LCD_HEIGHT) {
        return;
    }

    short x0 = left;
    short src_x0 = 0;
    if (x0 < 0) {
        src_x0 = -x0;
        width -= src_x0;
        x0 = 0;
    }
    if (x0 + width > GW_LCD_WIDTH) {
        width = GW_LCD_WIDTH - x0;
    }
    if (width <= 0) {
        return;
    }

    pixel_t *dest = lcd_get_active_buffer();

    for (short y = 0; y < height; y++) {
        short dy = top + y;
        if (dy < 0) continue;
        if (dy >= GW_LCD_HEIGHT) break;
        pixel_t *dest_row = &dest[dy * GW_LCD_WIDTH + x0];
        memcpy(dest_row, &buffer[y * stride + src_x0], width * sizeof(pixel_t));
    }
}

// Same as odroid_display_write_rect but stride is assumed to be width (for backwards compat)
void odroid_display_write(short left, short top, short width, short height, const uint16_t* buffer)
{
    odroid_display_write_rect(left, top, width, height, width, buffer);
}

odroid_display_backlight_t odroid_display_get_backlight()
{
    return backlightLevel;
}

void odroid_display_set_backlight(odroid_display_backlight_t level)
{
    assert(level >= ODROID_BACKLIGHT_LEVEL0 && level < ODROID_BACKLIGHT_LEVEL_COUNT);

    backlightLevel = level;
    display_dimmed = false;
    lcd_backlight_set(backlightLevels[level]);
    odroid_settings_Backlight_set(level);
}

void odroid_display_set_dimmed(bool dimmed)
{
    if (dimmed == display_dimmed) {
        return;
    }
    display_dimmed = dimmed;
    if (dimmed) {
        lcd_backlight_set(backlightLevels[ODROID_BACKLIGHT_LEVEL0]);
    } else {
        lcd_backlight_set(backlightLevels[backlightLevel]);
    }
}

bool odroid_display_is_dimmed(void)
{
    return display_dimmed;
}

odroid_display_scaling_t odroid_display_get_scaling_mode(void)
{
    return scalingMode;
}

void odroid_display_set_scaling_mode(odroid_display_scaling_t mode)
{
    odroid_settings_DisplayScaling_set(mode);
    scalingMode = mode;
}

odroid_display_filter_t odroid_display_get_filter_mode(void)
{
    return filterMode;
}

void odroid_display_set_filter_mode(odroid_display_filter_t mode)
{
    odroid_settings_DisplayFilter_set(mode);
    filterMode = mode;
}

void odroid_display_init()
{
    backlightLevel = odroid_settings_Backlight_get();
    lcd_backlight_set(backlightLevels[backlightLevel]);

    scalingMode = odroid_settings_DisplayScaling_get();
    filterMode = odroid_settings_DisplayFilter_get();

    printf("LCD init done.\n");
}
