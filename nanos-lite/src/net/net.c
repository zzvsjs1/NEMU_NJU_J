#include <net.h>
#include <errno.h>
#include <lwip/dhcp.h>
#include <lwip/dns.h>
#include <lwip/etharp.h>
#include <lwip/init.h>
#include <lwip/mem.h>
#include <lwip/sys.h>
#include <lwip/timeouts.h>
#include <netif/ethernet.h>

#define NEMU_PLATFORM_CONSTANTS_ONLY
#include <nemu.h>
#undef NEMU_PLATFORM_CONSTANTS_ONLY

static struct netif ethernet;
static bool started;

// AM_NET_RX writes into one contiguous range, so each pool buffer must fit a complete frame.
_Static_assert(PBUF_POOL_BUFSIZE >= NEMU_NET_CAPACITY + ETH_PAD_SIZE, "one frame must fit a pool buffer");

/** @brief Return AM uptime in milliseconds modulo 2^32 for lwIP timers. */
uint32_t sys_now(void)
{
    return (uint32_t)(io_read(AM_TIMER_UPTIME).us / 1000);
}

/** @brief Generate values for lwIP protocol identifiers using a private 32-bit state. */
uint32_t net_random(void)
{
    // Mix uptime into each step to vary protocol identifiers without
    // advancing the kernel's rand() state. AM provides no entropy device.
    static uint32_t state;

    state = state * 1664525u + 1013904223u + (uint32_t)io_read(AM_TIMER_UPTIME).us;
    return state;
}

/**
 * @brief Submit a borrowed lwIP packet chain to AM as one contiguous frame.
 * @return ERR_OK on submission, ERR_BUF for invalid frame data or ERR_MEM for device backpressure.
 */
static err_t transmit(struct netif *interface, struct pbuf *packet)
{
    static uint8_t frame[NEMU_NET_CAPACITY];
    const size_t length = packet->tot_len - ETH_PAD_SIZE;

    if (length < NEMU_NET_MIN_FRAME || length > sizeof(frame))
    {
        return ERR_BUF;
    }

    if (io_read(AM_NET_STATUS).tx_len < (int)length)
    {
        return ERR_MEM;
    }

    // lwIP retains ownership of the pbuf chain. Flatten it for the synchronous
    // AM write, skipping the local alignment padding before the Ethernet header.
    if (pbuf_copy_partial(packet, frame, length, ETH_PAD_SIZE) != length)
    {
        return ERR_BUF;
    }

    io_write(AM_NET_TX, RANGE(frame, frame + length));
    return ERR_OK;
}

/** @brief Install the AM hardware address and lwIP link callbacks on the Ethernet interface. */
static err_t configure_ethernet(struct netif *interface)
{
    const AM_NET_MAC_T mac = io_read(AM_NET_MAC);

    interface->name[0] = 'e';
    interface->name[1] = 'n';
    interface->output = etharp_output;
    interface->linkoutput = transmit;

    interface->hwaddr_len = sizeof(mac.addr);
    memcpy(interface->hwaddr, mac.addr, sizeof(mac.addr));
    interface->mtu = 1500; // Ethernet payload bytes, excluding the link header.
    interface->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    return ERR_OK;
}

/** @brief Report the assigned IPv4 address once the interface has a non-zero address. */
static void report_address(struct netif *interface)
{
    const ip4_addr_t *ip = netif_ip4_addr(interface);
    if (!ip4_addr_isany_val(*ip))
    {
        printf("Network IPv4 %d.%d.%d.%d\n", ip4_addr1(ip), ip4_addr2(ip), ip4_addr3(ip), ip4_addr4(ip));
    }
}

void net_init(void)
{
    if (!io_read(AM_NET_CONFIG).present)
    {
        return;
    }

    lwip_init();
    struct netif *interface = netif_add_noaddr(&ethernet, NULL, configure_ethernet, ethernet_input);

    if (interface == NULL)
    {
        panic("Failed to register the Ethernet interface");
    }

    netif_set_default(interface);
    netif_set_status_callback(interface, report_address);
    netif_set_up(interface);
    netif_set_link_up(interface);

    const err_t result = dhcp_start(interface);

    if (result != ERR_OK)
    {
        panic("Failed to start DHCP (lwIP error %d)", (int)result);
    }

    // The interface can process packets while DHCP is still negotiating a lease.
    started = true;
}

bool net_ready(void)
{
    return started && dhcp_supplied_address(&ethernet);
}

void net_poll(void)
{
    if (!started)
    {
        return;
    }

    // Bound trap latency even when the host produces frames continuously.
    for (unsigned budget = 4; budget > 0; --budget)
    {
        const int length = io_read(AM_NET_STATUS).rx_len;

        if (length == 0)
        {
            break;
        }

        assert(length >= NEMU_NET_MIN_FRAME && length <= NEMU_NET_CAPACITY);

        struct pbuf *packet = pbuf_alloc(PBUF_RAW, length + ETH_PAD_SIZE, PBUF_POOL);

        if (packet == NULL)
        {
            // Drain the frame even under memory pressure so the next one can reach the queue head.
            static uint8_t discard[NEMU_NET_CAPACITY];
            io_write(AM_NET_RX, RANGE(discard, discard + length));
            break;
        }

        uint8_t *frame = (uint8_t *)packet->payload + ETH_PAD_SIZE;
        io_write(AM_NET_RX, RANGE(frame, frame + length));

        // A successful input takes ownership, including when lwIP drops the frame.
        if (ethernet.input(packet, &ethernet) != ERR_OK)
        {
            pbuf_free(packet);
        }
    }

    sys_check_timeouts();
}

// A zero-TTL reply disappears from lwIP's cache as soon as its callback
// returns. Save the result in kernel memory for the syscall's next retry.
// The callback can run while a different address space is active.
struct NetLookup
{
    int result;       // -EAGAIN until the callback records success or failure.
    uint32_t address; // Network byte order, valid on success.
    bool abandoned;   // Only the callback still owns this request.
};

bool net_lookup_ready(const NetLookup *lookup)
{
    return lookup == NULL ? net_ready() : lookup->result != -EAGAIN;
}

/**
 * @brief Finish a DNS request without accessing the original thread's user memory.
 * @param name Name supplied by lwIP.
 * @param address Answer, or NULL if resolution failed.
 * @param arg Kernel lookup record, possibly abandoned by its original caller.
 */
static void resolved(const char *name, const ip_addr_t *address, void *arg)
{
    NetLookup *lookup = arg;

    if (lookup->abandoned)
    {
        mem_free(lookup);
        return;
    }

    lookup->result = address ? 0 : -EHOSTUNREACH;

    if (address)
    {
        lookup->address = ip4_addr_get_u32(address);
    }
}

void net_lookup_release(NetLookup *lookup)
{
    // A syscall timeout does not cancel the lwIP request. Transfer ownership
    // of a pending lookup to resolved(), which will free it on the final reply
    // or DNS timeout.
    if (lookup->result == -EAGAIN)
    {
        lookup->abandoned = true;
    }
    else
    {
        mem_free(lookup);
    }
}

int net_resolve_ipv4(NetLookup **pending, const char *name, size_t length, uint32_t *address)
{
    NetLookup *lookup = *pending;

    if (lookup != NULL)
    {
        if (lookup->result == 0)
        {
            *address = lookup->address;
        }

        return lookup->result;
    }

    if (!started)
    {
        return -ENETDOWN;
    }

    if (!net_ready())
    {
        return -EAGAIN;
    }

    if (length == 0 || length > NANOS_DNS_NAME_MAX)
    {
        return -EINVAL;
    }

    // The syscall supplies a counted string. A DNS label length uses six
    // bits on the wire, so each dot-separated label must fit in 63 bytes.
    size_t label_length = 0;

    for (size_t i = 0; i < length; ++i)
    {
        if (name[i] == '.')
        {
            if (label_length == 0)
            {
                return -EINVAL;
            }

            label_length = 0;
        }
        else if (name[i] == '\0' || ++label_length > 63)
        {
            return -EINVAL;
        }
    }

    if (label_length == 0)
    {
        return -EINVAL;
    }

    _Static_assert(DNS_MAX_NAME_LENGTH > NANOS_DNS_NAME_MAX, "DNS name must fit lwIP");
    char hostname[NANOS_DNS_NAME_MAX + 1];
    memcpy(hostname, name, length);
    hostname[length] = '\0';

    lookup = mem_malloc(sizeof(*lookup));

    if (lookup == NULL)
    {
        return -ENOMEM;
    }

    *lookup = (NetLookup){.result = -EAGAIN};
    ip_addr_t result;
    err_t error = dns_gethostbyname(hostname, &result, resolved, lookup);

    if (error == ERR_INPROGRESS)
    {
        *pending = lookup;
        return -EAGAIN;
    }

    // A cache hit or immediate failure cannot trigger a later callback.
    mem_free(lookup);

    if (error != ERR_OK)
    {
        // A full request table registered no callback. A NULL lookup
        // waits for DHCP, which is already complete at this point.
        return error == ERR_MEM ? -ENOBUFS : -EHOSTUNREACH;
    }

    *address = ip4_addr_get_u32(&result);
    return 0;
}
