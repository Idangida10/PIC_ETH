/**
 * @file    main.c
 * @brief   PIC_ETH firmware entry point: start-up sequence and main loop.
 *
 * Start-up (about 0.4 s):
 *   1. reset cause, clocks/bus/cache, pins (PHY held in reset), 1 ms tick
 *   2. lamp test: both user LEDs on for 300 ms
 *   3. I2C5, MAC address (24AA02E48 EUI-48 -> PIC32 factory MAC -> derived)
 *   4. settings from EEPROM, ADC, Ethernet controller + MIIM, LAN8742A reset/ID
 *   5. IPv4 stack, UDP protocol, USB device (CDC virtual COM port), self-test,
 *      watchdog
 * Main loop (no RTOS, nothing blocks for more than a few ms):
 *   watchdog kick, PHY link poll (nINT or every 250 ms), Ethernet RX,
 *   stack timers, deferred self-test, USB attach/detach, application
 *   (button, LEDs, UDP/USB protocol).
 */
#include <xc.h>
#include <string.h>
#include "board_config.h"
#include "version.h"
#include "bsp/sysclk.h"
#include "bsp/systick.h"
#include "bsp/board.h"
#include "bsp/hdr_io.h"
#include "bsp/adc.h"
#include "bsp/reset.h"
#include "drivers/i2c5.h"
#include "drivers/eeprom_24aa02e48.h"
#include "drivers/eth_mac.h"
#include "drivers/lan8742a.h"
#include "drivers/usb_cdc.h"
#include "net/net.h"
#include "net/dhcp.h"
#include "net/ipconfig.h"
#include "app/app.h"
#include "app/led_status.h"
#include "app/selftest.h"
#include "app/config_store.h"

#define PHY_POLL_MS         250u
#define RX_FRAMES_PER_LOOP  8u

/* Locally administered MAC from the device serial number (last resort). */
static void derive_mac(uint8_t mac[6])
{
    uint32_t a = DEVSN0;
    uint32_t b = DEVSN1;
    uint32_t h = a ^ (b * 2654435761UL);
    mac[0] = 0x02u;                     /* locally administered, unicast */
    mac[1] = (uint8_t)(b >> 8);
    mac[2] = (uint8_t)(h >> 24);
    mac[3] = (uint8_t)(h >> 16);
    mac[4] = (uint8_t)(h >> 8);
    mac[5] = (uint8_t)h;
}

static bool mac_usable(const uint8_t mac[6])
{
    static const uint8_t zero[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
    static const uint8_t ones[6] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };
    return (memcmp(mac, zero, 6u) != 0) && (memcmp(mac, ones, 6u) != 0) && ((mac[0] & 1u) == 0u);
}

int main(void)
{
    uint8_t mac[6];
    ipconfig_settings_t ic;
    board_cfg_t *cfg = app_config();
    uint32_t t_phy;

    /* 1. core */
    reset_capture();
    sys_init();
    board_init();                       /* PHY held in reset from here */
    systick_init();
    sys_irq_enable();

    /* 2. lamp test */
    led_status_init();
    led_set(LED_GREEN, true);
    led_set(LED_YELLOW, true);
    hdr_io_init();
    delay_ms(300u);

    /* 3. MAC address */
    i2c5_init();
    eth_mac_hw_init();                  /* Ethernet controller on, factory MAC captured, MIIM */
    if (eeprom_read_eui48(mac)) {
        app_set_mac_source("eeprom");
    } else {
        eth_mac_factory_address(mac);
        if (mac_usable(mac)) {
            app_set_mac_source("mcu");
        } else {
            derive_mac(mac);
            app_set_mac_source("derived");
        }
    }

    /* 4. settings, ADC, PHY, MAC */
    (void)config_load(cfg, mac);
    (void)adc_init();
    (void)phy_init();
    eth_mac_init(mac);

    /* 5. network + application */
    net_init(mac);
    ic.use_static = cfg->use_static;
    ic.ip = cfg->ip;
    ic.mask = cfg->mask;
    ic.gw = cfg->gw;
    ipconfig_init(&ic, app_on_address);
    dhcp_set_hostname(cfg->name);
    app_init();
    usb_cdc_init(mac);                  /* D+ pull-up later, when VBUS is seen */

    selftest_run();
    led_set(LED_GREEN, false);
    led_set(LED_YELLOW, false);
    wdt_start();

    t_phy = systick_ms();
    for (;;) {
        const uint8_t *frame;
        uint16_t len;
        unsigned n;

        wdt_kick();

        /* Link changes: nINT (link down / auto-negotiation complete) or poll */
        if (phy_int_asserted() || systick_every(&t_phy, PHY_POLL_MS)) {
            if (phy_poll()) {
                const phy_info_t *pi = phy_info();
                eth_mac_link(pi->link, pi->full_duplex, pi->speed100);
                net_link_change(pi->link);
            }
        }

        for (n = 0u; (n < RX_FRAMES_PER_LOOP) && eth_mac_rx(&frame, &len); n++) {
            net_input(frame, len);
            eth_mac_rx_release();
        }

        net_task();
        selftest_task();
        usb_cdc_task();
        app_task();
    }
}
