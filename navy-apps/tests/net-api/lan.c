#include <poll.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>

int main(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
    {
        perror("LAN socket");
        return 1;
    }

    close(fd);
    puts("Navy LAN active. Wait for the kernel's IPv4 address, then ping it from the LAN.");

    // Keep the process alive without spinning or opening a service. The
    // kernel services DHCP, ARP and ICMP while the scheduler is idle.
    if (poll(NULL, 0, -1) < 0)
    {
        perror("LAN wait");
        return 1;
    }

    return 0;
}
