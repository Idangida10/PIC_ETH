/**
 * @file    arp.h
 * @brief   ARP (RFC 826) with an 8-entry cache, plus ARP probe/announce used
 *          for address conflict detection (RFC 5227).
 */
#ifndef NET_ARP_H
#define NET_ARP_H

#include <stdint.h>
#include <stdbool.h>

#define ARP_CACHE_SIZE      8u
#define ARP_ENTRY_TTL_S     300u

void arp_init(void);
void arp_flush(void);

/** Handle a received ARP packet (Ethernet payload). */
void arp_input(const uint8_t *pkt, uint16_t len);

/** Cached MAC for `ip`, or NULL. */
const uint8_t *arp_lookup(uint32_t ip);

/** Send a who-has request for `ip` (rate-limited to one per second per IP). */
void arp_request(uint32_t ip);

/** ACD probe: who-has `ip` with sender IP 0.0.0.0. */
void arp_probe(uint32_t ip);

/** Gratuitous ARP announcement of our own address. */
void arp_announce(uint32_t ip);

/** 1 s housekeeping (aging). */
void arp_tick_1s(void);

#endif /* NET_ARP_H */
