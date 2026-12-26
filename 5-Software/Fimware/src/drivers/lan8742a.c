/**
 * @file    lan8742a.c
 * @brief   LAN8742A PHY driver over the PIC32 MIIM block.
 *
 * Reset timing (LAN8742A data sheet Table 5.11): nRST asserted >= 100 us
 * (trstia) and released >= 25 ms (tpurstd) after the supplies are good; strap
 * pins sampled at the rising edge of nRST. The PHY's 50 MHz REF_CLK comes from
 * the free-running oscillator Y3 (REF_CLK In mode), so it is present at reset.
 */
#include <string.h>
#include "drivers/lan8742a.h"
#include "drivers/eth_mac.h"
#include "bsp/board.h"
#include "bsp/systick.h"
#include "board_config.h"

#define BCR_RESET           (1u << 15)
#define BCR_AN_ENABLE       (1u << 12)
#define BCR_AN_RESTART      (1u << 9)
#define BSR_LINK            (1u << 2)
#define BSR_AN_DONE         (1u << 5)
#define ANAR_ALL_10_100     0x01E1u     /* 100FD, 100HD, 10FD, 10HD, IEEE 802.3 selector */
#define IMR_LINK_DOWN       (1u << 4)
#define IMR_AN_COMPLETE     (1u << 6)
#define PSCSR_AUTODONE      (1u << 12)
#define PSCSR_SPEED_MASK    (7u << 2)
#define PSCSR_10HD          (1u << 2)
#define PSCSR_10FD          (5u << 2)
#define PSCSR_100HD         (2u << 2)
#define PSCSR_100FD         (6u << 2)

static phy_info_t s_phy;

static bool id_ok(uint16_t id1, uint16_t id2)
{
    return (id1 == PHY_ID1_LAN8742A) && ((id2 & PHY_ID2_MASK) == PHY_ID2_LAN8742A);
}

static bool read_id(uint8_t addr, uint16_t *id1, uint16_t *id2)
{
    return mdio_read(addr, PHY_REG_ID1, id1) && mdio_read(addr, PHY_REG_ID2, id2);
}

bool phy_check_id(uint16_t *id1, uint16_t *id2)
{
    uint16_t a = 0u;
    uint16_t b = 0u;
    bool ok = read_id(s_phy.addr, &a, &b) && id_ok(a, b);
    if (id1 != NULL) { *id1 = a; }
    if (id2 != NULL) { *id2 = b; }
    return ok;
}

bool phy_init(void)
{
    uint16_t id1 = 0u;
    uint16_t id2 = 0u;
    uint16_t v;
    uint32_t start;
    unsigned a;

    memset(&s_phy, 0, sizeof(s_phy));
    s_phy.addr = PHY_ADDR_STRAPPED;

    /* Hardware reset: board_init() asserted nRST; make sure it has been low for
     * >= 1 ms and that >= PHY_RESET_HOLD_MS have passed since power-up. */
    phy_reset_hold(true);
    delay_ms(1u);
    while (systick_ms() < PHY_RESET_HOLD_MS) {
    }
    phy_reset_hold(false);

    /* Wait for the management interface to answer with the expected ID */
    start = systick_ms();
    do {
        delay_ms(2u);
        if (read_id(PHY_ADDR_STRAPPED, &id1, &id2) && id_ok(id1, id2)) {
            s_phy.present = true;
            break;
        }
    } while (!systick_elapsed(start, PHY_READY_TIMEOUT_MS));

    /* Not at the strapped address: scan the bus (address strap mis-sampled) */
    if (!s_phy.present) {
        for (a = 0u; a < 32u; a++) {
            if (read_id((uint8_t)a, &id1, &id2) && id_ok(id1, id2)) {
                s_phy.addr = (uint8_t)a;
                s_phy.present = true;
                break;
            }
        }
    }
    s_phy.id1 = id1;
    s_phy.id2 = id2;
    if (!s_phy.present) {
        return false;
    }

    /* Advertise 10/100 half/full, enable link-down and AN-complete interrupts
     * on nINT, clear pending flags, start auto-negotiation. */
    (void)mdio_write(s_phy.addr, PHY_REG_ANAR, ANAR_ALL_10_100);
    (void)mdio_write(s_phy.addr, PHY_REG_IMR, IMR_LINK_DOWN | IMR_AN_COMPLETE);
    (void)mdio_read(s_phy.addr, PHY_REG_ISFR, &v);
    (void)mdio_write(s_phy.addr, PHY_REG_BCR, BCR_AN_ENABLE | BCR_AN_RESTART);
    return true;
}

bool phy_poll(void)
{
    uint16_t bsr = 0u;
    uint16_t pscsr = 0u;
    uint16_t isfr;
    bool link;
    bool fd = false;
    bool s100 = false;
    bool changed;

    if (!s_phy.present) {
        return false;
    }

    (void)mdio_read(s_phy.addr, PHY_REG_ISFR, &isfr);     /* clears nINT */

    /* BSR link status is latched low: the first read returns a past link
     * loss, the second the current state. */
    if (!mdio_read(s_phy.addr, PHY_REG_BSR, &bsr) || !mdio_read(s_phy.addr, PHY_REG_BSR, &bsr)) {
        return false;
    }
    link = (bsr & BSR_LINK) != 0u;

    if (link) {
        if (!mdio_read(s_phy.addr, PHY_REG_PSCSR, &pscsr)) {
            return false;
        }
        switch (pscsr & PSCSR_SPEED_MASK) {
        case PSCSR_100FD: s100 = true;  fd = true;  break;
        case PSCSR_100HD: s100 = true;  fd = false; break;
        case PSCSR_10FD:  s100 = false; fd = true;  break;
        case PSCSR_10HD:  s100 = false; fd = false; break;
        default:
            link = false;               /* speed not resolved yet */
            break;
        }
    }

    changed = (link != s_phy.link) ||
              (link && ((fd != s_phy.full_duplex) || (s100 != s_phy.speed100)));
    s_phy.link = link;
    s_phy.full_duplex = link ? fd : false;
    s_phy.speed100 = link ? s100 : false;
    return changed;
}

const phy_info_t *phy_info(void)
{
    return &s_phy;
}
