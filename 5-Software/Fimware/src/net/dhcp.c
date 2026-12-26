/**
 * @file    dhcp.c
 * @brief   DHCP client, RFC 2131 / RFC 2132 options.
 *
 *  SELECTING  : DISCOVER, retransmit after 4, 8, 16, then every NET_DHCP_RETRY_S
 *  REQUESTING : REQUEST (broadcast, option 50 + 54), retransmit 2, 4, 8 s, then
 *               back to SELECTING
 *  BOUND      : until T1 (option 58, default lease/2)
 *  RENEWING   : unicast REQUEST to the server every 30 s until T2
 *  REBINDING  : broadcast REQUEST every 30 s until the lease expires
 *  Lease expiry or NAK: the address is given up (callback) and SELECTING restarts.
 */
#include <string.h>
#include "net/dhcp.h"
#include "net/net.h"
#include "bsp/systick.h"
#include "board_config.h"

#define DHCP_OP_REQUEST     1u
#define DHCP_OP_REPLY       2u
#define DHCP_MAGIC          0x63825363UL
#define DHCP_FIXED_LEN      240u        /* BOOTP header + magic cookie */
#define DHCP_MIN_LEN        300u        /* BOOTP minimum message size  */
#define DHCP_MSG_MAX        400u

#define DHCPDISCOVER        1u
#define DHCPOFFER           2u
#define DHCPREQUEST         3u
#define DHCPACK             5u
#define DHCPNAK             6u

#define OPT_PAD             0u
#define OPT_MASK            1u
#define OPT_ROUTER          3u
#define OPT_DNS             6u
#define OPT_HOSTNAME        12u
#define OPT_REQ_IP          50u
#define OPT_LEASE           51u
#define OPT_OVERLOAD        52u
#define OPT_MSG_TYPE        53u
#define OPT_SERVER_ID       54u
#define OPT_PARAM_LIST      55u
#define OPT_MAX_SIZE        57u
#define OPT_T1              58u
#define OPT_T2              59u
#define OPT_CLIENT_ID       61u
#define OPT_END             255u

#define RENEW_RETRY_S       30u

typedef enum {
    DHCP_OFF = 0,
    DHCP_SELECTING,
    DHCP_REQUESTING,
    DHCP_BOUND,
    DHCP_RENEWING,
    DHCP_REBINDING
} dhcp_state_t;

static struct {
    dhcp_state_t    state;
    uint32_t        xid;
    uint32_t        requested_ip;
    uint32_t        offered_ip;
    uint32_t        server_id;
    uint8_t         server_mac[6];
    dhcp_lease_t    lease;
    uint32_t        t1_s;
    uint32_t        t2_s;
    uint32_t        bound_s;        /* seconds since the lease was (re)acquired */
    uint32_t        timer_s;        /* seconds until the next retransmission    */
    uint32_t        backoff_s;
    uint8_t         tries;
    uint16_t        secs;           /* 'secs' field: time since acquisition start */
    const char     *hostname;
    dhcp_bound_cb_t on_bound;
    dhcp_lost_cb_t  on_lost;
} s;

static uint8_t s_msg[DHCP_MSG_MAX];

static void dhcp_input(const udp_rx_t *rx, const uint8_t *m, uint16_t len);

static void new_xid(void)
{
    s.xid = core_count() ^ ((uint32_t)g_netif.mac[2] << 24) ^ ((uint32_t)g_netif.mac[3] << 16) ^
            ((uint32_t)g_netif.mac[4] << 8) ^ g_netif.mac[5];
}

static uint8_t *opt_ip(uint8_t *p, uint8_t code, uint32_t ip)
{
    *p++ = code;
    *p++ = 4u;
    wr32(p, ip);
    return p + 4;
}

/* Build a client message into s_msg. Returns its length. */
static uint16_t build(uint8_t type, uint32_t ciaddr, uint32_t req_ip, uint32_t server_id, bool bcast_flag)
{
    uint8_t *m = s_msg;
    uint8_t *p;
    size_t n;

    memset(m, 0, sizeof(s_msg));
    m[0] = DHCP_OP_REQUEST;
    m[1] = 1u;                          /* htype Ethernet */
    m[2] = 6u;                          /* hlen           */
    wr32(&m[4], s.xid);
    wr16(&m[8], s.secs);
    wr16(&m[10], bcast_flag ? 0x8000u : 0u);
    wr32(&m[12], ciaddr);
    memcpy(&m[28], g_netif.mac, 6u);    /* chaddr */
    wr32(&m[236], DHCP_MAGIC);

    p = &m[DHCP_FIXED_LEN];
    *p++ = OPT_MSG_TYPE; *p++ = 1u; *p++ = type;
    *p++ = OPT_CLIENT_ID; *p++ = 7u; *p++ = 1u;
    memcpy(p, g_netif.mac, 6u);
    p += 6;
    if (req_ip != 0u) {
        p = opt_ip(p, OPT_REQ_IP, req_ip);
    }
    if (server_id != 0u) {
        p = opt_ip(p, OPT_SERVER_ID, server_id);
    }
    *p++ = OPT_MAX_SIZE; *p++ = 2u;
    wr16(p, (uint16_t)ETH_MTU);
    p += 2;
    if (s.hostname != NULL) {
        n = strlen(s.hostname);
        if (n > 32u) {
            n = 32u;
        }
        if (n > 0u) {
            *p++ = OPT_HOSTNAME;
            *p++ = (uint8_t)n;
            memcpy(p, s.hostname, n);
            p += n;
        }
    }
    *p++ = OPT_PARAM_LIST; *p++ = 6u;
    *p++ = OPT_MASK; *p++ = OPT_ROUTER; *p++ = OPT_DNS;
    *p++ = OPT_LEASE; *p++ = OPT_T1; *p++ = OPT_T2;
    *p++ = OPT_END;

    n = (size_t)(p - m);
    return (uint16_t)((n < DHCP_MIN_LEN) ? DHCP_MIN_LEN : n);
}

static void send_discover(void)
{
    uint16_t len = build(DHCPDISCOVER, 0u, s.requested_ip, 0u, true);
    (void)udp_send(0u, IP_BROADCAST, g_mac_bcast, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, s_msg, len);
}

static void send_request_selecting(void)
{
    uint16_t len = build(DHCPREQUEST, 0u, s.offered_ip, s.server_id, true);
    (void)udp_send(0u, IP_BROADCAST, g_mac_bcast, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, s_msg, len);
}

static void send_request_renew(bool rebinding)
{
    uint16_t len = build(DHCPREQUEST, s.lease.ip, 0u, 0u, false);
    if (rebinding) {
        (void)udp_send(s.lease.ip, IP_BROADCAST, g_mac_bcast, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, s_msg, len);
    } else {
        /* unicast to the server through the MAC the ACK came from */
        (void)udp_send(s.lease.ip, s.lease.server, s.server_mac, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, s_msg, len);
    }
}

static void enter_selecting(void)
{
    s.state = DHCP_SELECTING;
    new_xid();
    s.secs = 0u;
    s.tries = 0u;
    s.backoff_s = 4u;
    s.timer_s = s.backoff_s;
    send_discover();
}

void dhcp_init(dhcp_bound_cb_t on_bound, dhcp_lost_cb_t on_lost)
{
    memset(&s, 0, sizeof(s));
    s.on_bound = on_bound;
    s.on_lost = on_lost;
    (void)udp_bind(DHCP_CLIENT_PORT, dhcp_input);
}

void dhcp_set_hostname(const char *name)
{
    s.hostname = name;
}

void dhcp_start(uint32_t requested_ip)
{
    s.requested_ip = requested_ip;
    memset(&s.lease, 0, sizeof(s.lease));
    enter_selecting();
}

void dhcp_stop(void)
{
    s.state = DHCP_OFF;
}

bool dhcp_is_bound(void)
{
    return (s.state == DHCP_BOUND) || (s.state == DHCP_RENEWING) || (s.state == DHCP_REBINDING);
}

uint32_t dhcp_server(void)
{
    return dhcp_is_bound() ? s.lease.server : 0u;
}

uint32_t dhcp_lease_remaining_s(void)
{
    if (!dhcp_is_bound()) {
        return 0u;
    }
    if (s.lease.lease_s == 0xFFFFFFFFUL) {
        return 0xFFFFFFFFUL;
    }
    return (s.bound_s < s.lease.lease_s) ? (s.lease.lease_s - s.bound_s) : 0u;
}

static void lose_lease(bool ask_same_ip)
{
    bool was_bound = dhcp_is_bound();
    s.requested_ip = ask_same_ip ? s.lease.ip : 0u;
    memset(&s.lease, 0, sizeof(s.lease));
    s.state = DHCP_OFF;
    if (was_bound && (s.on_lost != NULL)) {
        s.on_lost();
    }
    enter_selecting();
}

void dhcp_tick_1s(void)
{
    if (s.state == DHCP_OFF) {
        return;
    }
    if (s.secs < 0xFFFFu) {
        s.secs++;
    }

    switch (s.state) {
    case DHCP_SELECTING:
        if ((s.timer_s == 0u) || (--s.timer_s == 0u)) {
            send_discover();
            s.backoff_s *= 2u;
            if (s.backoff_s > NET_DHCP_RETRY_S) {
                s.backoff_s = NET_DHCP_RETRY_S;
            }
            s.timer_s = s.backoff_s;
        }
        break;

    case DHCP_REQUESTING:
        if ((s.timer_s == 0u) || (--s.timer_s == 0u)) {
            if (++s.tries >= 4u) {
                enter_selecting();      /* no ACK: start over */
            } else {
                send_request_selecting();
                s.timer_s = (uint32_t)2u << s.tries;   /* 4, 8, 16 s */
            }
        }
        break;

    case DHCP_BOUND:
    case DHCP_RENEWING:
    case DHCP_REBINDING:
        if (s.lease.lease_s == 0xFFFFFFFFUL) {
            break;                      /* infinite lease */
        }
        s.bound_s++;
        if (s.bound_s >= s.lease.lease_s) {
            lose_lease(true);
        } else if (s.bound_s >= s.t2_s) {
            if (s.state != DHCP_REBINDING) {
                s.state = DHCP_REBINDING;
                s.timer_s = 0u;
            }
            if ((s.timer_s == 0u) || (--s.timer_s == 0u)) {
                send_request_renew(true);
                s.timer_s = RENEW_RETRY_S;
            }
        } else if (s.bound_s >= s.t1_s) {
            if (s.state != DHCP_RENEWING) {
                s.state = DHCP_RENEWING;
                new_xid();
                s.timer_s = 0u;
            }
            if ((s.timer_s == 0u) || (--s.timer_s == 0u)) {
                send_request_renew(false);
                s.timer_s = RENEW_RETRY_S;
            }
        } else {
            /* bound, nothing to do */
        }
        break;

    default:
        break;
    }
}

/* Parsed reply options */
typedef struct {
    uint8_t  type;
    uint32_t server_id;
    uint32_t mask;
    uint32_t router;
    uint32_t dns;
    uint32_t lease;
    uint32_t t1;
    uint32_t t2;
} dhcp_opts_t;

static bool parse_options(const uint8_t *p, uint16_t len, dhcp_opts_t *o)
{
    uint16_t i = 0u;
    memset(o, 0, sizeof(*o));
    while (i < len) {
        uint8_t code = p[i++];
        uint8_t olen;
        const uint8_t *v;
        if (code == OPT_PAD) {
            continue;
        }
        if (code == OPT_END) {
            return true;
        }
        if (i >= len) {
            return false;
        }
        olen = p[i++];
        if ((uint16_t)(i + olen) > len) {
            return false;
        }
        v = &p[i];
        switch (code) {
        case OPT_MSG_TYPE:  if (olen >= 1u) { o->type = v[0]; } break;
        case OPT_SERVER_ID: if (olen >= 4u) { o->server_id = rd32(v); } break;
        case OPT_MASK:      if (olen >= 4u) { o->mask = rd32(v); } break;
        case OPT_ROUTER:    if (olen >= 4u) { o->router = rd32(v); } break;
        case OPT_DNS:       if (olen >= 4u) { o->dns = rd32(v); } break;
        case OPT_LEASE:     if (olen >= 4u) { o->lease = rd32(v); } break;
        case OPT_T1:        if (olen >= 4u) { o->t1 = rd32(v); } break;
        case OPT_T2:        if (olen >= 4u) { o->t2 = rd32(v); } break;
        default:            break;      /* option overload (52) not used by common servers */
        }
        i = (uint16_t)(i + olen);
    }
    return true;
}

static void accept_ack(const uint8_t *src_mac, uint32_t yiaddr, const dhcp_opts_t *o)
{
    dhcp_lease_t l;

    memset(&l, 0, sizeof(l));
    l.ip = yiaddr;
    l.mask = (o->mask != 0u) ? o->mask : 0xFFFFFF00UL;
    l.gw = o->router;
    l.dns = o->dns;
    l.server = (o->server_id != 0u) ? o->server_id : s.server_id;
    l.lease_s = (o->lease != 0u) ? o->lease : 3600u;

    if (!mask_is_valid(l.mask) || !ip_is_unicast_host(l.ip, l.mask)) {
        return;                         /* nonsense lease: ignore */
    }

    s.lease = l;
    memcpy(s.server_mac, src_mac, 6u);
    if (l.lease_s == 0xFFFFFFFFUL) {
        s.t1_s = 0xFFFFFFFFUL;
        s.t2_s = 0xFFFFFFFFUL;
    } else {
        s.t1_s = ((o->t1 != 0u) && (o->t1 < l.lease_s)) ? o->t1 : (l.lease_s / 2u);
        s.t2_s = ((o->t2 != 0u) && (o->t2 < l.lease_s) && (o->t2 > s.t1_s)) ? o->t2
                 : (uint32_t)(((uint64_t)l.lease_s * 7u) / 8u);
    }
    s.bound_s = 0u;
    s.state = DHCP_BOUND;
    s.requested_ip = l.ip;
    if (s.on_bound != NULL) {
        s.on_bound(&s.lease);
    }
}

static void dhcp_input(const udp_rx_t *rx, const uint8_t *m, uint16_t len)
{
    dhcp_opts_t o;
    uint32_t yiaddr;

    if ((s.state == DHCP_OFF) || (s.state == DHCP_BOUND) || (len < DHCP_FIXED_LEN) ||
        (m[0] != DHCP_OP_REPLY) || (rd32(&m[4]) != s.xid) ||
        (memcmp(&m[28], g_netif.mac, 6u) != 0) || (rd32(&m[236]) != DHCP_MAGIC)) {
        return;
    }
    if (!parse_options(&m[DHCP_FIXED_LEN], (uint16_t)(len - DHCP_FIXED_LEN), &o)) {
        return;
    }
    yiaddr = rd32(&m[16]);

    switch (s.state) {
    case DHCP_SELECTING:
        if ((o.type == DHCPOFFER) && (o.server_id != 0u) && (yiaddr != 0u)) {
            s.offered_ip = yiaddr;
            s.server_id = o.server_id;
            s.state = DHCP_REQUESTING;
            s.tries = 0u;
            s.timer_s = 2u;
            send_request_selecting();
        }
        break;

    case DHCP_REQUESTING:
        if ((o.server_id != 0u) && (o.server_id != s.server_id)) {
            break;                      /* reply from a server we did not select */
        }
        if ((o.type == DHCPACK) && (yiaddr == s.offered_ip)) {
            accept_ack(rx->src_mac, yiaddr, &o);
        } else if (o.type == DHCPNAK) {
            s.requested_ip = 0u;
            enter_selecting();
        }
        break;

    case DHCP_RENEWING:
    case DHCP_REBINDING:
        if ((o.type == DHCPACK) && (yiaddr == s.lease.ip)) {
            accept_ack(rx->src_mac, yiaddr, &o);
        } else if (o.type == DHCPNAK) {
            lose_lease(false);
        }
        break;

    default:
        break;
    }
}
