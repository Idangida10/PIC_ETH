/**
 * @file    net.c
 * @brief   Stack core: Ethernet II, IPv4 (RFC 791), ICMP echo (RFC 792),
 *          UDP (RFC 768), helpers, timers.
 */
#include <string.h>
#include "net/net.h"
#include "net/arp.h"
#include "net/dhcp.h"
#include "net/ipconfig.h"
#include "drivers/eth_mac.h"
#include "bsp/systick.h"

#define UDP_BIND_MAX    4u
#define IP_DEFAULT_TTL  64u

netif_t      g_netif;
net_stats_t  g_net_stats;
const uint8_t g_mac_bcast[6] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };

static struct {
    uint16_t      port;
    udp_handler_t handler;
} s_udp_bind[UDP_BIND_MAX];

static uint16_t s_ip_id;
static uint32_t s_t_100ms;
static uint32_t s_t_1s;

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */
uint32_t net_csum_add(uint32_t sum, const uint8_t *data, uint16_t len)
{
    while (len > 1u) {
        sum += ((uint32_t)data[0] << 8) | data[1];
        data += 2;
        len = (uint16_t)(len - 2u);
    }
    if (len != 0u) {
        sum += (uint32_t)data[0] << 8;
    }
    return sum;
}

uint16_t net_csum_fold(uint32_t sum)
{
    while ((sum >> 16) != 0u) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16_t)sum;
}

static void put_dec(char **p, unsigned v)
{
    char tmp[4];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while ((v != 0u) && (n < 3));
    while (n > 0) {
        *(*p)++ = tmp[--n];
    }
}

void ip_to_str(uint32_t ip, char *buf)
{
    char *p = buf;
    put_dec(&p, (ip >> 24) & 0xFFu); *p++ = '.';
    put_dec(&p, (ip >> 16) & 0xFFu); *p++ = '.';
    put_dec(&p, (ip >> 8) & 0xFFu);  *p++ = '.';
    put_dec(&p, ip & 0xFFu);
    *p = '\0';
}

bool str_to_ip(const char *s, uint32_t *ip)
{
    uint32_t v = 0u;
    unsigned part;
    for (part = 0u; part < 4u; part++) {
        unsigned n = 0u;
        unsigned digits = 0u;
        while ((*s >= '0') && (*s <= '9')) {
            n = n * 10u + (unsigned)(*s - '0');
            s++;
            if ((++digits > 3u) || (n > 255u)) {
                return false;
            }
        }
        if (digits == 0u) {
            return false;
        }
        v = (v << 8) | n;
        if (part < 3u) {
            if (*s != '.') {
                return false;
            }
            s++;
        }
    }
    if (*s != '\0') {
        return false;
    }
    *ip = v;
    return true;
}

void mac_to_str(const uint8_t mac[6], char *buf)
{
    static const char hex[] = "0123456789abcdef";
    unsigned i;
    for (i = 0u; i < 6u; i++) {
        *buf++ = hex[mac[i] >> 4];
        *buf++ = hex[mac[i] & 0x0Fu];
        if (i < 5u) {
            *buf++ = ':';
        }
    }
    *buf = '\0';
}

static int hexval(char c)
{
    if ((c >= '0') && (c <= '9')) { return c - '0'; }
    if ((c >= 'a') && (c <= 'f')) { return c - 'a' + 10; }
    if ((c >= 'A') && (c <= 'F')) { return c - 'A' + 10; }
    return -1;
}

bool str_to_mac(const char *s, uint8_t mac[6])
{
    unsigned i;
    for (i = 0u; i < 6u; i++) {
        int h = hexval(s[0]);
        int l = (h >= 0) ? hexval(s[1]) : -1;
        if (l < 0) {
            return false;
        }
        mac[i] = (uint8_t)((h << 4) | l);
        s += 2;
        if (i < 5u) {
            if ((*s != ':') && (*s != '-')) {
                return false;
            }
            s++;
        }
    }
    return *s == '\0';
}

bool mask_is_valid(uint32_t mask)
{
    uint32_t inv = ~mask;
    /* contiguous ones from the top: ~mask + 1 is a power of two; /0 and /32 refused */
    return (mask != 0u) && (mask != 0xFFFFFFFFUL) && ((inv & (inv + 1u)) == 0u);
}

bool ip_is_unicast_host(uint32_t ip, uint32_t mask)
{
    uint32_t first = ip >> 24;
    if ((first == 0u) || (first == 127u) || (first >= 224u)) {
        return false;                   /* this-net, loopback, multicast, reserved */
    }
    if (mask_is_valid(mask)) {
        uint32_t host = ip & ~mask;
        if ((host == 0u) || (host == ~mask)) {
            return false;               /* network or broadcast address */
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Init / binding / timers                                             */
/* ------------------------------------------------------------------ */
void net_init(const uint8_t mac[6])
{
    memset(&g_netif, 0, sizeof(g_netif));
    memcpy(g_netif.mac, mac, 6u);
    memset(&g_net_stats, 0, sizeof(g_net_stats));
    memset(s_udp_bind, 0, sizeof(s_udp_bind));
    s_ip_id = (uint16_t)(core_count() ^ ((uint32_t)mac[4] << 8) ^ mac[5]);
    s_t_100ms = systick_ms();
    s_t_1s = systick_ms();
    arp_init();
}

bool udp_bind(uint16_t port, udp_handler_t handler)
{
    unsigned i;
    for (i = 0u; i < UDP_BIND_MAX; i++) {
        if (s_udp_bind[i].port == 0u) {
            s_udp_bind[i].port = port;
            s_udp_bind[i].handler = handler;
            return true;
        }
    }
    return false;
}

void net_link_change(bool up)
{
    g_netif.link = up;
    if (!up) {
        arp_flush();
    }
    ipconfig_link_change(up);
}

void net_task(void)
{
    if (systick_every(&s_t_100ms, 100u)) {
        ipconfig_tick_100ms();
    }
    if (systick_every(&s_t_1s, 1000u)) {
        arp_tick_1s();
        dhcp_tick_1s();
        ipconfig_tick_1s();
    }
}

/* ------------------------------------------------------------------ */
/* Output                                                              */
/* ------------------------------------------------------------------ */
uint8_t *net_tx_buffer(void)
{
    uint8_t *b = g_netif.link ? eth_mac_tx_buffer() : NULL;
    if (b == NULL) {
        g_net_stats.tx_fail++;
    }
    return b;
}

bool eth_output(uint8_t *buf, const uint8_t dst_mac[6], uint16_t ethertype, uint16_t payload_len)
{
    memcpy(&buf[0], dst_mac, 6u);
    memcpy(&buf[6], g_netif.mac, 6u);
    wr16(&buf[12], ethertype);
    if (!eth_mac_tx_send((uint16_t)(ETH_HDR_LEN + payload_len))) {
        g_net_stats.tx_fail++;
        return false;
    }
    return true;
}

static bool is_broadcast_ip(uint32_t ip)
{
    if (ip == IP_BROADCAST) {
        return true;
    }
    return (g_netif.ip != 0u) && mask_is_valid(g_netif.mask) &&
           ((ip & g_netif.mask) == (g_netif.ip & g_netif.mask)) &&
           ((ip | g_netif.mask) == IP_BROADCAST);
}

bool ip_output(uint8_t *buf, uint32_t src_ip, uint32_t dst_ip, const uint8_t *dst_mac,
               uint8_t proto, uint16_t payload_len)
{
    uint8_t *ip = &buf[ETH_HDR_LEN];
    uint16_t total = (uint16_t)(IP_HDR_LEN + payload_len);

    if (dst_mac == NULL) {
        if (is_broadcast_ip(dst_ip)) {
            dst_mac = g_mac_bcast;
        } else {
            uint32_t hop = dst_ip;
            if (((dst_ip & g_netif.mask) != (g_netif.ip & g_netif.mask)) && (g_netif.gw != 0u)) {
                hop = g_netif.gw;
            }
            dst_mac = arp_lookup(hop);
            if (dst_mac == NULL) {
                arp_request(hop);       /* reuses this buffer; the packet is dropped */
                g_net_stats.tx_fail++;
                return false;
            }
        }
    }

    ip[0] = 0x45u;                      /* IPv4, 20-byte header */
    ip[1] = 0u;
    wr16(&ip[2], total);
    wr16(&ip[4], s_ip_id++);
    wr16(&ip[6], 0x4000u);              /* DF, no fragments */
    ip[8] = IP_DEFAULT_TTL;
    ip[9] = proto;
    wr16(&ip[10], 0u);
    wr32(&ip[12], src_ip);
    wr32(&ip[16], dst_ip);
    wr16(&ip[10], (uint16_t)~net_csum_fold(net_csum_add(0u, ip, IP_HDR_LEN)));

    if (!eth_output(buf, dst_mac, ETHERTYPE_IPV4, total)) {
        return false;
    }
    g_net_stats.tx_ip++;
    return true;
}

static uint32_t pseudo_sum(uint32_t src, uint32_t dst, uint8_t proto, uint16_t len)
{
    uint32_t s = 0u;
    s += (src >> 16) + (src & 0xFFFFu);
    s += (dst >> 16) + (dst & 0xFFFFu);
    s += proto;
    s += len;
    return s;
}

bool udp_send(uint32_t src_ip, uint32_t dst_ip, const uint8_t *dst_mac,
              uint16_t src_port, uint16_t dst_port, const void *data, uint16_t len)
{
    uint8_t *buf;
    uint8_t *udp;
    uint16_t ulen = (uint16_t)(UDP_HDR_LEN + len);
    uint16_t cs;

    if (len > UDP_MAX_PAYLOAD) {
        g_net_stats.tx_fail++;
        return false;
    }
    buf = net_tx_buffer();
    if (buf == NULL) {
        return false;
    }
    udp = &buf[ETH_HDR_LEN + IP_HDR_LEN];
    wr16(&udp[0], src_port);
    wr16(&udp[2], dst_port);
    wr16(&udp[4], ulen);
    wr16(&udp[6], 0u);
    if (len != 0u) {
        memcpy(&udp[UDP_HDR_LEN], data, len);
    }
    cs = (uint16_t)~net_csum_fold(net_csum_add(pseudo_sum(src_ip, dst_ip, IP_PROTO_UDP, ulen), udp, ulen));
    wr16(&udp[6], (cs == 0u) ? 0xFFFFu : cs);

    return ip_output(buf, src_ip, dst_ip, dst_mac, IP_PROTO_UDP, ulen);
}

bool udp_reply(const udp_rx_t *rx, bool as_broadcast, const void *data, uint16_t len)
{
    if (as_broadcast) {
        return udp_send(g_netif.ip, IP_BROADCAST, g_mac_bcast, rx->dst_port, rx->src_port, data, len);
    }
    /* Reply at layer 2 to the frame's source MAC (the sender, or the router
     * that forwarded the request): no ARP lookup needed. */
    return udp_send(g_netif.ip, rx->src_ip, rx->src_mac, rx->dst_port, rx->src_port, data, len);
}

/* ------------------------------------------------------------------ */
/* Input                                                               */
/* ------------------------------------------------------------------ */
static void icmp_input(const uint8_t *src_mac, const uint8_t *iph, const uint8_t *icmp, uint16_t len)
{
    uint8_t *buf;
    uint8_t *out;
    uint16_t cs;

    if ((len < ICMP_HDR_LEN) || (icmp[0] != 8u) || (icmp[1] != 0u)) {
        return;                         /* only echo request (type 8 code 0) */
    }
    if (net_csum_fold(net_csum_add(0u, icmp, len)) != 0xFFFFu) {
        g_net_stats.rx_drop++;
        return;
    }
    buf = net_tx_buffer();
    if (buf == NULL) {
        return;
    }
    out = &buf[NET_IP_PAYLOAD_OFS];
    memcpy(out, icmp, len);
    out[0] = 0u;                        /* echo reply */
    wr16(&out[2], 0u);
    cs = (uint16_t)~net_csum_fold(net_csum_add(0u, out, len));
    wr16(&out[2], cs);
    if (ip_output(buf, g_netif.ip, rd32(&iph[12]), src_mac, IP_PROTO_ICMP, len)) {
        g_net_stats.icmp_echo++;
    }
}

static void udp_input(const uint8_t *src_mac, const uint8_t *iph, const uint8_t *udp, uint16_t len,
                      bool broadcast)
{
    udp_rx_t rx;
    uint16_t ulen;
    unsigned i;

    if (len < UDP_HDR_LEN) {
        g_net_stats.rx_drop++;
        return;
    }
    ulen = rd16(&udp[4]);
    if ((ulen < UDP_HDR_LEN) || (ulen > len)) {
        g_net_stats.rx_drop++;
        return;
    }
    rx.src_mac  = src_mac;
    rx.src_ip   = rd32(&iph[12]);
    rx.dst_ip   = rd32(&iph[16]);
    rx.src_port = rd16(&udp[0]);
    rx.dst_port = rd16(&udp[2]);
    rx.broadcast = broadcast;

    if (rd16(&udp[6]) != 0u) {          /* checksum present: verify */
        uint32_t s = pseudo_sum(rx.src_ip, rx.dst_ip, IP_PROTO_UDP, ulen);
        if (net_csum_fold(net_csum_add(s, udp, ulen)) != 0xFFFFu) {
            g_net_stats.rx_drop++;
            return;
        }
    }

    for (i = 0u; i < UDP_BIND_MAX; i++) {
        if ((s_udp_bind[i].port == rx.dst_port) && (s_udp_bind[i].handler != NULL)) {
            g_net_stats.rx_udp++;
            s_udp_bind[i].handler(&rx, &udp[UDP_HDR_LEN], (uint16_t)(ulen - UDP_HDR_LEN));
            return;
        }
    }
    g_net_stats.rx_drop++;              /* no listener */
}

static void ip_input(const uint8_t *src_mac, const uint8_t *ip, uint16_t len)
{
    uint16_t ihl;
    uint16_t total;
    uint32_t dst;
    bool bcast;

    if (len < IP_HDR_LEN) {
        g_net_stats.rx_drop++;
        return;
    }
    ihl = (uint16_t)((ip[0] & 0x0Fu) * 4u);
    total = rd16(&ip[2]);
    if (((ip[0] >> 4) != 4u) || (ihl < IP_HDR_LEN) || (total < ihl) || (total > len)) {
        g_net_stats.rx_drop++;
        return;
    }
    if (net_csum_fold(net_csum_add(0u, ip, ihl)) != 0xFFFFu) {
        g_net_stats.rx_drop++;
        return;
    }
    if ((rd16(&ip[6]) & 0x3FFFu) != 0u) {   /* MF set or fragment offset: not supported */
        g_net_stats.rx_drop++;
        return;
    }

    dst = rd32(&ip[16]);
    bcast = is_broadcast_ip(dst);
    if (!bcast && (dst != g_netif.ip)) {
        /* DHCP replies may be unicast to the offered address, which is not ours
         * yet (no address, or a fallback address): accept UDP to port 68. */
        bool dhcp_reply = (ip[9] == IP_PROTO_UDP) && (total >= (uint16_t)(ihl + UDP_HDR_LEN)) &&
                          (rd16(&ip[ihl + 2u]) == 68u);
        if (!dhcp_reply) {
            g_net_stats.rx_drop++;
            return;
        }
    }
    g_net_stats.rx_ip++;

    switch (ip[9]) {
    case IP_PROTO_ICMP:
        if (!bcast && (g_netif.ip != 0u)) {     /* no replies to broadcast pings */
            icmp_input(src_mac, ip, &ip[ihl], (uint16_t)(total - ihl));
        }
        break;
    case IP_PROTO_UDP:
        udp_input(src_mac, ip, &ip[ihl], (uint16_t)(total - ihl), bcast);
        break;
    default:
        g_net_stats.rx_drop++;
        break;
    }
}

void net_input(const uint8_t *frame, uint16_t len)
{
    uint16_t type;

    if (len < ETH_HDR_LEN) {
        return;
    }
    type = rd16(&frame[12]);
    if (type == ETHERTYPE_ARP) {
        arp_input(&frame[ETH_HDR_LEN], (uint16_t)(len - ETH_HDR_LEN));
    } else if (type == ETHERTYPE_IPV4) {
        ip_input(&frame[6], &frame[ETH_HDR_LEN], (uint16_t)(len - ETH_HDR_LEN));
    } else {
        /* other EtherTypes (IPv6, LLDP, ...) ignored */
    }
}
