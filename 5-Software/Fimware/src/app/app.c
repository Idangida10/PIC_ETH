/**
 * @file    app.c
 * @brief   Application glue: settings, user button SW2, events, deferred
 *          reboot / IP re-configuration, DHCP-fallback LED code.
 *
 * Button SW2 (USER_BTN_B, active low, 10k/100 nF RC + 20 ms software debounce):
 *   short press (< 3 s) ... "button" event (UDP broadcast and USB line) + 1 s identify blink
 *   hold >= 5 s ........... both LEDs on; on release the stored network settings
 *                           are erased (DHCP, default name) and the board reboots
 */
#include <string.h>
#include "app/app.h"
#include "app/app_usb.h"
#include "app/led_status.h"
#include "app/json.h"
#include "bsp/board.h"
#include "bsp/systick.h"
#include "bsp/reset.h"
#include "net/net.h"
#include "net/dhcp.h"
#include "net/ipconfig.h"
#include "version.h"
#include "board_config.h"

#define BTN_SAMPLE_MS       5u
#define BTN_STABLE_SAMPLES  4u          /* 20 ms */
#define BTN_SHORT_MAX_MS    3000u
#define BTN_LONG_MS         5000u
#define LAST_RESET_SHOW_S   60u

static board_cfg_t s_cfg;
static const char *s_mac_src = "eeprom";

static bool     s_btn_state;
static uint8_t  s_btn_cnt;
static uint32_t s_btn_t;
static uint32_t s_btn_down_ms;
static bool     s_btn_long;

static bool     s_reboot_pending;
static uint32_t s_reboot_at;
static bool     s_apply_pending;
static bool     s_hello_pending;
static bool     s_button_event_pending;

static char     s_evt_buf[512];

board_cfg_t *app_config(void)
{
    return &s_cfg;
}

void app_set_mac_source(const char *src)
{
    s_mac_src = src;
}

const char *app_mac_source(void)
{
    return s_mac_src;
}

bool app_button_pressed(void)
{
    return s_btn_state;
}

void app_init(void)
{
    s_btn_state = false;
    s_btn_cnt = 0u;
    s_btn_t = systick_ms();
    s_btn_long = false;
    app_proto_init();
    app_usb_init();
}

void app_on_address(void)
{
    s_hello_pending = true;             /* sent from app_task() */
}

void app_request_reboot(uint32_t delay_ms)
{
    s_reboot_pending = true;
    s_reboot_at = systick_ms() + delay_ms;
}

void app_request_apply(void)
{
    s_apply_pending = true;
}

void app_send_event(const char *event)
{
    jw_t w;
    jw_init(&w, s_evt_buf, sizeof(s_evt_buf));
    jw_obj_begin(&w, NULL);
    jw_int(&w, "v", PROTO_VERSION);
    jw_str(&w, "event", event);
    app_write_identity(&w);
    jw_obj_end(&w);
    if (w.overflow) {
        return;
    }
    if (g_netif.link) {
        (void)udp_send(g_netif.ip, IP_BROADCAST, g_mac_bcast, NET_UDP_DISCOVERY_PORT,
                       NET_UDP_DISCOVERY_PORT, s_evt_buf, w.len);
    }
    app_usb_event(s_evt_buf, w.len);    /* only while the USB port is open (DTR) */
}

static void button_task(void)
{
    if (!systick_every(&s_btn_t, BTN_SAMPLE_MS)) {
        return;
    }
    if (button_raw_pressed() != s_btn_state) {
        if (++s_btn_cnt >= BTN_STABLE_SAMPLES) {
            s_btn_cnt = 0u;
            s_btn_state = !s_btn_state;
            if (s_btn_state) {
                s_btn_down_ms = systick_ms();
                s_btn_long = false;
            } else {
                uint32_t held = systick_ms() - s_btn_down_ms;
                led_status_force_on(false);
                if (s_btn_long) {
                    /* factory reset of the network settings */
                    (void)config_erase();
                    led_status_identify(1u);
                    app_request_reboot(1000u);
                } else if (held < BTN_SHORT_MAX_MS) {
                    s_button_event_pending = true;
                    led_status_identify(1u);
                } else {
                    /* 3..5 s: ignored */
                }
            }
        }
    } else {
        s_btn_cnt = 0u;
    }

    if (s_btn_state && !s_btn_long && systick_elapsed(s_btn_down_ms, BTN_LONG_MS)) {
        s_btn_long = true;
        led_status_force_on(true);      /* "release now to reset the settings" */
    }
}

void app_task(void)
{
    button_task();
    led_status_task();
    app_usb_task();

    /* Fault code 5: no DHCP lease, fallback/link-local address in use */
    led_status_set_fault(FAULT_NO_DHCP, ipconfig_on_fallback());
    /* Fault code 6: previous reset was WDT/exception (first minute only) */
    led_status_set_fault(FAULT_LAST_RESET,
                         ((reset_cause() == RESET_WDT) || (reset_cause() == RESET_EXCEPTION)) &&
                         (systick_uptime_s() < LAST_RESET_SHOW_S));

    if (s_hello_pending) {
        s_hello_pending = false;
        app_send_event("hello");
    }
    if (s_button_event_pending) {
        s_button_event_pending = false;
        app_send_event("button");
    }
    if (s_apply_pending) {
        ipconfig_settings_t ic;
        s_apply_pending = false;
        ic.use_static = s_cfg.use_static;
        ic.ip = s_cfg.ip;
        ic.mask = s_cfg.mask;
        ic.gw = s_cfg.gw;
        dhcp_set_hostname(s_cfg.name);
        ipconfig_apply(&ic);
    }
    if (s_reboot_pending && ((int32_t)(systick_ms() - s_reboot_at) >= 0)) {
        reset_software();
    }
}
