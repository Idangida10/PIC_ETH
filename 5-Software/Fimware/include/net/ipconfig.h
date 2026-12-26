/**
 * @file    ipconfig.h
 * @brief   IPv4 address management: static / DHCP, fallback 192.168.1.200/24,
 *          link-local 169.254.x.y/16, address conflict detection (ARP probes).
 */
#ifndef NET_IPCONFIG_H
#define NET_IPCONFIG_H

#include <stdint.h>
#include <stdbool.h>

typedef struct {
    bool     use_static;
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
} ipconfig_settings_t;

typedef void (*ipconfig_addr_cb_t)(void);

void ipconfig_init(const ipconfig_settings_t *cfg, ipconfig_addr_cb_t on_address);

/** Replace the settings and restart address configuration now. */
void ipconfig_apply(const ipconfig_settings_t *cfg);

void ipconfig_link_change(bool up);

/** Called by ARP for every received ARP packet (conflict detection). */
void ipconfig_arp_seen(uint16_t op, uint32_t sender_ip, const uint8_t *sender_mac, uint32_t target_ip);

/** 100 ms timer (probe pacing) and 1 s timer (DHCP fallback timing). */
void ipconfig_tick_100ms(void);
void ipconfig_tick_1s(void);

const char *ipconfig_mode_name(void);

/** true if the DHCP fallback (or link-local) address is in use. */
bool ipconfig_on_fallback(void);

#endif /* NET_IPCONFIG_H */
