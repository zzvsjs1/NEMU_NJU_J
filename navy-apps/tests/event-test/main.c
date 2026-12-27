#include <stdio.h>
#include <NDL.h>

int main()
{
    NDL_Init(0);
    /*
     * Print raw NDL records from the keyboard and mouse or the NWM event
     * pipe so protocol changes are visible before SDL translates them.
     */
    while (1)
    {
        char buf[64];
        size_t n = NDL_PollEvent(buf, sizeof(buf));

        if (n)
        {
            printf("receive event: %.*s\n", (int)n, (char *)buf);
        }
    }

    return 0;
}
