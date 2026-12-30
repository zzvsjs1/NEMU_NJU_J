#include <arpa/inet.h>
#include <errno.h>
#include <machine/endian.h>
#include <string.h>
#include <sys/cdefs.h>

uint16_t htons(uint16_t host)
{
    return __htons(host);
}

uint32_t htonl(uint32_t host)
{
    return __htonl(host);
}

/* Newlib uses the same byte swap or identity in both directions. */
__strong_reference(htons, ntohs);
__strong_reference(htonl, ntohl);

int inet_pton(int family, const char *text, void *address)
{
    if (family != AF_INET)
    {
        errno = EAFNOSUPPORT;
        return -1;
    }

    if (text == NULL || address == NULL)
    {
        errno = EFAULT;
        return -1;
    }

    /*
     * An invalid literal returns zero and leaves the destination untouched.
     * Collect the octets in wire order so copying them needs no byte swap.
     */
    uint8_t octets[sizeof(in_addr_t)];

    for (size_t i = 0; i < sizeof(octets); ++i)
    {
        if (*text < '0' || *text > '9')
        {
            return 0;
        }

        /* Reject ambiguous octal-style spellings such as 010.0.0.1. */
        if (*text == '0' && text[1] >= '0' && text[1] <= '9')
        {
            return 0;
        }

        unsigned value = 0;

        do
        {
            value = value * 10 + (*text++ - '0');

            if (value > 255)
            {
                return 0;
            }
        } while (*text >= '0' && *text <= '9');

        octets[i] = (uint8_t)value;
        const char separator = i + 1 == sizeof(octets) ? '\0' : '.';

        if (*text++ != separator)
        {
            return 0;
        }
    }

    memcpy(address, octets, sizeof(octets));
    return 1;
}

const char *inet_ntop(int family, const void *address, char *text, socklen_t size)
{
    if (family != AF_INET)
    {
        errno = EAFNOSUPPORT;
        return NULL;
    }

    if (address == NULL || text == NULL)
    {
        errno = EFAULT;
        return NULL;
    }

    /*
     * Build the complete string locally so a short buffer never receives
     * a truncated address. Formatting octets directly also keeps printf
     * out of clients that only need address conversion.
     */
    const unsigned char *octets = address;
    char result[INET_ADDRSTRLEN];
    size_t length = 0;

    for (size_t i = 0; i < sizeof(in_addr_t); ++i)
    {
        const unsigned value = octets[i];

        if (i != 0)
        {
            result[length++] = '.';
        }

        if (value >= 100)
        {
            result[length++] = '0' + value / 100;
        }

        if (value >= 10)
        {
            result[length++] = '0' + value / 10 % 10;
        }

        result[length++] = '0' + value % 10;
    }

    if (size <= length)
    {
        errno = ENOSPC;
        return NULL;
    }

    result[length] = '\0';
    memcpy(text, result, length + 1);
    return text;
}
