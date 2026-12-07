#include <stdio.h>
#include <string.h>
#include <time.h>

#include "main.h"
#include "rg_rtc.h"
#include "stm32h7xx_hal.h"

const uint8_t MIN_TM_YEAR = 100; // 2000
const uint8_t MAX_TM_YEAR = 199; // 2099
const uint8_t MIN_TM_MON = 0;
const uint8_t MAX_TM_MON = 11;
const uint8_t MIN_TM_DAY = 1;
const uint8_t MAX_TM_DAY = 31;
const uint8_t MAX_TM_WEEKDAY = 6;
const uint8_t MIN_TM_HOUR = 0;
const uint8_t MAX_TM_HOUR = 23;
const uint8_t MIN_TM_MIN = 0;
const uint8_t MAX_TM_MIN = 59;
const uint8_t MIN_TM_SEC = 0;
const uint8_t MAX_TM_SEC = 59;
const uint8_t MIN_RTC_MONTH = 1;   // tm month is 0 based while RTC is 1 based
const uint8_t MIN_RTC_WEEKDAY = 1; // tm weekday is 0=Sun..6=Sat; RTC is 1=Mon..7=Sun
const uint8_t MAX_RTC_WEEKDAY = 7;

struct tm TM;
uint8_t subSecond = 0; // Between 0 and 0xFF in the G&W

static inline bool rtc_is_leap_year(int year)
{
    return ((year % 4) == 0 && (year % 100) != 0) || ((year % 400) == 0);
}

static uint8_t rtc_days_in_month(int year, int mon0)
{
    static const uint8_t k_days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (mon0 < 0 || mon0 > 11) return 31;
    if (mon0 == 1 && rtc_is_leap_year(year)) return 29;
    return k_days[mon0];
}

/* Sakamoto's algorithm: returns 0 = Sunday .. 6 = Saturday */
static int rtc_weekday_sun0(int y, int m1, int d)
{
    static const uint8_t t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m1 < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[m1 - 1] + d) % 7;
}

/* Pure-integer Unix timestamp (seconds since 1970-01-01 00:00:00 UTC) — zero libc mktime/tz bloat */
static int64_t rtc_tm_to_unix(const struct tm *t)
{
    int y = t->tm_year + 1900;
    int m = t->tm_mon + 1;
    int d = t->tm_mday;
    if (m <= 2) y--;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153U * (unsigned)(m + (m > 2 ? -3 : 9)) + 2U) / 5U + (unsigned)d - 1U;
    unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    int64_t days = (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
    return days * 86400LL + (int64_t)t->tm_hour * 3600LL + (int64_t)t->tm_min * 60LL + (int64_t)t->tm_sec;
}

static void rtc_normalize_tm(struct tm *t)
{
    if (t->tm_year < MIN_TM_YEAR || t->tm_year > MAX_TM_YEAR) t->tm_year = MIN_TM_YEAR;
    if (t->tm_mon < MIN_TM_MON || t->tm_mon > MAX_TM_MON) t->tm_mon = MIN_TM_MON;
    uint8_t maxd = rtc_days_in_month(t->tm_year + 1900, t->tm_mon);
    if (t->tm_mday < MIN_TM_DAY) t->tm_mday = MIN_TM_DAY;
    else if (t->tm_mday > maxd) t->tm_mday = maxd;
    if (t->tm_hour < MIN_TM_HOUR || t->tm_hour > MAX_TM_HOUR) t->tm_hour = 0;
    if (t->tm_min < MIN_TM_MIN || t->tm_min > MAX_TM_MIN) t->tm_min = 0;
    if (t->tm_sec < MIN_TM_SEC || t->tm_sec > MAX_TM_SEC) t->tm_sec = 0;
    t->tm_wday = rtc_weekday_sun0(t->tm_year + 1900, t->tm_mon + 1, t->tm_mday);
}

void ReadRTC(void)
{
    RTC_TimeTypeDef GW_currentTime = {0};
    RTC_DateTypeDef GW_currentDate = {0};

    // STM32 RTC requires reading both Time and Date to unlock shadow registers
    HAL_RTC_GetTime(&hrtc, &GW_currentTime, RTC_FORMAT_BIN);
    HAL_RTC_GetDate(&hrtc, &GW_currentDate, RTC_FORMAT_BIN);

    TM.tm_year = GW_currentDate.Year + MIN_TM_YEAR;
    TM.tm_mon  = (GW_currentDate.Month >= MIN_RTC_MONTH) ? (GW_currentDate.Month - MIN_RTC_MONTH) : 0;
    TM.tm_mday = GW_currentDate.Date;

    TM.tm_hour = GW_currentTime.Hours;
    TM.tm_min  = GW_currentTime.Minutes;
    TM.tm_sec  = GW_currentTime.Seconds;
    subSecond  = 0xFF - (GW_currentTime.SubSeconds & 0xFF);

    rtc_normalize_tm(&TM);
}

void UpdateRTC(void)
{
    RTC_TimeTypeDef GW_currentTime = {0};
    RTC_DateTypeDef GW_currentDate = {0};

    HAL_RTC_GetTime(&hrtc, &GW_currentTime, RTC_FORMAT_BIN);
    HAL_RTC_GetDate(&hrtc, &GW_currentDate, RTC_FORMAT_BIN);

    rtc_normalize_tm(&TM);

    GW_currentDate.Year    = TM.tm_year - MIN_TM_YEAR;
    GW_currentDate.Month   = TM.tm_mon + MIN_RTC_MONTH;
    GW_currentDate.Date    = TM.tm_mday;
    GW_currentDate.WeekDay = (TM.tm_wday == 0) ? 7 : TM.tm_wday;

    GW_currentTime.Hours   = TM.tm_hour;
    GW_currentTime.Minutes = TM.tm_min;
    GW_currentTime.Seconds = TM.tm_sec;

    if (HAL_RTC_SetDate(&hrtc, &GW_currentDate, RTC_FORMAT_BIN) != HAL_OK ||
        HAL_RTC_SetTime(&hrtc, &GW_currentTime, RTC_FORMAT_BIN) != HAL_OK) {
        Error_Handler();
    }

    ReadRTC();
}

uint8_t GetMaxDayOfCurrentMonth(void)
{
    return rtc_days_in_month(TM.tm_year + 1900, TM.tm_mon);
}

// Getters
uint8_t GW_GetCurrentHour(void)       { ReadRTC(); return TM.tm_hour; }
uint8_t GW_GetCurrentMinute(void)     { ReadRTC(); return TM.tm_min; }
uint8_t GW_GetCurrentSecond(void)     { ReadRTC(); return TM.tm_sec; }
uint8_t GW_GetCurrentSubSeconds(void) { ReadRTC(); return subSecond; }
uint8_t GW_GetCurrentMonth(void)      { ReadRTC(); return TM.tm_mon + MIN_RTC_MONTH; }
uint8_t GW_GetCurrentDay(void)        { ReadRTC(); return TM.tm_mday; }
uint8_t GW_GetCurrentWeekday(void)    { ReadRTC(); return ((TM.tm_wday + MAX_TM_WEEKDAY) % MAX_RTC_WEEKDAY) + MIN_RTC_WEEKDAY; }
uint8_t GW_GetCurrentYear(void)       { ReadRTC(); return TM.tm_year - MIN_TM_YEAR; }

// Setters
void GW_AddToCurrentHour(const int8_t direction)
{
    ReadRTC();
    TM.tm_hour += direction;
    if (TM.tm_hour > MAX_TM_HOUR) TM.tm_hour = MIN_TM_HOUR;
    else if (TM.tm_hour < MIN_TM_HOUR) TM.tm_hour = MAX_TM_HOUR;
    UpdateRTC();
}

void GW_AddToCurrentMinute(const int8_t direction)
{
    ReadRTC();
    TM.tm_min += direction;
    if (TM.tm_min > MAX_TM_MIN) TM.tm_min = MIN_TM_MIN;
    else if (TM.tm_min < MIN_TM_MIN) TM.tm_min = MAX_TM_MIN;
    UpdateRTC();
}

void GW_AddToCurrentSecond(const int8_t direction)
{
    ReadRTC();
    TM.tm_sec += direction;
    if (TM.tm_sec > MAX_TM_SEC) TM.tm_sec = MIN_TM_SEC;
    else if (TM.tm_sec < MIN_TM_SEC) TM.tm_sec = MAX_TM_SEC;
    UpdateRTC();
}

void GW_AddToCurrentMonth(const int8_t direction)
{
    ReadRTC();
    TM.tm_mon += direction;
    if (TM.tm_mon > MAX_TM_MON) TM.tm_mon = MIN_TM_MON;
    else if (TM.tm_mon < MIN_TM_MON) TM.tm_mon = MAX_TM_MON;
    uint8_t maxDay = rtc_days_in_month(TM.tm_year + 1900, TM.tm_mon);
    if (TM.tm_mday > maxDay) TM.tm_mday = maxDay;
    UpdateRTC();
}

void GW_AddToCurrentDay(const int8_t direction)
{
    ReadRTC();
    uint8_t maxDay = GetMaxDayOfCurrentMonth();
    TM.tm_mday += direction;
    if (TM.tm_mday > maxDay) TM.tm_mday = MIN_TM_DAY;
    else if (TM.tm_mday < MIN_TM_DAY) TM.tm_mday = maxDay;
    UpdateRTC();
}

void GW_AddToCurrentYear(const int8_t direction)
{
    ReadRTC();
    TM.tm_year += direction;
    if (TM.tm_year > MAX_TM_YEAR) TM.tm_year = MIN_TM_YEAR;
    else if (TM.tm_year < MIN_TM_YEAR) TM.tm_year = MAX_TM_YEAR;
    uint8_t maxDay = rtc_days_in_month(TM.tm_year + 1900, TM.tm_mon);
    if (TM.tm_mday > maxDay) TM.tm_mday = maxDay;
    UpdateRTC();
}

time_t GW_GetUnixTime(void)
{
    ReadRTC();
    return (time_t)rtc_tm_to_unix(&TM);
}

void GW_GetUnixTM(struct tm *tm)
{
    ReadRTC();
    *tm = TM;
}

void GW_SetUnixTM(struct tm *tm)
{
    TM = *tm;
    UpdateRTC();
}

uint64_t GW_GetCurrentMillis(void)
{
    ReadRTC();
    return (uint64_t)rtc_tm_to_unix(&TM) * 1000ULL + ((uint64_t)subSecond * 1000ULL / 256ULL);
}

uint32_t rg_rtc_pack_now(void)
{
    ReadRTC();
    uint32_t yr  = (TM.tm_year >= 100) ? (uint32_t)(TM.tm_year - 100) : 0u;
    if (yr > 63u) yr = 63u;
    uint32_t mon = (uint32_t)(TM.tm_mon + 1) & 0x0Fu;
    uint32_t day = (uint32_t)TM.tm_mday & 0x1Fu;
    uint32_t hr  = (uint32_t)TM.tm_hour & 0x1Fu;
    uint32_t min = (uint32_t)TM.tm_min & 0x3Fu;
    uint32_t sec = (uint32_t)TM.tm_sec & 0x3Fu;
    return (yr << 26) | (mon << 22) | (day << 17) | (hr << 12) | (min << 6) | sec;
}

void rg_rtc_format_packed(uint32_t packed, char *buf, size_t len)
{
    if (!buf || len == 0) return;
    if (packed == 0u) {
        snprintf(buf, len, "Saved");
        return;
    }
    unsigned yr  = 2000u + ((packed >> 26) & 0x3Fu);
    unsigned mon = (packed >> 22) & 0x0Fu;
    unsigned day = (packed >> 17) & 0x1Fu;
    unsigned hr  = (packed >> 12) & 0x1Fu;
    unsigned min = (packed >> 6)  & 0x3Fu;
    snprintf(buf, len, "%04u-%02u-%02u %02u:%02u", yr, mon, day, hr, min);
}
