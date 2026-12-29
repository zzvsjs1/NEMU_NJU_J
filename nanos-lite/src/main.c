#include <common.h>

#ifdef NANOS_NET
#include <net.h>
#endif

void init_mm(void);
void init_device(void);
void init_ramdisk(void);
void init_disk(void);
void init_irq(void);
void init_fs(void);
void init_proc(void);

#ifdef NANOS_NET_TEST
void init_net_test(void);
#endif

int main()
{
    extern const char logo[];
    printf("%s", logo);
    Log("'Hello World!' from Nanos-lite");
    Log("Build time: %s, %s", __TIME__, __DATE__);

    init_mm();

    init_device();

#ifdef NANOS_NET
    net_init();
#endif

#ifndef NANOS_NET_TEST
    init_ramdisk();

    init_disk();
#endif

#ifdef HAS_CTE
    init_irq();
#endif

#ifdef NANOS_NET_TEST
    // The self-test has only kernel contexts and never mounts a user disk.
    init_net_test();
#else
    init_fs();

    init_proc();
#endif

    Log("Finish initialization");

#ifdef HAS_CTE
    yield();
#endif

    panic("Should not reach here");
}
