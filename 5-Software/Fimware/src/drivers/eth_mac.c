/**
 * @file    eth_mac.c
 * @brief   PIC32MZ EF Ethernet controller driver: RMII, linked DMA descriptor
 *          rings in uncached (KSEG1) RAM, polled operation.
 *
 * References:
 *  - DS60001320H section 30 (registers, Table 30-2 RMII default pins with
 *    FMIIEN = 0 / FETHIO = 1, Table 30-7 MIIM clock divider).
 *  - PIC32 FRM section 35 "Ethernet Controller" (DS60001155) descriptor format,
 *    as used by Microchip's Harmony ETHMAC driver (drv_ethmac_lists.h):
 *      word 0  control: bit 7 EOWN (1 = owned by the controller), bit 8 NPV
 *              (word 4 holds the next descriptor), bits 26:16 byte count,
 *              bit 30 EOP, bit 31 SOP
 *      word 1  data buffer physical address
 *      word 2,3 status vector (RX: word 3 bits 15:0 byte count, bit 23 RX OK)
 *      word 4  next descriptor physical address (NPV = 1)
 *  - The RX DMA re-fetches the descriptor it is parked on when software writes
 *    ETHCON1.BUFCDEC, so releasing a descriptor + BUFCDEC restarts a full ring.
 *  - The TX DMA stops on the first descriptor with EOWN = 0 and clears TXRTS;
 *    it keeps its position, so descriptors are used strictly in ring order.
 *
 * Cache coherency: descriptors and buffers carry the XC32 `coherent` attribute
 * (allocated and accessed through KSEG1, uncached), so no cache maintenance is
 * needed. The controller is given physical addresses (KVA_TO_PA).
 */
#include <xc.h>
#include <sys/kmem.h>
#include <string.h>
#include "drivers/eth_mac.h"
#include "bsp/systick.h"
#include "board_config.h"

#define DCPT_EOWN           0x00000080u
#define DCPT_NPV            0x00000100u
#define DCPT_BCOUNT_POS     16u
#define DCPT_BCOUNT_MASK    0x07FF0000u
#define DCPT_EOP            0x40000000u
#define DCPT_SOP            0x80000000u

#define RSV_CODE_VIOL       (1u << 19)
#define RSV_CRC_ERR         (1u << 20)
#define RSV_LEN_ERR         (1u << 21)
#define RSV_RX_OK           (1u << 23)

#define MIIM_CLKSEL_DIV50   0xAu        /* PBCLK5 100 MHz / 50 = 2 MHz MDC */
#define MIIM_TIMEOUT_TICKS  (CORE_TIMER_HZ / 1000UL * 2UL)   /* 2 ms (one access ~32 us) */

typedef struct {
    volatile uint32_t hdr;
    volatile uint32_t buf_pa;
    volatile uint32_t stat_lo;
    volatile uint32_t stat_hi;
    volatile uint32_t next_pa;
} eth_dcpt_t;

static eth_dcpt_t s_rx_dcpt[ETH_RX_DESC_COUNT] __attribute__((coherent, aligned(16)));
static eth_dcpt_t s_tx_dcpt[ETH_TX_DESC_COUNT] __attribute__((coherent, aligned(16)));
static uint8_t    s_rx_buf[ETH_RX_DESC_COUNT][ETH_BUF_SIZE] __attribute__((coherent, aligned(16)));
static uint8_t    s_tx_buf[ETH_TX_DESC_COUNT][ETH_BUF_SIZE] __attribute__((coherent, aligned(16)));

static unsigned    s_rx_idx;
static bool        s_rx_held;
static unsigned    s_tx_idx;
static bool        s_link_up;
static uint8_t     s_factory_mac[6];
static eth_stats_t s_stats;

static inline uint32_t pa(const volatile void *p)
{
    return KVA_TO_PA((uint32_t)p);
}

static bool wait_clear_ticks(volatile uint32_t *reg, uint32_t mask, uint32_t ticks)
{
    uint32_t start = core_count();
    while ((*reg & mask) != 0u) {
        if ((uint32_t)(core_count() - start) > ticks) {
            return false;
        }
    }
    return true;
}

void eth_mac_factory_address(uint8_t mac[6])
{
    memcpy(mac, s_factory_mac, 6u);
}

void eth_mac_hw_init(void)
{
    unsigned i;

    /* Stop everything and wait for the controller to go idle */
    ETHCON1CLR = _ETHCON1_ON_MASK | _ETHCON1_RXEN_MASK | _ETHCON1_TXRTS_MASK;
    (void)wait_clear_ticks(&ETHSTAT, _ETHSTAT_ETHBUSY_MASK, CORE_TIMER_HZ / 100UL);

    ETHCON1SET = _ETHCON1_ON_MASK;

    /* Factory MAC address loaded at device reset (kept as a fallback) */
    s_factory_mac[0] = (uint8_t)(EMAC1SA2 & 0xFFu);
    s_factory_mac[1] = (uint8_t)((EMAC1SA2 >> 8) & 0xFFu);
    s_factory_mac[2] = (uint8_t)(EMAC1SA1 & 0xFFu);
    s_factory_mac[3] = (uint8_t)((EMAC1SA1 >> 8) & 0xFFu);
    s_factory_mac[4] = (uint8_t)(EMAC1SA0 & 0xFFu);
    s_factory_mac[5] = (uint8_t)((EMAC1SA0 >> 8) & 0xFFu);

    /* Drain the received-packet counter */
    for (i = 0u; (i < 256u) && ((ETHSTAT & _ETHSTAT_BUFCNT_MASK) != 0u); i++) {
        ETHCON1SET = _ETHCON1_BUFCDEC_MASK;
    }

    ETHIENCLR = 0xFFFFu;                /* polled driver: no interrupts */
    ETHIRQCLR = 0xFFFFu;
    ETHTXST = 0u;
    ETHRXST = 0u;

    /* MAC soft reset */
    EMAC1CFG1 = _EMAC1CFG1_SOFTRESET_MASK;
    EMAC1CFG1 = 0u;

    /* MII management: reset, then MDC = PBCLK5 / 50 = 2.0 MHz (IEEE 802.3 <= 2.5 MHz) */
    EMAC1MCFG = _EMAC1MCFG_RESETMGMT_MASK;
    EMAC1MCFG = (MIIM_CLKSEL_DIV50 << _EMAC1MCFG_CLKSEL_POSITION);
    EMAC1MCMD = 0u;
}

bool mdio_read(uint8_t phy, uint8_t reg, uint16_t *val)
{
    if (!wait_clear_ticks(&EMAC1MIND, _EMAC1MIND_MIIMBUSY_MASK, MIIM_TIMEOUT_TICKS)) {
        return false;
    }
    EMAC1MADR = ((uint32_t)(phy & 0x1Fu) << _EMAC1MADR_PHYADDR_POSITION) |
                ((uint32_t)(reg & 0x1Fu) << _EMAC1MADR_REGADDR_POSITION);
    EMAC1MCMDSET = _EMAC1MCMD_READ_MASK;
    delay_us(1u);                       /* BUSY sets a few clocks after the command */
    if (!wait_clear_ticks(&EMAC1MIND, _EMAC1MIND_MIIMBUSY_MASK, MIIM_TIMEOUT_TICKS)) {
        EMAC1MCMDCLR = _EMAC1MCMD_READ_MASK;
        return false;
    }
    EMAC1MCMDCLR = _EMAC1MCMD_READ_MASK;
    *val = (uint16_t)(EMAC1MRDD & 0xFFFFu);
    return true;
}

bool mdio_write(uint8_t phy, uint8_t reg, uint16_t val)
{
    if (!wait_clear_ticks(&EMAC1MIND, _EMAC1MIND_MIIMBUSY_MASK, MIIM_TIMEOUT_TICKS)) {
        return false;
    }
    EMAC1MADR = ((uint32_t)(phy & 0x1Fu) << _EMAC1MADR_PHYADDR_POSITION) |
                ((uint32_t)(reg & 0x1Fu) << _EMAC1MADR_REGADDR_POSITION);
    EMAC1MWTD = val;                    /* writing MWTD starts the write cycle */
    delay_us(1u);
    return wait_clear_ticks(&EMAC1MIND, _EMAC1MIND_MIIMBUSY_MASK, MIIM_TIMEOUT_TICKS);
}

void eth_mac_init(const uint8_t mac[6])
{
    unsigned i;

    ETHCON1CLR = _ETHCON1_RXEN_MASK | _ETHCON1_TXRTS_MASK;
    (void)wait_clear_ticks(&ETHSTAT, _ETHSTAT_RXBUSY_MASK | _ETHSTAT_TXBUSY_MASK, CORE_TIMER_HZ / 100UL);

    /* Station address (Harmony DRV_ETH_MACSetAddress byte order) */
    EMAC1SA0 = (uint32_t)mac[4] | ((uint32_t)mac[5] << 8);
    EMAC1SA1 = (uint32_t)mac[2] | ((uint32_t)mac[3] << 8);
    EMAC1SA2 = (uint32_t)mac[0] | ((uint32_t)mac[1] << 8);

    EMAC1MAXF = ETH_BUF_SIZE;
    ETHCON2 = ((ETH_BUF_SIZE / 16u) << _ETHCON2_RXBUF_SZ_POSITION) & _ETHCON2_RXBUF_SZ_MASK;

    /* RX ring: every descriptor owned by the controller */
    for (i = 0u; i < ETH_RX_DESC_COUNT; i++) {
        s_rx_dcpt[i].buf_pa  = pa(s_rx_buf[i]);
        s_rx_dcpt[i].stat_lo = 0u;
        s_rx_dcpt[i].stat_hi = 0u;
        s_rx_dcpt[i].next_pa = pa(&s_rx_dcpt[(i + 1u) % ETH_RX_DESC_COUNT]);
        s_rx_dcpt[i].hdr     = DCPT_EOWN | DCPT_NPV;
    }
    /* TX ring: every descriptor owned by software */
    for (i = 0u; i < ETH_TX_DESC_COUNT; i++) {
        s_tx_dcpt[i].buf_pa  = pa(s_tx_buf[i]);
        s_tx_dcpt[i].stat_lo = 0u;
        s_tx_dcpt[i].stat_hi = 0u;
        s_tx_dcpt[i].next_pa = pa(&s_tx_dcpt[(i + 1u) % ETH_TX_DESC_COUNT]);
        s_tx_dcpt[i].hdr     = DCPT_NPV;
    }
    s_rx_idx = 0u;
    s_rx_held = false;
    s_tx_idx = 0u;
    __sync_synchronize();

    ETHTXST = pa(&s_tx_dcpt[0]);
    ETHRXST = pa(&s_rx_dcpt[0]);

    /* Receive filter (written while RXEN = 0): accept frames with a good CRC
     * addressed to this station or to broadcast; reject runts. */
    ETHRXFC = _ETHRXFC_CRCOKEN_MASK | _ETHRXFC_RUNTEN_MASK |
              _ETHRXFC_UCEN_MASK | _ETHRXFC_BCEN_MASK;

    ETHCON1SET = _ETHCON1_RXEN_MASK;
}

void eth_mac_link(bool up, bool full_duplex, bool speed100)
{
    ETHCON1CLR = _ETHCON1_RXEN_MASK;
    (void)wait_clear_ticks(&ETHSTAT, _ETHSTAT_RXBUSY_MASK, CORE_TIMER_HZ / 100UL);

    s_link_up = up;
    if (!up) {
        EMAC1CFG1CLR = _EMAC1CFG1_RXENABLE_MASK;
        ETHCON1SET = _ETHCON1_RXEN_MASK;
        return;
    }

    /* Values as used by Microchip's driver (DRV_ETHMAC_LibMACOpen) */
    EMAC1CFG1 = _EMAC1CFG1_RXENABLE_MASK | (full_duplex ? _EMAC1CFG1_RXPAUSE_MASK : 0u);
    EMAC1CFG2 = _EMAC1CFG2_EXCESSDFR_MASK | _EMAC1CFG2_AUTOPAD_MASK | _EMAC1CFG2_PADENABLE_MASK |
                _EMAC1CFG2_CRCENABLE_MASK | _EMAC1CFG2_LENGTHCK_MASK |
                (full_duplex ? _EMAC1CFG2_FULLDPLX_MASK : 0u);
    EMAC1IPGT = full_duplex ? 0x15u : 0x12u;
    EMAC1IPGR = (0x0Cu << _EMAC1IPGR_NB2BIPKTGP1_POSITION) | (0x12u << _EMAC1IPGR_NB2BIPKTGP2_POSITION);
    EMAC1CLRT = (0x37u << _EMAC1CLRT_CWINDOW_POSITION) | (0x0Fu << _EMAC1CLRT_RETX_POSITION);
    EMAC1MAXF = ETH_BUF_SIZE;

    /* RMII block reset, then speed select */
    EMAC1SUPPSET = _EMAC1SUPP_RESETRMII_MASK;
    EMAC1SUPPCLR = _EMAC1SUPP_RESETRMII_MASK;
    if (speed100) {
        EMAC1SUPPSET = _EMAC1SUPP_SPEEDRMII_MASK;
    } else {
        EMAC1SUPPCLR = _EMAC1SUPP_SPEEDRMII_MASK;
    }

    ETHCON1SET = _ETHCON1_RXEN_MASK;
}

static void rx_release_current(void)
{
    eth_dcpt_t *d = &s_rx_dcpt[s_rx_idx];
    d->stat_lo = 0u;
    d->stat_hi = 0u;
    __sync_synchronize();
    d->hdr = DCPT_EOWN | DCPT_NPV;
    __sync_synchronize();
    ETHCON1SET = _ETHCON1_BUFCDEC_MASK;  /* also makes a parked RX DMA re-fetch */
    s_rx_idx = (s_rx_idx + 1u) % ETH_RX_DESC_COUNT;
}

bool eth_mac_rx(const uint8_t **frame, uint16_t *len)
{
    unsigned guard;

    if (s_rx_held) {
        return false;                   /* previous frame not released */
    }
    for (guard = 0u; guard < ETH_RX_DESC_COUNT; guard++) {
        eth_dcpt_t *d = &s_rx_dcpt[s_rx_idx];
        uint32_t hdr = d->hdr;
        uint32_t st;
        uint32_t n;

        if ((hdr & DCPT_EOWN) != 0u) {
            return false;               /* nothing (more) received */
        }
        st = d->stat_hi;
        n = (hdr & DCPT_BCOUNT_MASK) >> DCPT_BCOUNT_POS;

        if (((hdr & (DCPT_SOP | DCPT_EOP)) != (DCPT_SOP | DCPT_EOP)) ||
            ((st & RSV_RX_OK) == 0u) || (n < (14u + 4u)) || (n > ETH_BUF_SIZE)) {
            if ((st & (RSV_CRC_ERR | RSV_CODE_VIOL)) != 0u) {
                s_stats.rx_errors++;
            }
            s_stats.rx_dropped++;
            rx_release_current();
            continue;
        }

        *frame = s_rx_buf[s_rx_idx];
        *len = (uint16_t)(n - 4u);      /* strip the FCS */
        s_rx_held = true;
        s_stats.rx_frames++;
        return true;
    }
    return false;
}

void eth_mac_rx_release(void)
{
    if (s_rx_held) {
        s_rx_held = false;
        rx_release_current();
    }
}

uint8_t *eth_mac_tx_buffer(void)
{
    eth_dcpt_t *d = &s_tx_dcpt[s_tx_idx];
    uint32_t start = core_count();

    /* A full-size frame takes 1.2 ms at 10 Mbit/s; wait up to 3 ms. */
    while ((d->hdr & DCPT_EOWN) != 0u) {
        if ((uint32_t)(core_count() - start) > (CORE_TIMER_HZ / 1000UL * 3UL)) {
            s_stats.tx_busy++;
            return NULL;
        }
    }
    return s_tx_buf[s_tx_idx];
}

bool eth_mac_tx_send(uint16_t len)
{
    eth_dcpt_t *d = &s_tx_dcpt[s_tx_idx];

    if (!s_link_up || ((d->hdr & DCPT_EOWN) != 0u) || (len < 14u) || (len > (ETH_FRAME_MAX - 4u))) {
        return false;
    }
    d->buf_pa  = pa(s_tx_buf[s_tx_idx]);
    d->stat_lo = 0u;
    d->stat_hi = 0u;
    __sync_synchronize();
    d->hdr = DCPT_SOP | DCPT_EOP | DCPT_NPV | DCPT_EOWN | ((uint32_t)len << DCPT_BCOUNT_POS);
    __sync_synchronize();
    ETHCON1SET = _ETHCON1_TXRTS_MASK;

    s_tx_idx = (s_tx_idx + 1u) % ETH_TX_DESC_COUNT;
    s_stats.tx_frames++;
    return true;
}

const eth_stats_t *eth_mac_stats(void)
{
    return &s_stats;
}
