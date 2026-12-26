/**
 * @file    arp.c
 * @brief   ARP for IPv4 over Ethernet (RFC 826), cache with aging, probe and
 *          announce packets for address conflict detection (RFC 5227).
 */
#include <string.h>
#include "net/arp.h"
#include "net/net.h"
#include "net/ipconfig.h"
#include "bsp/systick.h"

#define ARP_PKT_LEN     28u
#define ARP_OP_REQUEST  1u
#define ARP_OP_REPLY    2u

typedef struct {
    uint32_t ip;            /* 0 = free */
    uint8_t  mac[6];
    uint16_t age_s;
} arp_entry_t;

static arp_entry_t s_cache[ARP_CACHE_SIZE];

/* Request rate limit (one outstanding target at a time is enough here) */
static uint32_t s_last_req_ip;
static uint32_t s_last_req_ms;

void arp_init(void)
{
    arp_flush();
    s_last_req_ip = 0u;
    s_last_req_ms = 0u;
}

void arp_flush(void)
{
    memset(s_cache, 0, sizeof(s_cache));
}

static arp_entry_t *find(uint32_t ip)
{
    unsigned i;
    for (i = 0u; i < ARP_CACHE_SIZE; i++) {
        if ((s_cache[i].ip != 0u) && (s_cache[i].ip == ip)) {
            return &s_cache[i];
        }
    }
    return NULL;
}

static void update(uint32_t ip, const uint8_t *mac, bool create)
{
    arp_entry_t *e = find(ip);
    unsigned i;

    if ((e == NULL) && create) {
        /* free slot, else the oldest entry */
        e = &s_cache[0];
        for (i = 0u; i < ARP_CACHE_SIZE; i++) {
            if (s_cache[i].ip == 0u) {
                e = &s_cache[i];
                break;
            }
            if (s_cache[i].age_s > e->age_s) {
                e = &s_cache[i];
            }
        }
    }
    if (e != NULL) {
        e->ip = ip;
        memcpy(e->mac, mac, 6u);
        e->age_s = 0u;
    }
}

const uint8_t *arp_lookup(uint32_t ip)
{
    arp_entry_t *e = find(ip);
    return (e != NULL) ? e->mac : NULL;
}

static void send_arp(uint16_t op, const uint8_t *dst_mac, const uint8_t *tha,
                     uint32_t spa, uint32_t tpa)
{
    uint8_t *buf = net_tx_buffer();
    uint8_t *p;
    if (buf == NULL) {
        return;
    }
    p = &buf[ETH_HDR_LEN];
    wr16(&p[0], 1u);                    /* hardware type: Ethernet */
    wr16(&p[2], ETHERTYPE_IPV4);        /* protocol type: IPv4 */
    p[4] = 6u;
    p[5] = 4u;
    wr16(&p[6], op);
    memcpy(&p[8], g_netif.mac, 6u);     /* sender hardware address */
    wr32(&p[14], spa);                  /* sender protocol address */
    memcpy(&p[18], tha, 6u);            /* target hardware address */
    wr32(&p[24], tpa);                  /* target protocol address */
    (void)eth_output(buf, dst_mac, ETHERTYPE_ARP, ARP_PKT_LEN);
}

void arp_request(uint32_t ip)
{
    static const uint8_t zero[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
    if ((ip == s_last_req_ip) && !systick_elapsed(s_last_req_ms, 1000u)) {
        return;
    }
    s_last_req_ip = ip;
    s_last_req_ms = systick_ms();
    send_arp(ARP_OP_REQUEST, g_mac_bcast, zero, g_netif.ip, ip);
}

void arp_probe(uint32_t ip)
{
    static const uint8_t zero[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
    send_arp(ARP_OP_REQUEST, g_mac_bcast, zero, 0u, ip);
}

void arp_announce(uint32_t ip)
{
    static const uint8_t zero[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
    send_arp(ARP_OP_REQUEST, g_mac_bcast, zero, ip, ip);
}

void arp_input(const uint8_t *p, uint16_t len)
{
    uint16_t op;
    uint32_t spa;
    uint32_t tpa;
    const uint8_t *sha;

    if ((len < ARP_PKT_LEN) || (rd16(&p[0]) != 1u) || (rd16(&p[2]) != ETHERTYPE_IPV4) ||
        (p[4] != 6u) || (p[5] != 4u)) {
        return;
    }
    op  = rd16(&p[6]);
    sha = &p[8];
    spa = rd32(&p[14]);
    tpa = rd32(&p[24]);

    if (memcmp(sha, g_netif.mac, 6u) == 0) {
        return;                         /* our own packet */
    }

    /* Conflict detection (probing / defending) */
    ipconfig_arp_seen(op, spa, sha, tpa);

    if ((spa == 0u) || (g_netif.ip == 0u)) {
        return;                         /* probe, or we have no address yet */
    }

    /* RFC 826: update an existing entry; create one if the packet is for us */
    update(spa, sha, tpa == g_netif.ip);

    if ((op == ARP_OP_REQUEST) && (tpa == g_netif.ip)) {
        send_arp(ARP_OP_REPLY, sha, sha, g_netif.ip, spa);
    }
}

void arp_tick_1s(void)
{
    unsigned i;
    for (i = 0u; i < ARP_CACHE_SIZE; i++) {
        if (s_cache[i].ip != 0u) {
            if (++s_cache[i].age_s >= ARP_ENTRY_TTL_S) {
                s_cache[i].ip = 0u;
            }
        }
    }
}
