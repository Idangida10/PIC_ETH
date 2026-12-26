/**
 * @file    board.c
 * @brief   On-board pin set-up for PIC_ETH Rev B (pin use unchanged from Rev A).
 *
 * All ANSELx bits are 1 after reset (analog, digital input buffer off). Pins used
 * as digital inputs or by digital peripherals must have their ANSEL bit cleared.
 * Ports D and F have no analog functions on the 64-pin device (no ANSELD/ANSELF).
 */
#include <xc.h>
#include "bsp/board.h"
#include "board_config.h"

/* Port bit masks */
#define LED1_BIT        (1u << 0)    /* RF0 */
#define LED2_BIT        (1u << 1)    /* RF1 */
#define BTN_BIT         (1u << 4)    /* RD4 */
#define PHY_RST_BIT     (1u << 5)    /* RD5 */
#define PHY_INT_BIT     (1u << 0)    /* RD0 */
#define PWRSRC_BIT      (1u << 11)   /* RD11 */
#define I2C_SDA_BIT     (1u << 4)    /* RF4 */
#define I2C_SCL_BIT     (1u << 5)    /* RF5 */

/* Ethernet RMII pins, default set (FETHIO = 1) */
#define ETH_RXD1_BIT    (1u << 0)    /* RE0 */
#define ETH_RXD0_BIT    (1u << 1)    /* RE1 */
#define ETH_CRSDV_BIT   (1u << 2)    /* RE2 */
#define ETH_REFCLK_BIT  (1u << 3)    /* RE3 */
#define ETH_RXERR_BIT   (1u << 4)    /* RE4, AN18 */
#define ETH_TXEN_BIT    (1u << 5)    /* RE5, AN17 */
#define ETH_TXD0_BIT    (1u << 6)    /* RE6, AN16 */
#define ETH_TXD1_BIT    (1u << 7)    /* RE7, AN15 */
#define ETH_MDC_BIT     (1u << 15)   /* RB15, AN10 */
#define ETH_MDIO_BIT    (1u << 1)    /* RD1 */

#define NC_RB13_BIT     (1u << 13)
#define NC_RB14_BIT     (1u << 14)

void board_init(void)
{
    /* PHY reset first: hold the LAN8742A in reset until the driver releases it
     * (the 10k pull-up R42 releases it at power-up; the data sheet requires a
     * reset pulse >= 100 us at least 25 ms after the supplies are good). */
    LATDCLR  = PHY_RST_BIT;
    TRISDCLR = PHY_RST_BIT;

    /* User LEDs off, outputs */
    LATFCLR  = LED1_BIT | LED2_BIT;
    TRISFCLR = LED1_BIT | LED2_BIT;
    ODCFCLR  = LED1_BIT | LED2_BIT;

    /* Inputs with external pull-ups / dividers: button, PHY nINT, power source.
     * No internal pulls (the external networks define the levels). */
    TRISDSET = BTN_BIT | PHY_INT_BIT | PWRSRC_BIT;
    CNPUDCLR = BTN_BIT | PHY_INT_BIT | PWRSRC_BIT;
    CNPDDCLR = BTN_BIT | PHY_INT_BIT | PWRSRC_BIT;

    /* I2C5 pins: inputs; the I2C module drives them when enabled. */
    TRISFSET = I2C_SDA_BIT | I2C_SCL_BIT;
    CNPUFCLR = I2C_SDA_BIT | I2C_SCL_BIT;
    CNPDFCLR = I2C_SDA_BIT | I2C_SCL_BIT;

    /* Ethernet pins: digital. The RX side and the PHY strap pins
     * (RXD0/MODE0, RXD1/MODE1, CRS_DV/MODE2, RXER/PHYAD0) stay inputs without
     * internal pulls so the PHY's internal strap resistors decide:
     * MODE = 111 (all capable, auto-negotiation), PHYAD = 0.
     * TX pins and MDC are made outputs (idle low); the Ethernet controller
     * drives them once it is enabled. */
    ANSELECLR = ETH_RXERR_BIT | ETH_TXEN_BIT | ETH_TXD0_BIT | ETH_TXD1_BIT;
    CNPUECLR  = 0x00FFu;
    CNPDECLR  = 0x00FFu;
    TRISESET  = ETH_RXD1_BIT | ETH_RXD0_BIT | ETH_CRSDV_BIT | ETH_REFCLK_BIT | ETH_RXERR_BIT;
    LATECLR   = ETH_TXEN_BIT | ETH_TXD0_BIT | ETH_TXD1_BIT;
    TRISECLR  = ETH_TXEN_BIT | ETH_TXD0_BIT | ETH_TXD1_BIT;

    ANSELBCLR = ETH_MDC_BIT;
    LATBCLR   = ETH_MDC_BIT;
    TRISBCLR  = ETH_MDC_BIT;
    TRISDSET  = ETH_MDIO_BIT;           /* MDIO: input until the MIIM block drives it */
    CNPUDCLR  = ETH_MDIO_BIT;           /* external 1k5 pull-up R41 */

    /* Unconnected pins RB13 (pin 28) and RB14 (pin 29): digital outputs, low. */
    ANSELBCLR = NC_RB13_BIT | NC_RB14_BIT;
    LATBCLR   = NC_RB13_BIT | NC_RB14_BIT;
    TRISBCLR  = NC_RB13_BIT | NC_RB14_BIT;

    /* RB6/RB7 (PGEC2/PGED2) are left in their reset state (analog inputs,
     * high impedance) so the PICkit wired into J4 poles 14/15 is never loaded. */
}

void led_set(uint8_t led, bool on)
{
    uint32_t bit = (led == LED_GREEN) ? LED1_BIT : LED2_BIT;
    if (on) {
        LATFSET = bit;
    } else {
        LATFCLR = bit;
    }
}

bool led_get(uint8_t led)
{
    uint32_t bit = (led == LED_GREEN) ? LED1_BIT : LED2_BIT;
    return (LATF & bit) != 0u;
}

bool button_raw_pressed(void)
{
    return (PORTD & BTN_BIT) == 0u;
}

uint8_t pwrsrc_pin_level(void)
{
    return ((PORTD & PWRSRC_BIT) != 0u) ? 1u : 0u;
}

bool pwrsrc_detect_supported(void)
{
    return BSP_PWRSRC_PULLUP_FITTED != 0;
}

pwrsrc_t pwrsrc_get(void)
{
    uint8_t lvl = pwrsrc_pin_level();

    /* A high level is only possible when ST is released (IN1 = PoE) and a
     * pull-up exists, so "high" always means PoE, on any board revision. */
    if (lvl != 0u) {
        return PWRSRC_POE;
    }
    /* Low: USB (ST pulled low) on boards with the pull-up; undecidable on a board without it. */
    return pwrsrc_detect_supported() ? PWRSRC_USB : PWRSRC_UNKNOWN;
}

const char *pwrsrc_name(pwrsrc_t p)
{
    switch (p) {
    case PWRSRC_POE: return "poe";
    case PWRSRC_USB: return "usb";
    default:         return "unknown";
    }
}

void phy_reset_hold(bool hold)
{
    if (hold) {
        LATDCLR = PHY_RST_BIT;
    } else {
        LATDSET = PHY_RST_BIT;
    }
}

bool phy_int_asserted(void)
{
    return (PORTD & PHY_INT_BIT) == 0u;
}
