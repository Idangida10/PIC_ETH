/**
 * @file    eth_mac.h
 * @brief   PIC32MZ Ethernet controller (EMAC + DMA) in RMII mode, polled.
 */
#ifndef DRIVERS_ETH_MAC_H
#define DRIVERS_ETH_MAC_H

#include <stdint.h>
#include <stdbool.h>

#define ETH_FRAME_MAX       1518u       /* without VLAN tag, with FCS        */
#define ETH_BUF_SIZE        1536u       /* = ETHCON2.RXBUF_SZ * 16            */
#define ETH_RX_DESC_COUNT   16u
#define ETH_TX_DESC_COUNT   4u

typedef struct {
    uint32_t rx_frames;     /* good frames delivered to the stack            */
    uint32_t rx_dropped;    /* frames dropped (errors, multi-buffer, size)   */
    uint32_t rx_errors;     /* frames with CRC/code/length errors            */
    uint32_t tx_frames;     /* frames queued for transmission                */
    uint32_t tx_busy;       /* send attempts with no free descriptor         */
} eth_stats_t;

/** Read the MAC address pre-loaded by Microchip into EMAC1SA0..2 at reset
 *  (Microchip OUI). Call before eth_mac_init() overwrites the registers. */
void eth_mac_factory_address(uint8_t mac[6]);

/** Enable the Ethernet controller and the MII management block (MDC =
 *  PBCLK5 / 50 = 2 MHz). Must run before any PHY access. */
void eth_mac_hw_init(void);

/** Set the station address, build the DMA descriptor rings, program the
 *  receive filters (own unicast + broadcast, CRC-checked) and enable RX DMA. */
void eth_mac_init(const uint8_t mac[6]);

/** Configure the MAC for the negotiated link (call on every link change). */
void eth_mac_link(bool up, bool full_duplex, bool speed100);

/** MDIO (IEEE 802.3 clause 22) access. Return false on time-out. */
bool mdio_read(uint8_t phy, uint8_t reg, uint16_t *val);
bool mdio_write(uint8_t phy, uint8_t reg, uint16_t val);

/** Poll for a received frame. On success *frame points to the frame (starting
 *  with the destination MAC, without FCS) and *len is its length. The buffer is
 *  valid until eth_mac_rx_release(). */
bool eth_mac_rx(const uint8_t **frame, uint16_t *len);
void eth_mac_rx_release(void);

/** Get the next free transmit buffer (ETH_BUF_SIZE bytes) or NULL. */
uint8_t *eth_mac_tx_buffer(void);

/** Queue the buffer returned by eth_mac_tx_buffer() with `len` bytes
 *  (destination MAC .. payload; padding and FCS are added by the MAC). */
bool eth_mac_tx_send(uint16_t len);

const eth_stats_t *eth_mac_stats(void);

#endif /* DRIVERS_ETH_MAC_H */
