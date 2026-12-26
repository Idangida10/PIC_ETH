/**
 * @file    dhcp.h
 * @brief   DHCP client (RFC 2131): DISCOVER/OFFER/REQUEST/ACK, renew at T1,
 *          rebind at T2, lease expiry.
 */
#ifndef NET_DHCP_H
#define NET_DHCP_H

#include <stdint.h>
#include <stdbool.h>

#define DHCP_CLIENT_PORT    68u
#define DHCP_SERVER_PORT    67u

typedef struct {
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
    uint32_t dns;
    uint32_t server;
    uint32_t lease_s;
} dhcp_lease_t;

/** Callbacks into the address manager */
typedef void (*dhcp_bound_cb_t)(const dhcp_lease_t *lease);
typedef void (*dhcp_lost_cb_t)(void);

void dhcp_init(dhcp_bound_cb_t on_bound, dhcp_lost_cb_t on_lost);

/** Host name sent as option 12 (pointer must stay valid). */
void dhcp_set_hostname(const char *name);

/** Start (or restart) address acquisition. `requested_ip` (0 = none) is sent
 *  as option 50 so the server can hand back the previous address. */
void dhcp_start(uint32_t requested_ip);
void dhcp_stop(void);

/** 1 s timer: retransmissions, T1/T2/lease handling. */
void dhcp_tick_1s(void);

bool     dhcp_is_bound(void);
uint32_t dhcp_server(void);
uint32_t dhcp_lease_remaining_s(void);

#endif /* NET_DHCP_H */
