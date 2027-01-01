#pragma once

#include <nanos_socket_limits.h>

// Nanos-lite serialises the raw API in its trap handler. The kernel owns
// the socket descriptors and runs lwIP without a separate tcpip_thread.
#define NO_SYS 1
#define SYS_LIGHTWEIGHT_PROT 0
#define LWIP_NETCONN 0
#define LWIP_SOCKET 0
#define LWIP_STATS 0

#define LWIP_IPV6 0
#define LWIP_DHCP 1
#define LWIP_NETIF_STATUS_CALLBACK 1
#define LWIP_DNS 1
#define IP_REASSEMBLY 0
#define IP_FRAG 0

// IP headers start on a word boundary after the 14-byte Ethernet header.
#define ETH_PAD_SIZE 2
#define MEM_ALIGNMENT __SIZEOF_POINTER__

// lwIP's 96 KiB heap and fixed receive pool are separate budgets. Each
// 1600-byte pool buffer must hold a full AM frame plus ETH_PAD_SIZE.
#define MEM_SIZE (96 * 1024)
#define PBUF_POOL_SIZE 32
#define PBUF_POOL_BUFSIZE 1600

// DHCP and DNS also need UDP control blocks. TCP control blocks may
// outlive closed descriptors, and all connections share the segment pool.
#define MEMP_NUM_UDP_PCB 16
#define MEMP_NUM_TCP_PCB 16
#define MEMP_NUM_TCP_PCB_LISTEN NANOS_MAX_SOCKETS
#define TCP_LISTEN_BACKLOG 1
#define MEMP_NUM_TCP_SEG 64

// Ethernet MTU minus the base IPv4 and TCP headers (1500 - 20 - 20).
// Budget four full segments per direction and cap out-of-order buffering
// at two pbufs per connection to limit pressure on the receive pool.
#define TCP_MSS 1460
#define TCP_WND (4 * TCP_MSS)
#define TCP_OOSEQ_MAX_PBUFS 2
#define TCP_SND_BUF (4 * TCP_MSS)

// The kernel self-test checks the DHCP option before redirecting its own
// queries. The Navy test uses the normal user ABI, so select its private
// resolver at boot and keep DHCP from replacing it on lease renewal.
#ifdef NET_TEST_DNS_PORT
#define DNS_SERVER_PORT NET_TEST_DNS_PORT
#ifndef NANOS_NET_TEST
#include <stdint.h>
#define NEMU_PLATFORM_CONSTANTS_ONLY
#include <nemu.h>
#undef NEMU_PLATFORM_CONSTANTS_ONLY
#define LWIP_DHCP_MAX_DNS_SERVERS 0
#define DNS_SERVER_ADDRESS(address) ip_addr_set_ip4_u32(address, lwip_htonl(NEMU_NET_GATEWAY))
#endif
#endif

#ifdef NANOS_NET_TEST
// Reserve one timeout for the foreground-switch test alongside lwIP's own timers.
#define MEMP_NUM_SYS_TIMEOUT (LWIP_NUM_SYS_TIMEOUT_INTERNAL + 1)
#endif
