/**
 * @file    ipconfig.c
 * @brief   IPv4 address manager.
 *
 * Static configuration: the stored address is used as soon as the link is up
 * (announced with gratuitous ARP).
 *
 * DHCP configuration (default):
 *   link up -> DHCP. If there is no lease NET_DHCP_FALLBACK_S (20 s) after
 *   link-up, the board probes 192.168.1.200 with three ARP probes (RFC 5227,
 *   200 ms apart, 1 s listen window). Free -> it is used with mask /24. Taken
 *   -> a link-local address 169.254.x.y/16 derived from the MAC is probed the
 *   same way (RFC 3927 style), up to 10 candidates. DHCP keeps running in the
 *   background (DISCOVER every NET_DHCP_RETRY_S) and replaces the fallback
 *   address when a lease arrives. A conflict on a fallback/link-local address
 *   in use moves the board to a new link-local address; conflicts on DHCP or
 *   static addresses are answered with a gratuitous ARP (defence).
 */
#include <string.h>
#include "net/ipconfig.h"
#include "net/net.h"
#include "net/arp.h"
#include "net/dhcp.h"
#include "bsp/systick.h"
#include "board_config.h"

#define PROBE_COUNT         3u
#define PROBE_INTERVAL_T    2u      /* x 100 ms */
#define PROBE_LISTEN_T      10u     /* x 100 ms after the first probe */
#define LL_MAX_TRIES        10u
#define DEFEND_INTERVAL_MS  10000u

typedef enum {
    IPC_LINK_DOWN = 0,
    IPC_WAIT,           /* DHCP running, no address yet       */
    IPC_PROBING,        /* ACD on a fallback candidate        */
    IPC_BOUND           /* address in use                     */
} ipc_state_t;

static struct {
    ipc_state_t         state;
    ipconfig_settings_t cfg;
    ipconfig_addr_cb_t  on_address;
    uint32_t            fallback_s;     /* countdown to the fallback address */
    uint32_t            candidate;
    ip_mode_t           cand_mode;
    uint8_t             probe_t;        /* 100 ms ticks since probing started */
    uint8_t             ll_tries;
    uint32_t            last_ip;        /* asked for again on DHCP restart   */
    uint8_t             announce_left;
    uint32_t            last_defend_ms;
} s;

static void clear_address(void)
{
    g_netif.ip = 0u;
    g_netif.mask = 0u;
    g_netif.gw = 0u;
    g_netif.dns = 0u;
    g_netif.mode = IPMODE_NONE;
    arp_flush();
}

static void set_address(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns, ip_mode_t mode)
{
    g_netif.ip = ip;
    g_netif.mask = mask;
    g_netif.gw = gw;
    g_netif.dns = dns;
    g_netif.mode = mode;
    s.last_ip = ip;
    s.state = IPC_BOUND;
    arp_flush();
    arp_announce(ip);
    s.announce_left = 1u;               /* second announcement 1 s later */
    if (s.on_address != NULL) {
        s.on_address();
    }
}

static uint32_t linklocal_candidate(uint8_t attempt)
{
    uint32_t h = 2166136261UL;          /* FNV-1a over MAC + attempt */
    unsigned i;
    for (i = 0u; i < 6u; i++) {
        h = (h ^ g_netif.mac[i]) * 16777619UL;
    }
    h = (h ^ attempt) * 16777619UL;
    /* 169.254.1.0 .. 169.254.254.255 (RFC 3927 2.1) */
    return 0xA9FE0000UL | ((1u + (h % 254u)) << 8) | ((h >> 16) & 0xFFu);
}

static void start_probe(uint32_t ip, ip_mode_t mode)
{
    s.candidate = ip;
    s.cand_mode = mode;
    s.probe_t = 0u;
    s.state = IPC_PROBING;
    arp_probe(ip);
}

static void start_dhcp_wait(void)
{
    clear_address();
    s.state = IPC_WAIT;
    s.fallback_s = NET_DHCP_FALLBACK_S;
    s.ll_tries = 0u;
    dhcp_start(s.last_ip);
}

static void on_dhcp_bound(const dhcp_lease_t *l)
{
    set_address(l->ip, l->mask, l->gw, l->dns, IPMODE_DHCP);
}

static void on_dhcp_lost(void)
{
    if (g_netif.mode == IPMODE_DHCP) {
        clear_address();
        s.state = IPC_WAIT;
        s.fallback_s = NET_DHCP_FALLBACK_S;
    }
}

static void link_up_start(void)
{
    if (s.cfg.use_static) {
        dhcp_stop();
        set_address(s.cfg.ip, s.cfg.mask, s.cfg.gw, 0u, IPMODE_STATIC);
    } else {
        start_dhcp_wait();
    }
}

void ipconfig_init(const ipconfig_settings_t *cfg, ipconfig_addr_cb_t on_address)
{
    memset(&s, 0, sizeof(s));
    s.cfg = *cfg;
    s.on_address = on_address;
    s.state = IPC_LINK_DOWN;
    dhcp_init(on_dhcp_bound, on_dhcp_lost);
    clear_address();
}

void ipconfig_apply(const ipconfig_settings_t *cfg)
{
    s.cfg = *cfg;
    dhcp_stop();
    clear_address();
    if (g_netif.link) {
        link_up_start();
    } else {
        s.state = IPC_LINK_DOWN;
    }
}

void ipconfig_link_change(bool up)
{
    if (up) {
        link_up_start();
    } else {
        dhcp_stop();
        clear_address();
        s.state = IPC_LINK_DOWN;
    }
}

void ipconfig_arp_seen(uint16_t op, uint32_t sender_ip, const uint8_t *sender_mac, uint32_t target_ip)
{
    (void)sender_mac;                   /* own packets are filtered by arp_input() */

    if (s.state == IPC_PROBING) {
        bool conflict = (sender_ip == s.candidate) ||
                        ((op == 1u) && (sender_ip == 0u) && (target_ip == s.candidate));
        if (conflict) {
            if (s.ll_tries < LL_MAX_TRIES) {
                start_probe(linklocal_candidate(s.ll_tries++), IPMODE_LINKLOCAL);
            } else {
                s.state = IPC_WAIT;     /* give up for now; retry later */
                s.fallback_s = 60u;
                s.ll_tries = 0u;
            }
        }
        return;
    }

    if ((s.state == IPC_BOUND) && (g_netif.ip != 0u) && (sender_ip == g_netif.ip)) {
        /* Someone else claims our address */
        if ((g_netif.mode == IPMODE_FALLBACK) || (g_netif.mode == IPMODE_LINKLOCAL)) {
            clear_address();
            s.state = IPC_WAIT;
            start_probe(linklocal_candidate(s.ll_tries++), IPMODE_LINKLOCAL);
        } else if (systick_elapsed(s.last_defend_ms, DEFEND_INTERVAL_MS)) {
            s.last_defend_ms = systick_ms();
            arp_announce(g_netif.ip);
        } else {
            /* keep the address (DHCP/static: administrator problem) */
        }
    }
}

void ipconfig_tick_100ms(void)
{
    if (s.state != IPC_PROBING) {
        return;
    }
    s.probe_t++;
    if ((s.probe_t < (PROBE_COUNT * PROBE_INTERVAL_T)) && ((s.probe_t % PROBE_INTERVAL_T) == 0u)) {
        arp_probe(s.candidate);
    } else if (s.probe_t >= PROBE_LISTEN_T) {
        uint32_t mask = (s.cand_mode == IPMODE_FALLBACK) ? NET_FALLBACK_MASK : 0xFFFF0000UL;
        uint32_t gw   = (s.cand_mode == IPMODE_FALLBACK) ? NET_FALLBACK_GW : 0u;
        set_address(s.candidate, mask, gw, 0u, s.cand_mode);
        s.last_ip = 0u;                 /* do not ask DHCP for the fallback address */
    } else {
        /* listening */
    }
}

void ipconfig_tick_1s(void)
{
    if ((s.state == IPC_BOUND) && (s.announce_left > 0u)) {
        s.announce_left--;
        arp_announce(g_netif.ip);
    }
    if ((s.state == IPC_WAIT) && (s.fallback_s > 0u)) {
        if (--s.fallback_s == 0u) {
            start_probe(NET_FALLBACK_IP, IPMODE_FALLBACK);
        }
    }
}

const char *ipconfig_mode_name(void)
{
    switch (g_netif.mode) {
    case IPMODE_DHCP:      return "dhcp";
    case IPMODE_STATIC:    return "static";
    case IPMODE_FALLBACK:  return "fallback";
    case IPMODE_LINKLOCAL: return "linklocal";
    default:               return "none";
    }
}

bool ipconfig_on_fallback(void)
{
    return (g_netif.mode == IPMODE_FALLBACK) || (g_netif.mode == IPMODE_LINKLOCAL);
}
