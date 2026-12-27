#include <am.h>
#include <NDL.h>
#include <assert.h>
#include <stdio.h>
#include <sys/time.h>
#include <time.h>

static uint64_t epoch_us(struct timeval tv)
{
    return (uint64_t)tv.tv_sec * 1000000 + tv.tv_usec;
}

static bool matches_utc(const AM_TIMER_RTC_T *rtc, time_t seconds)
{
    struct tm utc;
    assert(gmtime_r(&seconds, &utc) != NULL);
    return rtc->year == utc.tm_year + 1900 && rtc->month == utc.tm_mon + 1 &&
           rtc->day == utc.tm_mday && rtc->hour == utc.tm_hour &&
           rtc->minute == utc.tm_min && rtc->second == utc.tm_sec;
}

int main(void)
{
    assert(ioe_init());
    AM_TIMER_CONFIG_T config = {0};
    ioe_read(AM_TIMER_CONFIG, &config);
    assert(config.present && config.has_rtc);

    /* A second boundary may fall between the calendar and epoch reads. */
    struct timeval before, after;
    AM_TIMER_RTC_T rtc = {0};
    AM_TIMER_REALTIME_T realtime = {0};
    assert(gettimeofday(&before, NULL) == 0);
    ioe_read(AM_TIMER_RTC, &rtc);
    ioe_read(AM_TIMER_REALTIME, &realtime);
    assert(gettimeofday(&after, NULL) == 0);
    assert(matches_utc(&rtc, before.tv_sec) || matches_utc(&rtc, after.tv_sec));
    assert(epoch_us(before) <= realtime.us && realtime.us <= epoch_us(after));

    /* Uptime stays relative to NDL initialisation, independently of UTC. */
    AM_TIMER_UPTIME_T uptime = {.us = UINT64_MAX};
    const uint32_t start = NDL_GetTicks();
    ioe_read(AM_TIMER_UPTIME, &uptime);
    assert((uint64_t)start * 1000 <= uptime.us && uptime.us <= (uint64_t)NDL_GetTicks() * 1000);
    NDL_Quit();
    puts("LIBAM_TIME_TEST: PASS");
    return 0;
}
