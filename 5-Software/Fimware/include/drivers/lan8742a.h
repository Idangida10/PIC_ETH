/**
 * @file    lan8742a.h
 * @brief   Microchip LAN8742A 10/100 RMII PHY (U8) driver.
 *
 * Board straps (netlist + LAN8742A data sheet rev 1.1 section 3.7):
 *  - PHYAD0 (RXER pin): internal pull-down, no external resistor  -> address 0
 *  - MODE[2:0] (RXD0, RXD1, CRS_DV): internal pull-ups            -> 111 = all
 *    capable, auto-negotiation enabled
 *  - REGOFF (LED1): green MagJack LED to GND through 270R          -> 0, internal
 *    1.2 V regulator on; LED1 active high (link/activity)
 *  - nINTSEL (LED2): yellow MagJack LED from +3V3 through 270R     -> 1, REF_CLK In
 *    mode, pin 14 = nINT (active low, 10k pull-up R43); LED2 active low (speed)
 */
#ifndef DRIVERS_LAN8742A_H
#define DRIVERS_LAN8742A_H

#include <stdint.h>
#include <stdbool.h>

/* Clause 22 / LAN8742A registers (data sheet Table 4.2) */
#define PHY_REG_BCR         0u      /* Basic Control                      */
#define PHY_REG_BSR         1u      /* Basic Status                       */
#define PHY_REG_ID1         2u      /* PHY Identifier 1 (0x0007)          */
#define PHY_REG_ID2         3u      /* PHY Identifier 2 (0xC13x)          */
#define PHY_REG_ANAR        4u      /* Auto-Negotiation Advertisement     */
#define PHY_REG_ANLPAR      5u      /* Link Partner Ability               */
#define PHY_REG_MCSR        17u     /* Mode Control/Status                */
#define PHY_REG_SMR         18u     /* Special Modes (MODE, PHYAD)        */
#define PHY_REG_SECR        26u     /* Symbol Error Counter               */
#define PHY_REG_ISFR        29u     /* Interrupt Source Flags (read clears) */
#define PHY_REG_IMR         30u     /* Interrupt Mask                     */
#define PHY_REG_PSCSR       31u     /* PHY Special Control/Status         */

#define PHY_ID1_LAN8742A    0x0007u
#define PHY_ID2_LAN8742A    0xC130u /* bits 3:0 = silicon revision        */
#define PHY_ID2_MASK        0xFFF0u

typedef struct {
    bool     present;       /* answered with the expected ID             */
    uint8_t  addr;          /* MDIO address in use                        */
    uint16_t id1;
    uint16_t id2;
    bool     link;
    bool     full_duplex;
    bool     speed100;
} phy_info_t;

/** Hardware reset pulse, find the PHY on MDIO, check the ID, enable link
 *  interrupts on nINT and start auto-negotiation. */
bool phy_init(void);

/** Read the link state. Returns true if link, speed or duplex changed since
 *  the last call. Clears the PHY interrupt flags. */
bool phy_poll(void);

const phy_info_t *phy_info(void);

/** Re-read and check the ID registers (self-test). */
bool phy_check_id(uint16_t *id1, uint16_t *id2);

#endif /* DRIVERS_LAN8742A_H */
