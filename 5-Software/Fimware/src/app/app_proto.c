/**
 * @file    app_proto.c
 * @brief   JSON application protocol v1 (see Docs, "UDP protocol" and "USB").
 *
 * One dispatcher, app_proto_handle(), serves both transports:
 *  UDP (this file binds the ports):
 *   Port 30303: "discover" requests, replies as limited broadcast to the
 *               requester's port; also used for "hello"/"button" events.
 *   Port 5000 : commands, replies unicast to the requester. Broadcast commands
 *               are executed only with "target":"<our MAC>" and answered by
 *               broadcast (recovery path for a board on a foreign subnet).
 *   A request repeated with the same non-zero "seq" from the same IP:port
 *   within 3 s gets the cached response and is not executed again.
 *  USB (app_usb.c, one request per line): the same commands and replies; every
 *   request gets a reply (also bad JSON, missing cmd, foreign target); no
 *   duplicate cache; "stream" works only here.
 * The UDP replies are byte for byte those of firmware 1.0.1, except the new
 * "usb" block in "status" and the "stream" command (error not_supported).
 */
#include <stdio.h>
#include <string.h>
#include "app/app.h"
#include "app/json.h"
#include "app/led_status.h"
#include "app/selftest.h"
#include "app/config_store.h"
#include "bsp/board.h"
#include "bsp/hdr_io.h"
#include "bsp/adc.h"
#include "bsp/reset.h"
#include "bsp/systick.h"
#include "drivers/eth_mac.h"
#include "drivers/lan8742a.h"
#include "drivers/i2c5.h"
#include "drivers/usb_cdc.h"
#include "app/app_usb.h"
#include "net/net.h"
#include "net/dhcp.h"
#include "net/ipconfig.h"
#include "version.h"
#include "board_config.h"

#define REQ_MAX         APP_REQ_MAX             /* 512 */
#define RESP_MAX        APP_RESP_MAX            /* 1472: one Ethernet frame */
#define RESP_RESERVE    16u
#define DEDUP_MS        3000u
#define I2C_XFER_MAX    32u

typedef const char *(*cmd_fn_t)(const json_obj_t *req, jw_t *w, const char **msg);

static json_obj_t s_req;
static char       s_req_text[REQ_MAX + 1u];
static char       s_resp[RESP_MAX + 1u];
static char       s_last_resp[RESP_MAX + 1u];
static uint16_t   s_last_len;
static int32_t    s_last_seq;
static uint32_t   s_last_ip;
static uint16_t   s_last_port;
static uint32_t   s_last_ms;
static bool       s_last_valid;
static uint32_t   s_cmd_count;
static const app_req_src_t *s_src;          /* source of the request being executed */

_Static_assert(APP_RESP_MAX == UDP_MAX_PAYLOAD, "USB replies have the UDP size limit");

/* Error codes */
#define E_BAD_JSON      "bad_json"
#define E_VERSION       "version"
#define E_UNKNOWN       "unknown_cmd"
#define E_MISSING       "missing_arg"
#define E_BAD_ARG       "bad_arg"
#define E_BAD_PIN       "bad_pin"
#define E_PIN_MODE      "pin_mode"
#define E_I2C_NACK      "i2c_nack"
#define E_I2C_ERROR     "i2c_error"
#define E_PROTECTED     "protected"
#define E_EEPROM        "eeprom"
#define E_BUSY          "busy"
#define E_TOO_LONG      "too_long"          /* USB: line longer than 512 bytes        */
#define E_NOT_SUPPORTED "not_supported"     /* command not available on this transport */
#define E_TARGET        "target"            /* USB: "target" is not this board's MAC   */

uint32_t app_proto_command_count(void)
{
    return s_cmd_count;
}

/* ------------------------------------------------------------------ */
/* Shared writers                                                      */
/* ------------------------------------------------------------------ */
static void jw_ip(jw_t *w, const char *key, uint32_t ip)
{
    char s[16];
    ip_to_str(ip, s);
    jw_str(w, key, s);
}

void app_write_identity(jw_t *w)
{
    char mac[18];
    mac_to_str(g_netif.mac, mac);
    jw_str(w, "board", BOARD_NAME);
    jw_str(w, "hw", BOARD_HW_REV);
    jw_str(w, "fw", FW_VERSION_STRING);
    jw_str(w, "name", app_config()->name);
    jw_str(w, "mac", mac);
    jw_ip(w, "ip", g_netif.ip);
    jw_ip(w, "mask", g_netif.mask);
    jw_str(w, "ip_mode", ipconfig_mode_name());
    jw_bool(w, "link", g_netif.link);
    jw_str(w, "power", pwrsrc_name(pwrsrc_get()));
    jw_uint(w, "uptime_s", systick_uptime_s());
}

static void write_pin(jw_t *w, unsigned idx, bool full)
{
    const hdr_pin_info_t *p = hdr_io_info(idx);
    hdr_mode_t m = hdr_io_mode(idx);
    jw_str(w, "pin", p->name);
    if (full) {
        jw_str(w, "hdr", p->hdr);
        jw_str(w, "an", p->an_name);    /* null when the pin has no ADC input */
    }
    jw_str(w, "mode", hdr_mode_name(m));
    jw_str(w, "pull", hdr_pull_name(hdr_io_pull(idx)));
    jw_bool(w, "od", hdr_io_od(idx));
    if (m == HDR_MODE_ANALOG) {
        jw_null(w, "value");
    } else {
        jw_uint(w, "value", hdr_io_read(idx));
    }
}

static void write_config(jw_t *w)
{
    const board_cfg_t *c = app_config();
    jw_bool(w, "valid", c->valid);
    jw_str(w, "cfg_mode", c->use_static ? "static" : "dhcp");
    jw_ip(w, "static_ip", c->ip);
    jw_ip(w, "static_mask", c->mask);
    jw_ip(w, "static_gw", c->gw);
    jw_str(w, "name", c->name);
}

/* Argument helpers: return an error code or NULL */
static const char *arg_pin(const json_obj_t *r, int *idx, const char **msg)
{
    const char *s;
    bool bad = false;
    if (!json_get_str(r, "pin", &s, &bad)) {
        *msg = bad ? "pin must be a string" : "pin required";
        return bad ? E_BAD_ARG : E_MISSING;
    }
    *idx = hdr_io_find(s);
    if (*idx < 0) {
        *msg = "unknown pin (use e.g. RB0, J3.3 or AN0)";
        return E_BAD_PIN;
    }
    return NULL;
}

static void write_usb(jw_t *w)
{
    usb_cdc_state_t u;
    usb_cdc_get_state(&u);
    jw_obj_begin(w, "usb");
    jw_bool(w, "enabled", u.enabled);
    if (u.enabled) {
        jw_bool(w, "vbus", u.vbus);
        jw_bool(w, "attached", u.attached);
        jw_bool(w, "configured", u.configured);
        jw_bool(w, "suspended", u.suspended);
        jw_bool(w, "dtr", u.dtr);
        jw_str(w, "speed", !u.configured ? "none" : (u.high_speed ? "high" : "full"));
        jw_uint(w, "baud", u.baud);
        jw_uint(w, "rx", u.rx_bytes);
        jw_uint(w, "tx", u.tx_bytes);
        jw_uint(w, "drops", app_usb_drops());
    }
    jw_obj_end(w);
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */
static const char *cmd_discover(const json_obj_t *r, jw_t *w, const char **msg)
{
    (void)r;
    (void)msg;
    app_write_identity(w);
    return NULL;
}

static const char *cmd_status(const json_obj_t *r, jw_t *w, const char **msg)
{
    const phy_info_t *phy = phy_info();
    const eth_stats_t *es = eth_mac_stats();
    char tmp[24];
    int32_t t_dc;
    uint32_t vdd;
    unsigned i;

    (void)r;
    (void)msg;
    app_write_identity(w);
    jw_str(w, "build", FW_BUILD_STRING);
    jw_str(w, "mac_src", app_mac_source());
    jw_ip(w, "gw", g_netif.gw);
    jw_ip(w, "dns", g_netif.dns);
    jw_ip(w, "dhcp_server", dhcp_server());
    jw_uint(w, "lease_s", dhcp_lease_remaining_s());
    jw_str(w, "cfg_mode", app_config()->use_static ? "static" : "dhcp");
    jw_uint(w, "speed", phy->link ? (phy->speed100 ? 100u : 10u) : 0u);
    jw_str(w, "duplex", phy->link ? (phy->full_duplex ? "full" : "half") : "none");
    jw_uint(w, "phy_addr", phy->addr);
    (void)snprintf(tmp, sizeof(tmp), "%04x:%04x", (unsigned)phy->id1, (unsigned)phy->id2);
    jw_str(w, "phy_id", tmp);
    jw_uint(w, "pwr_pin", pwrsrc_pin_level());
    jw_bool(w, "pwr_detect", pwrsrc_detect_supported());
    jw_uint(w, "button", app_button_pressed() ? 1u : 0u);
    if (adc_die_temp_dc(&t_dc)) {
        jw_tenths(w, "temp_c", t_dc);
    } else {
        jw_null(w, "temp_c");
    }
    vdd = adc_avdd_mv();
    if (vdd != 0u) {
        jw_uint(w, "vdd_mv", vdd);
    } else {
        jw_null(w, "vdd_mv");
    }
    jw_uint(w, "sysclk_hz", selftest_sysclk_hz());
    jw_str(w, "reset", reset_cause_name(reset_cause()));
    if (reset_cause() == RESET_EXCEPTION) {
        jw_uint(w, "exc_code", reset_exc_code());
        (void)snprintf(tmp, sizeof(tmp), "0x%08lx", (unsigned long)reset_exc_epc());
        jw_str(w, "exc_epc", tmp);
    }
    jw_bool(w, "wdt", wdt_running());

    jw_obj_begin(w, "selftest");
    jw_bool(w, "pass", selftest_pass());
    jw_uint(w, "mask", selftest_fail_mask());
    jw_arr_begin(w, "fail");
    for (i = 0u; i < ST_COUNT; i++) {
        const st_result_t *t = selftest_result(i);
        if (!t->pass) {
            jw_str(w, NULL, t->name);
        }
    }
    jw_arr_end(w);
    jw_obj_end(w);

    jw_obj_begin(w, "counters");
    jw_uint(w, "rx", es->rx_frames);
    jw_uint(w, "tx", es->tx_frames);
    jw_uint(w, "rx_drop", es->rx_dropped + g_net_stats.rx_drop);
    jw_uint(w, "rx_err", es->rx_errors);
    jw_uint(w, "cmds", s_cmd_count);
    jw_obj_end(w);

    jw_arr_begin(w, "leds");
    jw_str(w, NULL, led_mode_name(led_status_get_mode(1u)));
    jw_str(w, NULL, led_mode_name(led_status_get_mode(2u)));
    jw_arr_end(w);

    write_usb(w);
    return NULL;
}

void app_write_status(jw_t *w)
{
    const char *msg = "";
    (void)cmd_status(NULL, w, &msg);
}

/* Compact live values for "stream" events and the terminal "watch" line. */
void app_write_snapshot(jw_t *w)
{
    const phy_info_t *phy = phy_info();
    int32_t t_dc;
    uint32_t vdd;
    uint32_t io = 0u;
    uint32_t an = 0u;
    unsigned i;

    jw_uint(w, "t_ms", systick_ms());
    jw_uint(w, "uptime_s", systick_uptime_s());
    jw_str(w, "power", pwrsrc_name(pwrsrc_get()));
    jw_bool(w, "link", g_netif.link);
    jw_uint(w, "speed", phy->link ? (phy->speed100 ? 100u : 10u) : 0u);
    jw_str(w, "duplex", phy->link ? (phy->full_duplex ? "full" : "half") : "none");
    jw_ip(w, "ip", g_netif.ip);
    jw_str(w, "ip_mode", ipconfig_mode_name());
    if (adc_die_temp_dc(&t_dc)) {
        jw_tenths(w, "temp_c", t_dc);
    } else {
        jw_null(w, "temp_c");
    }
    vdd = adc_avdd_mv();
    if (vdd != 0u) {
        jw_uint(w, "vdd_mv", vdd);
    } else {
        jw_null(w, "vdd_mv");
    }
    for (i = 0u; i < HDR_IO_COUNT; i++) {
        if (hdr_io_mode(i) == HDR_MODE_ANALOG) {
            an |= (1UL << i);
        } else if (hdr_io_read(i) != 0u) {
            io |= (1UL << i);
        } else {
            /* low */
        }
    }
    jw_uint(w, "io", io);
    jw_uint(w, "analog", an);
    if ((an != 0u) && adc_ready()) {
        uint32_t vref = adc_vref_mv();
        jw_obj_begin(w, "adc");
        for (i = 0u; i < HDR_IO_COUNT; i++) {
            const hdr_pin_info_t *p = hdr_io_info(i);
            uint16_t raw;
            if ((an & (1UL << i)) == 0u) {
                continue;
            }
            if (adc_read(p->an, 4u, &raw)) {
                jw_uint(w, p->name, adc_raw_to_mv(raw, vref));
            } else {
                jw_null(w, p->name);
            }
        }
        jw_obj_end(w);
    } else {
        jw_null(w, "adc");
    }
}

static const char *cmd_selftest(const json_obj_t *r, jw_t *w, const char **msg)
{
    unsigned i;
    (void)r;
    (void)msg;
    selftest_run();
    jw_bool(w, "pass", selftest_pass());
    jw_uint(w, "mask", selftest_fail_mask());
    jw_arr_begin(w, "tests");
    for (i = 0u; i < ST_COUNT; i++) {
        const st_result_t *t = selftest_result(i);
        jw_obj_begin(w, NULL);
        jw_str(w, "name", t->name);
        jw_uint(w, "bit", i);
        jw_bool(w, "pass", t->pass);
        jw_bool(w, "info", t->info);
        jw_str(w, "detail", t->detail);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    return NULL;
}

static const char *cmd_gpio_get(const json_obj_t *r, jw_t *w, const char **msg)
{
    unsigned i;
    int idx;
    if (json_find(r, "pin") != NULL) {
        const char *e = arg_pin(r, &idx, msg);
        if (e != NULL) {
            return e;
        }
        write_pin(w, (unsigned)idx, true);
        return NULL;
    }
    /* Compact list (no hdr/an) so the reply fits in one Ethernet frame */
    jw_arr_begin(w, "pins");
    for (i = 0u; i < HDR_IO_COUNT; i++) {
        jw_obj_begin(w, NULL);
        write_pin(w, i, false);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    return NULL;
}

static bool parse_pull(const char *s, hdr_pull_t *p)
{
    if (strcmp(s, "none") == 0) { *p = HDR_PULL_NONE; return true; }
    if (strcmp(s, "up") == 0)   { *p = HDR_PULL_UP;   return true; }
    if (strcmp(s, "down") == 0) { *p = HDR_PULL_DOWN; return true; }
    return false;
}

static const char *cmd_gpio_mode(const json_obj_t *r, jw_t *w, const char **msg)
{
    int idx;
    const char *s;
    bool bad = false;
    hdr_mode_t mode;
    hdr_pull_t pull = HDR_PULL_NONE;
    bool od = false;
    uint8_t value = 0u;
    const char *e = arg_pin(r, &idx, msg);

    if (e != NULL) {
        return e;
    }
    if (!json_get_str(r, "mode", &s, &bad)) {
        *msg = "mode required (in, out, analog)";
        return bad ? E_BAD_ARG : E_MISSING;
    }
    if (strcmp(s, "in") == 0) {
        mode = HDR_MODE_IN;
    } else if (strcmp(s, "out") == 0) {
        mode = HDR_MODE_OUT;
    } else if (strcmp(s, "analog") == 0) {
        mode = HDR_MODE_ANALOG;
    } else {
        *msg = "mode must be in, out or analog";
        return E_BAD_ARG;
    }
    if (json_get_str(r, "pull", &s, &bad)) {
        if (!parse_pull(s, &pull)) {
            *msg = "pull must be none, up or down";
            return E_BAD_ARG;
        }
    }
    (void)json_get_bool(r, "od", &od, &bad);
    {
        bool bv = false;
        if (json_get_bool(r, "value", &bv, &bad)) {     /* 0/1 or true/false */
            value = bv ? 1u : 0u;
        }
    }
    if (bad) {
        *msg = "bad pull/od/value";
        return E_BAD_ARG;
    }
    if ((mode == HDR_MODE_ANALOG) && (hdr_io_info((unsigned)idx)->an_name == NULL)) {
        *msg = "pin has no analog input";
        return E_BAD_ARG;
    }
    if (od && (mode != HDR_MODE_OUT)) {
        *msg = "od only for mode out";
        return E_BAD_ARG;
    }
    if (!hdr_io_config((unsigned)idx, mode, pull, od, value)) {
        *msg = "configuration refused";
        return E_BAD_ARG;
    }
    write_pin(w, (unsigned)idx, true);
    return NULL;
}

static const char *cmd_gpio_set(const json_obj_t *r, jw_t *w, const char **msg)
{
    int idx;
    bool v = false;
    bool bad = false;
    const char *e = arg_pin(r, &idx, msg);

    if (e != NULL) {
        return e;
    }
    if (!json_get_bool(r, "value", &v, &bad)) {
        *msg = bad ? "value must be 0/1 or true/false" : "value required";
        return bad ? E_BAD_ARG : E_MISSING;
    }
    if (hdr_io_mode((unsigned)idx) != HDR_MODE_OUT) {
        *msg = "pin is not in mode out (use gpio_mode)";
        return E_PIN_MODE;
    }
    (void)hdr_io_write((unsigned)idx, v ? 1u : 0u);
    write_pin(w, (unsigned)idx, true);
    return NULL;
}

static bool adc_one(jw_t *w, unsigned idx, uint8_t samples, uint32_t vref)
{
    const hdr_pin_info_t *p = hdr_io_info(idx);
    uint16_t raw;
    if (!adc_read(p->an, samples, &raw)) {
        return false;
    }
    jw_obj_begin(w, NULL);
    jw_str(w, "pin", p->name);
    jw_str(w, "ch", p->an_name);
    jw_uint(w, "raw", raw);
    jw_uint(w, "mv", adc_raw_to_mv(raw, vref));
    jw_obj_end(w);
    return true;
}

static const char *cmd_adc_read(const json_obj_t *r, jw_t *w, const char **msg)
{
    int32_t samples = 4;
    bool bad = false;
    uint32_t vref;
    unsigned i;
    int idx = -1;

    if (!adc_ready()) {
        *msg = "ADC not ready";
        return E_BUSY;
    }
    if (json_get_int(r, "samples", &samples, &bad) && ((samples < 1) || (samples > 64))) {
        bad = true;
    }
    if (bad) {
        *msg = "samples must be 1..64";
        return E_BAD_ARG;
    }
    if (json_find(r, "pin") != NULL) {
        const char *e = arg_pin(r, &idx, msg);
        if (e != NULL) {
            return e;
        }
        if (hdr_io_mode((unsigned)idx) != HDR_MODE_ANALOG) {
            *msg = "pin is not in mode analog (use gpio_mode)";
            return E_PIN_MODE;
        }
    }

    vref = adc_vref_mv();
    jw_uint(w, "vref_mv", vref);
    jw_arr_begin(w, "adc");
    for (i = 0u; i < HDR_IO_COUNT; i++) {
        if (((idx >= 0) && ((unsigned)idx != i)) || (hdr_io_mode(i) != HDR_MODE_ANALOG)) {
            continue;
        }
        if (!adc_one(w, i, (uint8_t)samples, vref)) {
            *msg = "conversion time-out";
            return E_BUSY;
        }
    }
    jw_arr_end(w);
    return NULL;
}

static const char *cmd_led(const json_obj_t *r, jw_t *w, const char **msg)
{
    int32_t led;
    const char *s;
    bool bad = false;
    led_mode_t m;

    if (!json_get_int(r, "led", &led, &bad) || (led < 1) || (led > 2)) {
        *msg = "led must be 1 (green) or 2 (yellow)";
        return (bad || json_find(r, "led")) ? E_BAD_ARG : E_MISSING;
    }
    if (!json_get_str(r, "mode", &s, &bad) || !led_mode_parse(s, &m)) {
        *msg = "mode must be auto, on, off or blink";
        return (bad || json_find(r, "mode")) ? E_BAD_ARG : E_MISSING;
    }
    led_status_set_mode((uint8_t)led, m);
    jw_int(w, "led", led);
    jw_str(w, "mode", led_mode_name(m));
    return NULL;
}

static const char *cmd_identify(const json_obj_t *r, jw_t *w, const char **msg)
{
    int32_t sec = 10;
    bool bad = false;
    if (json_get_int(r, "seconds", &sec, &bad) && ((sec < 1) || (sec > 60))) {
        bad = true;
    }
    if (bad) {
        *msg = "seconds must be 1..60";
        return E_BAD_ARG;
    }
    led_status_identify((uint32_t)sec);
    jw_int(w, "seconds", sec);
    return NULL;
}

static const char *cmd_reboot(const json_obj_t *r, jw_t *w, const char **msg)
{
    int32_t d = 250;
    bool bad = false;
    if (json_get_int(r, "delay_ms", &d, &bad) && ((d < 100) || (d > 5000))) {
        bad = true;
    }
    if (bad) {
        *msg = "delay_ms must be 100..5000";
        return E_BAD_ARG;
    }
    app_request_reboot((uint32_t)d);
    jw_int(w, "delay_ms", d);
    return NULL;
}

static const char *cmd_config_get(const json_obj_t *r, jw_t *w, const char **msg)
{
    (void)r;
    (void)msg;
    write_config(w);
    return NULL;
}

static const char *get_ip_arg(const json_obj_t *r, const char *key, uint32_t *ip, bool *given, const char **msg)
{
    const char *s;
    bool bad = false;
    *given = false;
    if (json_get_str(r, key, &s, &bad)) {
        if (!str_to_ip(s, ip)) {
            *msg = "bad dotted IPv4 address";
            return E_BAD_ARG;
        }
        *given = true;
    } else if (bad) {
        *msg = "address must be a string";
        return E_BAD_ARG;
    } else {
    }
    return NULL;
}

static const char *cmd_config_set(const json_obj_t *r, jw_t *w, const char **msg)
{
    board_cfg_t n = *app_config();
    const char *s;
    const char *e;
    bool bad = false;
    bool apply = false;
    bool given;
    bool changed;
    uint32_t v;

    if (json_get_str(r, "ip_mode", &s, &bad)) {
        if (strcmp(s, "dhcp") == 0) {
            n.use_static = false;
        } else if (strcmp(s, "static") == 0) {
            n.use_static = true;
        } else {
            *msg = "ip_mode must be dhcp or static";
            return E_BAD_ARG;
        }
    }
    if ((e = get_ip_arg(r, "ip", &v, &given, msg)) != NULL) { return e; }
    if (given) { n.ip = v; }
    if ((e = get_ip_arg(r, "mask", &v, &given, msg)) != NULL) { return e; }
    if (given) { n.mask = v; }
    if ((e = get_ip_arg(r, "gw", &v, &given, msg)) != NULL) { return e; }
    if (given) { n.gw = v; }
    if (json_get_str(r, "name", &s, &bad)) {
        if (!config_name_valid(s)) {
            *msg = "name: 1..31 chars A-Z a-z 0-9 '-', no leading/trailing '-'";
            return E_BAD_ARG;
        }
        strcpy(n.name, s);
    }
    (void)json_get_bool(r, "apply", &apply, &bad);
    if (bad) {
        *msg = "bad argument type";
        return E_BAD_ARG;
    }

    if (n.use_static) {
        if (!mask_is_valid(n.mask) || !ip_is_unicast_host(n.ip, n.mask)) {
            *msg = "static mode needs a valid unicast ip and a contiguous mask";
            return E_BAD_ARG;
        }
        if ((n.gw != 0u) && (((n.gw & n.mask) != (n.ip & n.mask)) || !ip_is_unicast_host(n.gw, n.mask))) {
            *msg = "gw must be 0.0.0.0 or a host in the static subnet";
            return E_BAD_ARG;
        }
    }

    changed = (n.use_static != app_config()->use_static) || (n.ip != app_config()->ip) ||
              (n.mask != app_config()->mask) || (n.gw != app_config()->gw) ||
              (strcmp(n.name, app_config()->name) != 0) || !app_config()->valid;
    if (changed) {
        if (!config_save(&n)) {
            *msg = "EEPROM write failed";
            return E_EEPROM;
        }
        *app_config() = n;
    }
    if (apply) {
        app_request_apply();
    }
    write_config(w);
    jw_bool(w, "reboot_required", changed && !apply);
    return NULL;
}

static const char *cmd_config_reset(const json_obj_t *r, jw_t *w, const char **msg)
{
    board_cfg_t d;
    (void)r;
    if (!config_erase()) {
        *msg = "EEPROM write failed";
        return E_EEPROM;
    }
    config_defaults(&d, g_netif.mac);
    *app_config() = d;
    write_config(w);
    jw_bool(w, "reboot_required", true);
    return NULL;
}

static const char *cmd_i2c_scan(const json_obj_t *r, jw_t *w, const char **msg)
{
    uint8_t a;
    (void)r;
    (void)msg;
    jw_arr_begin(w, "found");
    for (a = 0x08u; a <= 0x77u; a++) {
        if (i2c5_probe(a)) {
            jw_uint(w, NULL, a);
        }
    }
    jw_arr_end(w);
    return NULL;
}

static int hexnib(char c)
{
    if ((c >= '0') && (c <= '9')) { return c - '0'; }
    if ((c >= 'a') && (c <= 'f')) { return c - 'a' + 10; }
    if ((c >= 'A') && (c <= 'F')) { return c - 'A' + 10; }
    return -1;
}

static const char *cmd_i2c_xfer(const json_obj_t *r, jw_t *w, const char **msg)
{
    static const char hex[] = "0123456789abcdef";
    uint8_t wbuf[I2C_XFER_MAX];
    uint8_t rbuf[I2C_XFER_MAX];
    char out[2u * I2C_XFER_MAX + 1u];
    int32_t addr;
    int32_t rlen = 0;
    uint16_t wlen = 0u;
    const char *s;
    bool bad = false;
    i2c_result_t res;
    unsigned i;

    if (!json_get_int(r, "addr", &addr, &bad) || (addr < 0x08) || (addr > 0x77)) {
        *msg = "addr must be 8..119 (0x08..0x77)";
        return (bad || json_find(r, "addr")) ? E_BAD_ARG : E_MISSING;
    }
    if (json_get_str(r, "write", &s, &bad)) {
        size_t n = strlen(s);
        if (((n % 2u) != 0u) || (n > (2u * I2C_XFER_MAX))) {
            *msg = "write: even number of hex digits, max 32 bytes";
            return E_BAD_ARG;
        }
        for (i = 0u; i < (unsigned)(n / 2u); i++) {
            int h = hexnib(s[2u * i]);
            int l = hexnib(s[2u * i + 1u]);
            if ((h < 0) || (l < 0)) {
                *msg = "write: not a hex string";
                return E_BAD_ARG;
            }
            wbuf[i] = (uint8_t)((h << 4) | l);
        }
        wlen = (uint16_t)(n / 2u);
    }
    if (json_get_int(r, "read", &rlen, &bad) && ((rlen < 0) || (rlen > (int32_t)I2C_XFER_MAX))) {
        bad = true;
    }
    if (bad) {
        *msg = "bad write/read argument";
        return E_BAD_ARG;
    }
    if ((wlen == 0u) && (rlen == 0)) {
        *msg = "write and/or read required";
        return E_MISSING;
    }
    /* 0x50..0x57 = on-board 24AA02E48 (MAC + settings): only a 1-byte address
     * pointer write (for a following read) is allowed. */
    if ((addr >= 0x50) && (addr <= 0x57) && (wlen > 1u)) {
        *msg = "0x50..0x57 is the on-board MAC/settings EEPROM";
        return E_PROTECTED;
    }

    res = i2c5_xfer((uint8_t)addr, wbuf, wlen, rbuf, (uint16_t)rlen);
    if (res == I2C_NACK) {
        *msg = "no acknowledge";
        return E_I2C_NACK;
    }
    if (res != I2C_OK) {
        *msg = "bus error or time-out";
        return E_I2C_ERROR;
    }
    for (i = 0u; i < (unsigned)rlen; i++) {
        out[2u * i] = hex[rbuf[i] >> 4];
        out[2u * i + 1u] = hex[rbuf[i] & 0x0Fu];
    }
    out[2u * (unsigned)rlen] = '\0';
    jw_int(w, "addr", addr);
    jw_uint(w, "written", wlen);
    jw_str(w, "data", out);
    return NULL;
}

/* USB only: periodic "stream" event lines (period_ms 0 stops). */
static const char *cmd_stream(const json_obj_t *r, jw_t *w, const char **msg)
{
    int32_t period = 1000;
    bool full = false;
    bool bad = false;

    if ((s_src == NULL) || (s_src->transport != APP_TRANSPORT_USB)) {
        *msg = "stream is only available on the USB port";
        return E_NOT_SUPPORTED;
    }
    if (json_get_int(r, "period_ms", &period, &bad) && (period != 0) &&
        ((period < (int32_t)APP_STREAM_MIN_MS) || (period > (int32_t)APP_STREAM_MAX_MS))) {
        bad = true;
    }
    (void)json_get_bool(r, "full", &full, &bad);
    if (bad) {
        *msg = "period_ms: 0 (stop) or 100..3600000; full: true/false";
        return E_BAD_ARG;
    }
    app_usb_stream_set((uint32_t)period, full);
    jw_int(w, "period_ms", period);
    jw_bool(w, "full", full);
    return NULL;
}

static const struct {
    const char *name;
    cmd_fn_t    fn;
} k_cmds[] = {
    { "discover",     cmd_discover },
    { "status",       cmd_status },
    { "selftest",     cmd_selftest },
    { "gpio_get",     cmd_gpio_get },
    { "gpio_mode",    cmd_gpio_mode },
    { "gpio_set",     cmd_gpio_set },
    { "adc_read",     cmd_adc_read },
    { "led",          cmd_led },
    { "identify",     cmd_identify },
    { "reboot",       cmd_reboot },
    { "config_get",   cmd_config_get },
    { "config_set",   cmd_config_set },
    { "config_reset", cmd_config_reset },
    { "i2c_scan",     cmd_i2c_scan },
    { "i2c_xfer",     cmd_i2c_xfer },
    { "stream",       cmd_stream },
};

/* ------------------------------------------------------------------ */
/* Request handling                                                    */
/* ------------------------------------------------------------------ */
uint16_t app_proto_error(char *out, uint16_t cap, int32_t seq, const char *cmd,
                         const char *err, const char *text)
{
    jw_t w;
    jw_init(&w, out, cap);
    jw_obj_begin(&w, NULL);
    jw_int(&w, "v", PROTO_VERSION);
    jw_int(&w, "seq", seq);
    if (cmd != NULL) {
        jw_str(&w, "cmd", cmd);
    }
    jw_bool(&w, "ok", false);
    jw_str(&w, "err", err);
    jw_str(&w, "msg", text);
    jw_obj_end(&w);
    return w.len;
}

uint16_t app_proto_handle(const app_req_src_t *src, const uint8_t *data, uint16_t len,
                          char *out, uint16_t cap, bool *reply_bcast)
{
    const bool udp = (src->transport == APP_TRANSPORT_UDP);
    const bool disc = udp && src->disc_port;
    const char *cmd;
    const char *tstr;
    const char *err = NULL;
    const char *msg = "";
    int32_t seq = 0;
    int32_t ver = PROTO_VERSION;
    bool bad = false;
    uint8_t tmac[6];
    cmd_fn_t fn = NULL;
    jw_t w;
    jw_mark_t mark;
    unsigned i;

    *reply_bcast = false;
    while ((len > 0u) && ((data[len - 1u] == '\n') || (data[len - 1u] == '\r') ||
                          (data[len - 1u] == ' ') || (data[len - 1u] == '\0'))) {
        len--;
    }
    if (len == 0u) {
        return 0u;
    }
    if (len > REQ_MAX) {
        return udp ? 0u : app_proto_error(out, cap, 0, NULL, E_TOO_LONG, "request longer than 512 bytes");
    }
    memcpy(s_req_text, data, len);
    s_req_text[len] = '\0';

    if (!json_parse_flat(s_req_text, len, &s_req)) {
        if (!disc && !(udp && src->broadcast)) {
            return app_proto_error(out, cap, 0, NULL, E_BAD_JSON, "request must be one flat JSON object");
        }
        return 0u;
    }

    if (!json_get_int(&s_req, "seq", &seq, &bad) || (seq < 0)) {
        seq = 0;
    }

    /* Addressing */
    bad = false;
    if (json_get_str(&s_req, "target", &tstr, &bad)) {
        if (!str_to_mac(tstr, tmac) || (memcmp(tmac, g_netif.mac, 6u) != 0)) {
            /* UDP: for another board, stay silent */
            return udp ? 0u : app_proto_error(out, cap, seq, NULL, E_TARGET, "target is not this board's MAC");
        }
    } else if (bad) {
        return udp ? 0u : app_proto_error(out, cap, seq, NULL, E_BAD_ARG, "target must be a MAC string");
    } else if (udp && src->broadcast && !disc) {
        return 0u;                      /* broadcast command without our MAC */
    } else {
        /* addressed to us */
    }
    *reply_bcast = disc || (udp && src->broadcast);

    bad = false;
    if (!json_get_str(&s_req, "cmd", &cmd, &bad)) {
        if (!disc) {
            return app_proto_error(out, cap, seq, NULL, E_MISSING, "cmd required");
        }
        return 0u;
    }
    if (disc && (strcmp(cmd, "discover") != 0)) {
        return 0u;
    }
    if (json_get_int(&s_req, "v", &ver, &bad) && (ver != PROTO_VERSION)) {
        return app_proto_error(out, cap, seq, cmd, E_VERSION, "protocol version 1 expected");
    }

    /* UDP: duplicate (retransmitted) request: resend the cached response */
    if (udp && !disc && (seq != 0) && s_last_valid && (seq == s_last_seq) &&
        (src->src_ip == s_last_ip) && (src->src_port == s_last_port) &&
        !systick_elapsed(s_last_ms, DEDUP_MS) && (s_last_len < cap)) {
        memcpy(out, s_last_resp, (size_t)s_last_len + 1u);
        return s_last_len;
    }

    s_cmd_count++;
    led_status_activity();

    for (i = 0u; i < (sizeof(k_cmds) / sizeof(k_cmds[0])); i++) {
        if (strcmp(cmd, k_cmds[i].name) == 0) {
            fn = k_cmds[i].fn;
            break;
        }
    }

    jw_init(&w, out, (uint16_t)(cap - RESP_RESERVE));
    jw_obj_begin(&w, NULL);
    jw_int(&w, "v", PROTO_VERSION);
    jw_int(&w, "seq", seq);
    jw_str(&w, "cmd", cmd);
    jw_mark(&w, &mark);
    jw_bool(&w, "ok", true);

    if (fn == NULL) {
        err = E_UNKNOWN;
        msg = "unknown command";
    } else {
        s_src = src;
        err = fn(&s_req, &w, &msg);
        s_src = NULL;
        if ((err == NULL) && w.overflow) {
            err = E_BUSY;
            msg = "response too large";
        }
    }
    if (err != NULL) {
        jw_rewind(&w, &mark);
        jw_bool(&w, "ok", false);
        jw_str(&w, "err", err);
        jw_str(&w, "msg", msg);
    }
    w.cap = cap;                        /* closing brace always fits */
    jw_obj_end(&w);

    if (udp && !disc && (w.len < sizeof(s_last_resp))) {
        memcpy(s_last_resp, out, (size_t)w.len + 1u);
        s_last_len = w.len;
        s_last_seq = seq;
        s_last_ip = src->src_ip;
        s_last_port = src->src_port;
        s_last_ms = systick_ms();
        s_last_valid = true;
    }
    return w.len;
}

static void on_udp(const udp_rx_t *rx, const uint8_t *data, uint16_t len, bool disc_port)
{
    app_req_src_t src;
    bool bcast = false;
    uint16_t n;

    src.transport = APP_TRANSPORT_UDP;
    src.disc_port = disc_port;
    src.broadcast = rx->broadcast;
    src.src_ip = rx->src_ip;
    src.src_port = rx->src_port;
    n = app_proto_handle(&src, data, len, s_resp, (uint16_t)sizeof(s_resp), &bcast);
    if (n > 0u) {
        (void)udp_reply(rx, bcast, s_resp, n);
    }
}

static void on_discovery(const udp_rx_t *rx, const uint8_t *data, uint16_t len)
{
    on_udp(rx, data, len, true);
}

static void on_command(const udp_rx_t *rx, const uint8_t *data, uint16_t len)
{
    on_udp(rx, data, len, false);
}

void app_proto_init(void)
{
    s_last_valid = false;
    s_cmd_count = 0u;
    (void)udp_bind(NET_UDP_DISCOVERY_PORT, on_discovery);
    (void)udp_bind(NET_UDP_COMMAND_PORT, on_command);
}
