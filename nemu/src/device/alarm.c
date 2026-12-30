#include <common.h>
#include <device/alarm.h>
#include <sys/time.h>
#include <signal.h>
#include <stdlib.h>

#define MAX_HANDLER 8

static alarm_handler_t handler[MAX_HANDLER] = {};
static int idx = 0;

unsigned char alarm_pending;
_Static_assert(__atomic_always_lock_free(sizeof(alarm_pending), 0), "alarm notification must be signal safe");

void add_alarm_handle(alarm_handler_t h)
{
    /* Registration completes during initialisation, before CPU execution. */
    assert(idx < MAX_HANDLER);
    handler[idx++] = h;
}

static void alarm_sig_handler(int signum)
{
    (void)signum;
    __atomic_store_n(&alarm_pending, 1, __ATOMIC_RELAXED);
}

void alarm_dispatch(void)
{
    /* As with the CPU pending bit, multiple ticks may coalesce. Clear before
     * running callbacks so a new signal during dispatch remains pending. */
    __atomic_store_n(&alarm_pending, 0, __ATOMIC_RELAXED);

    for (int i = 0; i < idx; i++)
    {
        handler[i]();
    }
}

static unsigned interrupt_frequency(void)
{
    const char *value = getenv("NEMU_SCHED_HZ");
    if (value == NULL || !*value)
    {
        return TIMER_HZ;
    }

    if (!strcmp(value, "60") || !strcmp(value, "125") || !strcmp(value, "250"))
    {
        return (unsigned)atoi(value);
    }

    panic("NEMU_SCHED_HZ must be 60, 125 or 250");
}

void init_alarm()
{
    struct sigaction s;
    memset(&s, 0, sizeof(s));
    s.sa_handler = alarm_sig_handler;
    int ret = sigaction(SIGVTALRM, &s, NULL);
    Assert(ret == 0, "Can not set signal handler");

    struct itimerval it = {};
    it.it_value.tv_sec = 0;
    const unsigned frequency = interrupt_frequency();
    Log("Guest timer requested at %u Hz (device polling %u Hz)", frequency, DEVICE_HZ);
    it.it_value.tv_usec = 1000000 / frequency;
    it.it_interval = it.it_value;
    ret = setitimer(ITIMER_VIRTUAL, &it, NULL);
    Assert(ret == 0, "Can not set timer");
}
