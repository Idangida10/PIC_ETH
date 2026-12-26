/**
 * @file    net.h
 * @brief   Minimal IPv4 stack core: interface state, Ethernet/IPv4/ICMP/UDP,
 *          byte-order and address helpers.
 *
 * Single-threaded and polled: everything runs from the main loop. All IPv4
 * addresses are kept in host byte order (192.168.1.200 == 0xC0A801C8).
 * Not supported (dropped): IP fragments, IP options on transmit, multicast,
 * IPv6, TCP.
 */
#ifndef NET_NET_H
#define NET_NET_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define ETH_HDR_LEN         14u
#define IP_HDR_LEN          20u
#define UDP_HDR_LEN         8u
#define ICMP_HDR_LEN        8u
#define ETH_MTU             1500u
#define UDP_MAX_PAYLOAD     (ETH_MTU - IP_HDR_LEN - UDP_HDR_LEN)    /* 1472 */

#define ETHERTYPE_IPV4      0x0800u
#define ETHERTYPE_ARP       0x0806u
#define IP_PROTO_ICMP       1u
#define IP_PROTO_UDP        17u

#define IP_BROADCAST        0xFFFFFFFFUL

/* Offsets of the payloads inside a transmit frame buffer */
#define NET_IP_PAYLOAD_OFS  (ETH_HDR_LEN + IP_HDR_LEN)
#define NET_UDP_PAYLOAD_OFS (ETH_HDR_LEN + IP_HDR_LEN + UDP_HDR_LEN)

typedef enum {
    IPMODE_NONE = 0,        /* no address                                  */
    IPMODE_DHCP,            /* leased from a DHCP server                   */
    IPMODE_STATIC,          /* stored static configuration                 */
    IPMODE_FALLBACK,        /* 192.168.1.200/24 after DHCP time-out         */
    IPMODE_LINKLOCAL        /* 169.254.x.y/16 if the fallback is taken      */
} ip_mode_t;

typedef struct {
    uint8_t   mac[6];
    uint32_t  ip;
    uint32_t  mask;
    uint32_t  gw;
    uint32_t  dns;
    ip_mode_t mode;
    bool      link;
} netif_t;

extern netif_t g_netif;
extern const uint8_t g_mac_bcast[6];

typedef struct {
    uint32_t rx_ip;         /* IPv4 packets accepted       */
    uint32_t rx_udp;        /* UDP datagrams delivered     */
    uint32_t rx_drop;       /* dropped by the stack        */
    uint32_t tx_ip;         /* IPv4 packets sent           */
    uint32_t tx_fail;       /* send failures (no buffer, no ARP entry, no link) */
    uint32_t icmp_echo;     /* echo requests answered      */
} net_stats_t;

extern net_stats_t g_net_stats;

/* Received UDP datagram context */
typedef struct {
    const uint8_t *src_mac;
    uint32_t       src_ip;
    uint32_t       dst_ip;
    uint16_t       src_port;
    uint16_t       dst_port;
    bool           broadcast;   /* sent to a broadcast IP address */
} udp_rx_t;

typedef void (*udp_handler_t)(const udp_rx_t *rx, const uint8_t *data, uint16_t len);

/* ------------------------------------------------------------------ */
/* Byte order helpers (network = big endian)                           */
/* ------------------------------------------------------------------ */
static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static inline uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

/** 16-bit one's complement sum (RFC 1071), not inverted. */
uint32_t net_csum_add(uint32_t sum, const uint8_t *data, uint16_t len);
uint16_t net_csum_fold(uint32_t sum);

/** "a.b.c.d" <-> host order. str buffers must hold 16 bytes. */
void ip_to_str(uint32_t ip, char *buf);
bool str_to_ip(const char *s, uint32_t *ip);
/** "aa:bb:cc:dd:ee:ff" <-> bytes. Buffers must hold 18 bytes. */
void mac_to_str(const uint8_t mac[6], char *buf);
bool str_to_mac(const char *s, uint8_t mac[6]);

bool ip_is_unicast_host(uint32_t ip, uint32_t mask);
bool mask_is_valid(uint32_t mask);

/* ------------------------------------------------------------------ */
/* Stack                                                               */
/* ------------------------------------------------------------------ */
void net_init(const uint8_t mac[6]);

/** Handle one received Ethernet frame (FCS already removed). */
void net_input(const uint8_t *frame, uint16_t len);

/** Link up/down notification from the PHY layer. */
void net_link_change(bool up);

/** Periodic work; call from the main loop as often as possible. */
void net_task(void);

/** Register a handler for a local UDP port (max 4 ports). */
bool udp_bind(uint16_t port, udp_handler_t handler);

/** Get a transmit frame buffer (ETH_BUF_SIZE bytes) or NULL. */
uint8_t *net_tx_buffer(void);

/** Fill the Ethernet header and send `payload_len` bytes at buf+14. */
bool eth_output(uint8_t *buf, const uint8_t dst_mac[6], uint16_t ethertype, uint16_t payload_len);

/** Fill the IPv4 header and send. `dst_mac` NULL = resolve (broadcast, ARP
 *  cache, gateway); on an ARP miss the packet is dropped and an ARP request is
 *  sent instead. */
bool ip_output(uint8_t *buf, uint32_t src_ip, uint32_t dst_ip, const uint8_t *dst_mac,
               uint8_t proto, uint16_t payload_len);

/** Build and send a UDP datagram from `data` (copied). */
bool udp_send(uint32_t src_ip, uint32_t dst_ip, const uint8_t *dst_mac,
              uint16_t src_port, uint16_t dst_port, const void *data, uint16_t len);

/** Reply to a received datagram (to its source MAC/IP/port, from rx->dst_port).
 *  If `as_broadcast`, the reply goes to 255.255.255.255 / ff:ff:..:ff instead. */
bool udp_reply(const udp_rx_t *rx, bool as_broadcast, const void *data, uint16_t len);

#endif /* NET_NET_H */
