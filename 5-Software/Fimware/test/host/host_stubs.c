/**
 * @file    host_stubs.c
 * @brief   Stand-ins for the hardware layers used by app_proto.c (old and
 *          new), app_usb.c and app_term.c, so the protocol code runs on a PC.
 *          Builds against the 1.0.1 and the 1.1.0 include trees.
 */
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "host.h"
#include "app/app.h"
#include "app/config_store.h"
#include "app/led_status.h"
#include "app/selftest.h"
#include "bsp/board.h"
#include "bsp/hdr_io.h"
#include "bsp/adc.h"
#include "bsp/reset.h"
#include "bsp/systick.h"
#include "drivers/eth_mac.h"
#include "drivers/lan8742a.h"
#include "drivers/i2c5.h"
#include "net/net.h"
#include "net/dhcp.h"
#include "net/ipconfig.h"

uint32_t host_ms = 1000u;
int      host_reboot_requests;
uint32_t host_reboot_delay;
int      host_apply_requests;
int      host_udp_case;

/* ---------------- net ---------------- */
netif_t       g_netif;
net_stats_t   g_net_stats;
const uint8_t g_mac_bcast[6] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };

#include "net_strings.inc"              /* ip_to_str ... ip_is_unicast_host, cut from src/net/net.c */

static struct { uint16_t port; udp_handler_t fn; } s_bind[4];

bool udp_bind(uint16_t port, udp_handler_t handler)
{
    unsigned i;
    for (i = 0u; i < 4u; i++) {
        if ((s_bind[i].fn == NULL) || (s_bind[i].port == port)) {
            s_bind[i].port = port;
            s_bind[i].fn = handler;
            return true;
        }
    }
    return false;
}

bool udp_reply(const udp_rx_t *rx, bool as_broadcast, const void *data, uint16_t len)
{
    (void)rx;
    printf("#%03d bcast=%d len=%u %.*s\n", host_udp_case, as_broadcast ? 1 : 0, (unsigned)len, (int)len,
           (const char *)data);
    return true;
}

bool udp_send(uint32_t src_ip, uint32_t dst_ip, const uint8_t *dst_mac, uint16_t src_port,
              uint16_t dst_port, const void *data, uint16_t len)
{
    (void)src_ip; (void)dst_ip; (void)dst_mac; (void)src_port; (void)dst_port;
    printf("UDP-EVENT %.*s\n", (int)len, (const char *)data);
    return true;
}

void host_udp_deliver(uint16_t port, bool bcast, uint32_t src_ip, uint16_t src_port,
                      const char *data, uint16_t len)
{
    static const uint8_t src_mac[6] = { 0x00u, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u };
    udp_rx_t rx;
    unsigned i;
    rx.src_mac = src_mac;
    rx.src_ip = src_ip;
    rx.dst_ip = bcast ? 0xFFFFFFFFUL : g_netif.ip;
    rx.src_port = src_port;
    rx.dst_port = port;
    rx.broadcast = bcast;
    for (i = 0u; i < 4u; i++) {
        if ((s_bind[i].fn != NULL) && (s_bind[i].port == port)) {
            s_bind[i].fn(&rx, (const uint8_t *)data, len);
            return;
        }
    }
}

uint32_t dhcp_server(void) { return 0xC0A80101UL; }
uint32_t dhcp_lease_remaining_s(void) { return 3500u; }
static const char *s_ipmode = "dhcp";
const char *ipconfig_mode_name(void) { return s_ipmode; }

/* ---------------- systick ---------------- */
uint32_t systick_ms(void) { return host_ms; }
uint32_t systick_uptime_s(void) { return host_ms / 1000u; }

/* ---------------- app.c ---------------- */
static board_cfg_t s_cfg;
static const char *s_mac_src = "eeprom";
board_cfg_t *app_config(void) { return &s_cfg; }
const char *app_mac_source(void) { return s_mac_src; }
bool app_button_pressed(void) { return false; }
void app_request_reboot(uint32_t delay_ms) { host_reboot_requests++; host_reboot_delay = delay_ms; }
void app_request_apply(void) { host_apply_requests++; }

/* ---------------- config store ---------------- */
void config_defaults(board_cfg_t *c, const uint8_t mac[6])
{
    memset(c, 0, sizeof(*c));
    (void)snprintf(c->name, sizeof(c->name), "pic-eth-%02x%02x%02x", mac[3], mac[4], mac[5]);
}
bool config_save(board_cfg_t *c) { c->valid = true; return true; }
bool config_erase(void) { return true; }
bool config_name_valid(const char *name)
{
    size_t n = strlen(name);
    size_t i;
    if ((n == 0u) || (n > CFG_NAME_MAX) || (name[0] == '-') || (name[n - 1u] == '-')) {
        return false;
    }
    for (i = 0u; i < n; i++) {
        if (!isalnum((unsigned char)name[i]) && (name[i] != '-')) {
            return false;
        }
    }
    return true;
}

/* ---------------- LEDs ---------------- */
static led_mode_t s_led[3];
void led_status_activity(void) { }
void led_status_identify(uint32_t seconds) { (void)seconds; }
void led_status_set_mode(uint8_t led, led_mode_t mode) { if (led <= 2u) { s_led[led] = mode; } }
led_mode_t led_status_get_mode(uint8_t led) { return (led <= 2u) ? s_led[led] : LEDM_AUTO; }
const char *led_mode_name(led_mode_t m)
{
    switch (m) {
    case LEDM_ON:    return "on";
    case LEDM_OFF:   return "off";
    case LEDM_BLINK: return "blink";
    default:         return "auto";
    }
}
bool led_mode_parse(const char *s, led_mode_t *m)
{
    if (strcmp(s, "auto") == 0)  { *m = LEDM_AUTO;  return true; }
    if (strcmp(s, "on") == 0)    { *m = LEDM_ON;    return true; }
    if (strcmp(s, "off") == 0)   { *m = LEDM_OFF;   return true; }
    if (strcmp(s, "blink") == 0) { *m = LEDM_BLINK; return true; }
    return false;
}

/* ---------------- self-test ---------------- */
static st_result_t s_st[9] = {
    { "clock",      false, true, false, "sysclk 200.00 MHz" },
    { "sosc",       false, true, false, "32768 Hz running" },
    { "eeprom_mac", false, true, false, "04:91:62:a1:b2:c3" },
    { "phy_id",     false, true, false, "addr 0 id 0007:c131" },
    { "link",       true,  true, false, "100 Mbit/s full duplex" },
    { "adc_vref",   false, true, false, "AVDD 3301 mV" },
    { "temp",       false, true, false, "41.5 C" },
    { "config",     true,  true, false, "stored settings" },
    { "usb",        true,  true, false, "clock ok, configured, port open" },
};
void selftest_run(void) { }
uint32_t selftest_fail_mask(void)
{
    uint32_t m = 0u;
    unsigned i;
    for (i = 0u; i < ST_COUNT; i++) {
        if (!s_st[i].pass) { m |= 1u << i; }
    }
    return m;
}
bool selftest_pass(void)
{
    unsigned i;
    for (i = 0u; i < ST_COUNT; i++) {
        if (!s_st[i].info && !s_st[i].pass) { return false; }
    }
    return true;
}
const st_result_t *selftest_result(unsigned bit) { return (bit < ST_COUNT) ? &s_st[bit] : NULL; }
uint32_t selftest_sysclk_hz(void) { return 200000000u; }

/* ---------------- board / reset ---------------- */
pwrsrc_t pwrsrc_get(void) { return PWRSRC_POE; }
const char *pwrsrc_name(pwrsrc_t p)
{
    switch (p) {
    case PWRSRC_POE: return "poe";
    case PWRSRC_USB: return "usb";
    default:         return "unknown";
    }
}
uint8_t pwrsrc_pin_level(void) { return 1u; }
bool pwrsrc_detect_supported(void) { return true; }
static reset_cause_t s_reset = RESET_POR;
reset_cause_t reset_cause(void) { return s_reset; }
const char *reset_cause_name(reset_cause_t c)
{
    static const char *const names[] = { "por", "bor", "mclr", "wdt", "sw", "cfg", "dmt", "exception", "other" };
    return ((unsigned)c < 9u) ? names[c] : "other";
}
uint32_t reset_exc_code(void) { return 13u; }
uint32_t reset_exc_epc(void) { return 0x9D001234u; }
bool wdt_running(void) { return true; }

/* ---------------- Ethernet / PHY / I2C ---------------- */
static eth_stats_t s_es = { 1234u, 1u, 0u, 567u, 0u };
const eth_stats_t *eth_mac_stats(void) { return &s_es; }
static phy_info_t s_phy;
const phy_info_t *phy_info(void) { return &s_phy; }
bool i2c5_probe(uint8_t addr7) { return (addr7 >= 0x50u) && (addr7 <= 0x53u); }
i2c_result_t i2c5_xfer(uint8_t addr7, const uint8_t *wbuf, uint16_t wlen, uint8_t *rbuf, uint16_t rlen)
{
    uint16_t i;
    (void)wbuf; (void)wlen;
    if (!i2c5_probe(addr7)) {
        return I2C_NACK;
    }
    for (i = 0u; i < rlen; i++) {
        rbuf[i] = (uint8_t)(0xA0u + i);
    }
    return I2C_OK;
}

/* ---------------- ADC ---------------- */
bool adc_ready(void) { return true; }
bool adc_read(uint8_t an, uint8_t samples, uint16_t *raw) { (void)samples; *raw = (uint16_t)((37u * an + 7u) % 4096u); return true; }
uint32_t adc_avdd_mv(void) { return 3301u; }
uint32_t adc_vref_mv(void) { return 3301u; }
bool adc_die_temp_dc(int32_t *temp_dc) { *temp_dc = 415; return true; }

/* ---------------- J3/J4 pins (same table as src/bsp/hdr_io.c) ---------------- */
#define AN_NONE 0xFFu
static const hdr_pin_info_t k_pins[HDR_IO_COUNT] = {
    { "RB0",  "J3.3",  "AN0",  0u,  'B', 0u  }, { "RB1",  "J3.4",  "AN1",  1u,  'B', 1u  },
    { "RB2",  "J3.5",  "AN2",  2u,  'B', 2u  }, { "RB3",  "J3.6",  "AN3",  3u,  'B', 3u  },
    { "RB4",  "J3.7",  "AN4",  4u,  'B', 4u  }, { "RB5",  "J3.8",  "AN45", 45u, 'B', 5u  },
    { "RB8",  "J3.9",  "AN48", 48u, 'B', 8u  }, { "RB9",  "J3.10", "AN49", 49u, 'B', 9u  },
    { "RB10", "J3.11", "AN5",  5u,  'B', 10u }, { "RB11", "J3.12", "AN6",  6u,  'B', 11u },
    { "RB12", "J3.13", "AN7",  7u,  'B', 12u },
    { "RG6",  "J4.3",  NULL, AN_NONE, 'G', 6u  }, { "RG7",  "J4.4",  NULL, AN_NONE, 'G', 7u  },
    { "RG8",  "J4.5",  NULL, AN_NONE, 'G', 8u  }, { "RG9",  "J4.6",  NULL, AN_NONE, 'G', 9u  },
    { "RD9",  "J4.7",  NULL, AN_NONE, 'D', 9u  }, { "RD10", "J4.8",  NULL, AN_NONE, 'D', 10u },
    { "RD2",  "J4.9",  NULL, AN_NONE, 'D', 2u  }, { "RD3",  "J4.10", NULL, AN_NONE, 'D', 3u  },
    { "RF3",  "J4.16", NULL, AN_NONE, 'F', 3u  },
};
static hdr_mode_t s_mode[HDR_IO_COUNT];
static hdr_pull_t s_pull[HDR_IO_COUNT];
static bool       s_od[HDR_IO_COUNT];
static uint8_t    s_lvl[HDR_IO_COUNT];

static bool str_ieq(const char *a, const char *b)
{
    while ((*a != '\0') && (*b != '\0')) {
        if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) { return false; }
        a++; b++;
    }
    return (*a == '\0') && (*b == '\0');
}
int hdr_io_find(const char *name)
{
    unsigned i;
    if (name == NULL) { return -1; }
    for (i = 0u; i < HDR_IO_COUNT; i++) {
        if (str_ieq(name, k_pins[i].name) || str_ieq(name, k_pins[i].hdr) ||
            ((k_pins[i].an_name != NULL) && str_ieq(name, k_pins[i].an_name))) {
            return (int)i;
        }
    }
    return -1;
}
const hdr_pin_info_t *hdr_io_info(unsigned idx) { return (idx < HDR_IO_COUNT) ? &k_pins[idx] : NULL; }
hdr_mode_t hdr_io_mode(unsigned idx) { return s_mode[idx]; }
hdr_pull_t hdr_io_pull(unsigned idx) { return s_pull[idx]; }
bool hdr_io_od(unsigned idx) { return s_od[idx]; }
bool hdr_io_config(unsigned idx, hdr_mode_t mode, hdr_pull_t pull, bool od, uint8_t out_value)
{
    if (idx >= HDR_IO_COUNT) { return false; }
    if ((mode == HDR_MODE_ANALOG) && (k_pins[idx].an == AN_NONE)) { return false; }
    if (od && (mode != HDR_MODE_OUT)) { return false; }
    if (mode == HDR_MODE_ANALOG) { pull = HDR_PULL_NONE; }
    s_mode[idx] = mode;
    s_pull[idx] = pull;
    s_od[idx] = od;
    if (mode == HDR_MODE_OUT) { s_lvl[idx] = out_value ? 1u : 0u; }
    else if (mode == HDR_MODE_IN) { s_lvl[idx] = (pull == HDR_PULL_UP) ? 1u : 0u; }
    return true;
}
bool hdr_io_write(unsigned idx, uint8_t value)
{
    if ((idx >= HDR_IO_COUNT) || (s_mode[idx] != HDR_MODE_OUT)) { return false; }
    s_lvl[idx] = value ? 1u : 0u;
    return true;
}
uint8_t hdr_io_read(unsigned idx) { return (idx < HDR_IO_COUNT) ? s_lvl[idx] : 0u; }
const char *hdr_mode_name(hdr_mode_t m)
{
    switch (m) {
    case HDR_MODE_OUT:    return "out";
    case HDR_MODE_ANALOG: return "analog";
    default:              return "in";
    }
}
const char *hdr_pull_name(hdr_pull_t p)
{
    switch (p) {
    case HDR_PULL_UP:   return "up";
    case HDR_PULL_DOWN: return "down";
    default:            return "none";
    }
}

/* ---------------- set-up ---------------- */
void host_init(void)
{
    static const uint8_t mac[6] = { 0x04u, 0x91u, 0x62u, 0xA1u, 0xB2u, 0xC3u };
    unsigned i;
    memset(&g_netif, 0, sizeof(g_netif));
    memcpy(g_netif.mac, mac, 6u);
    g_netif.ip = 0xC0A80139UL;          /* 192.168.1.57 */
    g_netif.mask = 0xFFFFFF00UL;
    g_netif.gw = 0xC0A80101UL;
    g_netif.dns = 0xC0A80101UL;
    g_netif.mode = IPMODE_DHCP;
    g_netif.link = true;
    config_defaults(&s_cfg, mac);
    s_cfg.valid = true;
    s_phy.present = true;
    s_phy.addr = 0u;
    s_phy.id1 = 0x0007u;
    s_phy.id2 = 0xC131u;
    s_phy.link = true;
    s_phy.full_duplex = true;
    s_phy.speed100 = true;
    for (i = 0u; i < HDR_IO_COUNT; i++) {
        (void)hdr_io_config(i, (k_pins[i].an != AN_NONE) ? HDR_MODE_ANALOG : HDR_MODE_IN, HDR_PULL_NONE, false, 0u);
    }
}

/* Longest values: name 31 chars, exception reset, all tests failing, big counters */
void host_worst_case(void)
{
    unsigned i;
    (void)snprintf(s_cfg.name, sizeof(s_cfg.name), "%s", "abcdefghijklmnopqrstuvwxyz-1234");
    s_mac_src = "derived";
    s_ipmode = "linklocal";
    s_reset = RESET_EXCEPTION;
    g_netif.ip = 0xA9FEFEFEUL;
    g_netif.mask = 0xFFFF0000UL;
    g_netif.gw = 0xFFFFFFFFUL;
    g_netif.dns = 0xFFFFFFFFUL;
    for (i = 0u; i < 9u; i++) {
        s_st[i].pass = false;
    }
    s_es.rx_frames = 4294967295u;
    s_es.tx_frames = 4294967295u;
    s_es.rx_dropped = 2147483647u;
    s_es.rx_errors = 4294967295u;
    g_net_stats.rx_drop = 2147483647u;
    s_led[1] = LEDM_BLINK;
    s_led[2] = LEDM_BLINK;
}
