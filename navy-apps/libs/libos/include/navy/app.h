#ifndef NAVY_APP_H
#define NAVY_APP_H

#include <sys/types.h>

#ifdef __cplusplus
extern "C"
{
#endif

    /* Reserved for the window manager. A zero target gives focus back to it. */
    pid_t navy_spawn_group(void);
    int navy_focus_group(pid_t pid);

    /* The launch PID continues to name a group after its leader is reaped.
     * Return one while any member survives, zero after the last exit. */
    int navy_group_alive(pid_t launch_pid);

#ifdef __cplusplus
}
#endif

#endif
