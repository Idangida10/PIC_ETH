/**
 * @file    app_term.c
 * @brief   Text commands of the USB terminal ("help", "status", "gpio", ...).
 *
 * Every command is turned into the same JSON request a program would send,
 * executed by the one dispatcher (app_proto_handle) and its JSON reply shown
 * as aligned text; only the formatting is done here. "watch" uses the same
 * status / snapshot writers as the JSON "stream" events.
 */
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "app/app_usb.h"
#include "app/app.h"
#include "app/json.h"
#include "bsp/hdr_io.h"
#include "version.h"
#include "board_config.h"

#define MAX_ARGS    16u
#define NV          12u
#define VLEN        48u

typedef enum { CF_NONE = 0, CF_REBOOT, CF_CONFIG_RESET } confirm_t;

static char      s_req[APP_REQ_MAX + 1u];
static char      s_rep[2048];
static jw_t      s_rw;
static confirm_t s_confirm;

static const char *s_j;                 /* JSON text being shown */
static char      s_v[NV][VLEN];
static unsigned  s_vi;

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/* Value at `path` of s_j as text, "?" if absent (NV results stay valid). */
static const char *V(const char *path)
{
    char *b = s_v[s_vi];
    s_vi = (s_vi + 1u) % NV;
    if (!jr_str(s_j, path, b, VLEN)) {
        b[0] = '?';
        b[1] = '\0';
    }
    return b;
}

static bool B(const char *path)
{
    bool v = false;
    (void)jr_bool(s_j, path, &v);
    return v;
}

/* Decimal digits only (no strtoul: keeps the C library small). */
static bool dec_u32(const char *s, uint32_t *v)
{
    uint32_t acc = 0u;
    if ((*s < '0') || (*s > '9')) {
        return false;
    }
    while ((*s >= '0') && (*s <= '9')) {
        uint32_t d = (uint32_t)(*s - '0');
        if (acc > ((0xFFFFFFFFUL - d) / 10u)) {
            return false;
        }
        acc = acc * 10u + d;
        s++;
    }
    if (*s != '\0') {
        return false;
    }
    *v = acc;
    return true;
}

static uint32_t U(const char *path)
{
    char t[16];
    uint32_t v = 0u;
    if (!jr_str(s_j, path, t, sizeof(t)) || !dec_u32(t, &v)) {
        return 0u;
    }
    return v;
}

static bool is_null(const char *path)
{
    return strcmp(V(path), "null") == 0;
}

static bool eq(const char *a, const char *b)       /* case-insensitive */
{
    while ((*a != '\0') && (*b != '\0')) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == *b;
}

static bool parse_u32(const char *s, uint32_t *v)
{
    return (s != NULL) && dec_u32(s, v);
}

static unsigned split(char *line, char *argv[], unsigned max)
{
    unsigned n = 0u;
    char *p = line;
    while ((*p != '\0') && (n < max)) {
        while (*p == ' ') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        argv[n++] = p;
        while ((*p != '\0') && (*p != ' ')) {
            p++;
        }
        if (*p != '\0') {
            *p++ = '\0';
        }
    }
    return n;
}

static void req(const char *cmd)
{
    jw_init(&s_rw, s_req, (uint16_t)sizeof(s_req));
    jw_obj_begin(&s_rw, NULL);
    jw_str(&s_rw, "cmd", cmd);
}

/* Run the request built with req(); s_rep holds the reply. Prints the error
 * and returns false if the reply is not "ok":true. */
static bool run(void)
{
    app_req_src_t src;
    bool bcast = false;
    bool ok = false;
    uint16_t n;

    jw_obj_end(&s_rw);
    if (s_rw.overflow) {
        term_puts("error: arguments too long\r\n");
        return false;
    }
    memset(&src, 0, sizeof(src));
    src.transport = APP_TRANSPORT_USB;
    n = app_proto_handle(&src, (const uint8_t *)s_req, s_rw.len, s_rep, (uint16_t)(APP_RESP_MAX + 1u), &bcast);
    s_rep[n] = '\0';
    s_j = s_rep;
    if ((n == 0u) || !jr_bool(s_rep, "ok", &ok)) {
        term_puts("error: no reply\r\n");
        return false;
    }
    if (!ok) {
        char msg[128];
        if (!jr_str(s_rep, "msg", msg, (uint16_t)sizeof(msg))) {
            msg[0] = '\0';
        }
        term_printf("error: %s (%s)\r\n", msg, V("err"));
    }
    return ok;
}

static void fmt_uptime(uint32_t s, char *out, size_t cap)
{
    (void)snprintf(out, cap, "%lud %02lu:%02lu:%02lu", (unsigned long)(s / 86400u),
                   (unsigned long)((s / 3600u) % 24u), (unsigned long)((s / 60u) % 60u),
                   (unsigned long)(s % 60u));
}

/* ------------------------------------------------------------------ */
/* Renderers                                                           */
/* ------------------------------------------------------------------ */
static void show_status(const char *j)
{
    char up[24];
    int nfail;
    int i;

    s_j = j;
    term_printf("PIC_ETH %s   hw %s   FW %s   build %s\r\n", V("name"), V("hw"), V("fw"), V("build"));
    term_printf("  power      %s   (PWR_SRC_POE pin %s%s)\r\n", V("power"), V("pwr_pin"),
                B("pwr_detect") ? "" : ", USB/PoE detection not fitted");
    if (B("link")) {
        term_printf("  ethernet   link up, %s Mbit/s %s duplex   PHY addr %s id %s\r\n",
                    V("speed"), V("duplex"), V("phy_addr"), V("phy_id"));
    } else {
        term_printf("  ethernet   no link   PHY addr %s id %s\r\n", V("phy_addr"), V("phy_id"));
    }
    term_printf("  mac        %s (%s)\r\n", V("mac"), V("mac_src"));
    term_printf("  ipv4       %s / %s   gw %s   dns %s\r\n", V("ip"), V("mask"), V("gw"), V("dns"));
    if (strcmp(V("ip_mode"), "dhcp") == 0) {
        const char *lease = V("lease_s");
        term_printf("  ip mode    dhcp (stored: %s)   server %s   lease %s%s\r\n", V("cfg_mode"),
                    V("dhcp_server"), (strcmp(lease, "4294967295") == 0) ? "infinite" : lease,
                    (strcmp(lease, "4294967295") == 0) ? "" : " s");
    } else {
        term_printf("  ip mode    %s (stored: %s)\r\n", V("ip_mode"), V("cfg_mode"));
    }

    if (!B("usb.enabled")) {
        term_puts("  usb        disabled in this firmware build\r\n");
    } else if (!B("usb.vbus")) {
        term_puts("  usb        no host (no VBUS)\r\n");
    } else if (!B("usb.configured")) {
        term_printf("  usb        VBUS present, %s\r\n", B("usb.attached") ? "not configured yet" : "not attached");
    } else {
        term_printf("  usb        %s speed, port %s%s, baud %s (any value works)\r\n",
                    V("usb.speed"), B("usb.dtr") ? "open (DTR)" : "closed",
                    B("usb.suspended") ? ", suspended" : "", V("usb.baud"));
        term_printf("             rx %s B   tx %s B   dropped lines %s\r\n", V("usb.rx"), V("usb.tx"), V("usb.drops"));
    }

    term_printf("  temp       %s C   avdd %s mV   sysclk %lu.%02lu MHz\r\n",
                is_null("temp_c") ? "--" : V("temp_c"), is_null("vdd_mv") ? "--" : V("vdd_mv"),
                (unsigned long)(U("sysclk_hz") / 1000000u), (unsigned long)((U("sysclk_hz") / 10000u) % 100u));
    fmt_uptime(U("uptime_s"), up, sizeof(up));
    term_printf("  uptime     %s (%s s)\r\n", up, V("uptime_s"));
    if (strcmp(V("reset"), "exception") == 0) {
        term_printf("  reset      exception, code %s at %s   watchdog %s\r\n", V("exc_code"), V("exc_epc"),
                    B("wdt") ? "on" : "off");
    } else {
        term_printf("  reset      %s   watchdog %s\r\n", V("reset"), B("wdt") ? "on" : "off");
    }
    term_printf("  selftest   %s   (fail mask 0x%04lx", B("selftest.pass") ? "PASS" : "FAIL",
                (unsigned long)U("selftest.mask"));
    nfail = jr_count(j, "selftest.fail");
    for (i = 0; i < nfail; i++) {
        char path[32];
        (void)snprintf(path, sizeof(path), "selftest.fail.%d", i);
        term_printf("%s%s", (i == 0) ? ": " : " ", V(path));
    }
    term_puts(")\r\n");
    term_printf("  counters   frames rx %s tx %s   dropped %s   errors %s   commands %s\r\n",
                V("counters.rx"), V("counters.tx"), V("counters.rx_drop"), V("counters.rx_err"), V("counters.cmds"));
    term_printf("  leds       1 green %s   2 yellow %s   button %s\r\n", V("leds.0"), V("leds.1"),
                (U("button") != 0u) ? "pressed" : "released");
}

static void pin_header(void)
{
    term_puts("  pin   header adc   mode    pull  od   value\r\n");
}

static void pin_row(const char *el)
{
    const char *save = s_j;
    const char *name;
    const char *val;
    const hdr_pin_info_t *info = NULL;
    int idx;

    s_j = el;
    name = V("pin");
    idx = hdr_io_find(name);
    if (idx >= 0) {
        info = hdr_io_info((unsigned)idx);
    }
    val = V("value");
    term_printf("  %-5s %-6s %-5s %-7s %-5s %-4s %s\r\n", name, (info != NULL) ? info->hdr : "?",
                ((info != NULL) && (info->an_name != NULL)) ? info->an_name : "-",
                V("mode"), V("pull"), B("od") ? "yes" : "no", (strcmp(val, "null") == 0) ? "-" : val);
    s_j = save;
}

static void show_pins(void)
{
    int n = jr_count(s_rep, "pins");
    int i;
    pin_header();
    for (i = 0; i < n; i++) {
        char path[32];
        uint16_t len;
        const char *el;
        (void)snprintf(path, sizeof(path), "pins.%d", i);
        el = jr_find(s_rep, path, &len);
        if (el != NULL) {
            pin_row(el);
        }
    }
}

static void show_config(void)
{
    s_j = s_rep;
    term_printf("  stored     %s\r\n", B("valid") ? "yes" : "no (defaults in use)");
    term_printf("  ip_mode    %s\r\n", V("cfg_mode"));
    term_printf("  static     ip %s   mask %s   gw %s\r\n", V("static_ip"), V("static_mask"), V("static_gw"));
    term_printf("  name       %s\r\n", V("name"));
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */
static void cmd_help(void)
{
    term_puts(
        "Commands (a line starting with { is a JSON request, as over UDP):\r\n"
        "  status                      board status\r\n"
        "  watch [ms] [full]           status line every ms (default 1000, min 100),\r\n"
        "                              'full' = whole status; any key stops\r\n"
        "  gpio                        all J3/J4 pins\r\n"
        "  gpio <pin>                  one pin (pin = J3.3, RB0, AN0, ...)\r\n"
        "  gpio <pin> in|out|an [up|down|none] [od] [0|1]   set the mode\r\n"
        "  gpio <pin> 0|1              drive an output pin\r\n"
        "  adc [pin]                   analog inputs (mV)\r\n"
        "  led                         LED modes\r\n"
        "  led 1|2 auto|on|off|blink   set LED 1 (green) or 2 (yellow)\r\n"
        "  identify [s]                blink both LEDs (default 10 s)\r\n"
        "  selftest                    run the self-test\r\n"
        "  config                      stored network settings\r\n"
        "  config set <key> <value> ... [apply]\r\n"
        "                              keys: ip_mode dhcp|static, ip, mask, gw, name\r\n"
        "  config reset                factory network settings (asks y/N)\r\n"
        "  i2c scan                    I2C addresses that answer\r\n"
        "  reboot                      restart the board (asks y/N)\r\n"
        "  version                     firmware version\r\n"
        "Any baud rate works, e.g. 921600 or 3000000: the port is virtual and the\r\n"
        "real speed is the USB full-speed bus, 12 Mbit/s.\r\n");
}

static void cmd_version(void)
{
    term_printf("PIC_ETH firmware %s (build %s), protocol %d, board hw %s\r\n",
                FW_VERSION_STRING, FW_BUILD_STRING, PROTO_VERSION, BOARD_HW_REV);
    term_printf("USB %04x:%04x CDC-ACM, %s\r\n", (unsigned)USB_VID, (unsigned)USB_PID,
                USB_HIGH_SPEED ? "high speed" : "full speed");
}

static void cmd_status(void)
{
    req("status");
    if (run()) {
        show_status(s_rep);
    }
}

static term_result_t cmd_watch(unsigned argc, char *argv[])
{
    uint32_t ms = APP_WATCH_DEFAULT_MS;
    bool full = false;
    unsigned i;

    for (i = 1u; i < argc; i++) {
        uint32_t v;
        if (eq(argv[i], "off") || eq(argv[i], "stop")) {
            app_usb_watch_set(0u, false);
            term_puts("watch off\r\n");
            return TERM_PROMPT;
        } else if (eq(argv[i], "full")) {
            full = true;
        } else if (parse_u32(argv[i], &v) && (v >= APP_STREAM_MIN_MS) && (v <= APP_STREAM_MAX_MS)) {
            ms = v;
        } else {
            term_printf("usage: watch [ms] [full] | watch off   (ms %u..%lu)\r\n",
                        (unsigned)APP_STREAM_MIN_MS, (unsigned long)APP_STREAM_MAX_MS);
            return TERM_PROMPT;
        }
    }
    term_printf("watch every %lu ms%s - press any key to stop\r\n", (unsigned long)ms, full ? ", full status" : "");
    if (!full) {
        /* same column widths as app_term_watch(); J3/J4: pole levels 0/1, a = analog */
        term_printf("%11s %-7s %-4s %-15s %5s %5s  %-11s  %-9s", "uptime s", "power", "link", "ip",
                    "temp", "avdd", "J3 3..13", "J4 3..16");
        for (i = 0u; i < 11u; i++) {
            term_printf(" %4s", hdr_io_info(i)->name);
        }
        term_puts("\r\n");
    }
    app_usb_watch_set(ms, full);
    return TERM_NO_PROMPT;
}

static void cmd_gpio(unsigned argc, char *argv[])
{
    unsigned i;

    if (argc == 1u) {
        req("gpio_get");
        if (run()) {
            show_pins();
        }
        return;
    }
    if (argc == 2u) {
        req("gpio_get");
        jw_str(&s_rw, "pin", argv[1]);
    } else if ((argc == 3u) && ((strcmp(argv[2], "0") == 0) || (strcmp(argv[2], "1") == 0))) {
        req("gpio_set");
        jw_str(&s_rw, "pin", argv[1]);
        jw_int(&s_rw, "value", (argv[2][0] == '1') ? 1 : 0);
    } else {
        const char *mode = NULL;
        if (eq(argv[2], "in")) {
            mode = "in";
        } else if (eq(argv[2], "out")) {
            mode = "out";
        } else if (eq(argv[2], "an") || eq(argv[2], "analog")) {
            mode = "analog";
        } else {
            term_puts("usage: gpio <pin> in|out|an [up|down|none] [od] [0|1]   or   gpio <pin> 0|1\r\n");
            return;
        }
        req("gpio_mode");
        jw_str(&s_rw, "pin", argv[1]);
        jw_str(&s_rw, "mode", mode);
        for (i = 3u; i < argc; i++) {
            if (eq(argv[i], "pull")) {
                continue;
            } else if (eq(argv[i], "up") || eq(argv[i], "down") || eq(argv[i], "none")) {
                jw_str(&s_rw, "pull", eq(argv[i], "up") ? "up" : (eq(argv[i], "down") ? "down" : "none"));
            } else if (eq(argv[i], "od")) {
                jw_bool(&s_rw, "od", true);
            } else if ((strcmp(argv[i], "0") == 0) || (strcmp(argv[i], "1") == 0)) {
                jw_int(&s_rw, "value", (argv[i][0] == '1') ? 1 : 0);
            } else {
                term_printf("unknown option '%s'\r\n", argv[i]);
                return;
            }
        }
    }
    if (run()) {
        pin_header();
        pin_row(s_rep);
    }
}

static void cmd_adc(unsigned argc, char *argv[])
{
    int n;
    int i;

    req("adc_read");
    if (argc >= 2u) {
        jw_str(&s_rw, "pin", argv[1]);
    }
    if (!run()) {
        return;
    }
    n = jr_count(s_rep, "adc");
    term_printf("  vref %s mV\r\n", V("vref_mv"));
    if (n <= 0) {
        term_puts("  (no pin in analog mode: gpio <pin> an)\r\n");
        return;
    }
    term_puts("  pin   header ch     raw    mV\r\n");
    for (i = 0; i < n; i++) {
        char p[32];
        char ch[32];
        char raw[32];
        char mv[32];
        const char *name;
        int idx;
        (void)snprintf(p, sizeof(p), "adc.%d.pin", i);
        (void)snprintf(ch, sizeof(ch), "adc.%d.ch", i);
        (void)snprintf(raw, sizeof(raw), "adc.%d.raw", i);
        (void)snprintf(mv, sizeof(mv), "adc.%d.mv", i);
        name = V(p);
        idx = hdr_io_find(name);
        term_printf("  %-5s %-6s %-6s %-6s %s\r\n", name, (idx >= 0) ? hdr_io_info((unsigned)idx)->hdr : "?",
                    V(ch), V(raw), V(mv));
    }
}

static void cmd_led(unsigned argc, char *argv[])
{
    int led = 0;
    if (argc == 1u) {
        req("status");
        if (run()) {
            term_printf("  LED 1 (green)  %s\r\n  LED 2 (yellow) %s\r\n", V("leds.0"), V("leds.1"));
        }
        return;
    }
    if ((strcmp(argv[1], "1") == 0) || eq(argv[1], "green")) {
        led = 1;
    } else if ((strcmp(argv[1], "2") == 0) || eq(argv[1], "yellow")) {
        led = 2;
    } else {
        led = 0;
    }
    if ((led == 0) || (argc != 3u)) {
        term_puts("usage: led 1|2 auto|on|off|blink\r\n");
        return;
    }
    req("led");
    jw_int(&s_rw, "led", led);
    jw_str(&s_rw, "mode", argv[2]);
    if (run()) {
        term_printf("  LED %s (%s): %s\r\n", V("led"), (led == 1) ? "green" : "yellow", V("mode"));
    }
}

static void cmd_identify(unsigned argc, char *argv[])
{
    req("identify");
    if (argc >= 2u) {
        jw_str(&s_rw, "seconds", argv[1]);      /* decimal string accepted */
    }
    if (run()) {
        term_printf("  identify: both LEDs alternate for %s s\r\n", V("seconds"));
    }
}

static void cmd_selftest(void)
{
    int n;
    int i;
    req("selftest");
    if (!run()) {
        return;
    }
    term_printf("  selftest %s   (fail mask 0x%04lx)\r\n", B("pass") ? "PASS" : "FAIL", (unsigned long)U("mask"));
    term_puts("  bit  test        class  result  detail\r\n");
    n = jr_count(s_rep, "tests");
    for (i = 0; i < n; i++) {
        char path[32];
        uint16_t len;
        const char *el;
        const char *save = s_j;
        bool pass;
        bool info;
        (void)snprintf(path, sizeof(path), "tests.%d", i);
        el = jr_find(s_rep, path, &len);
        if (el == NULL) {
            continue;
        }
        s_j = el;
        pass = B("pass");
        info = B("info");
        term_printf("  %3s  %-11s %-6s %-7s %s\r\n", V("bit"), V("name"), info ? "info" : "fault",
                    info ? (pass ? "yes" : "no") : (pass ? "pass" : "FAIL"), V("detail"));
        s_j = save;
    }
}

static void cmd_config(unsigned argc, char *argv[])
{
    unsigned i;

    if (argc == 1u) {
        req("config_get");
        if (run()) {
            show_config();
        }
        return;
    }
    if (eq(argv[1], "reset") && (argc == 2u)) {
        s_confirm = CF_CONFIG_RESET;
        term_puts("erase the stored network settings (DHCP, default name)? [y/N] ");
        return;
    }
    if (!eq(argv[1], "set") || (argc < 3u)) {
        term_puts("usage: config | config set <key> <value> ... [apply] | config reset\r\n");
        return;
    }
    req("config_set");
    for (i = 2u; i < argc; i++) {
        if (eq(argv[i], "apply")) {
            jw_bool(&s_rw, "apply", true);
        } else if (eq(argv[i], "dhcp") || eq(argv[i], "static")) {
            jw_str(&s_rw, "ip_mode", eq(argv[i], "dhcp") ? "dhcp" : "static");
        } else if ((eq(argv[i], "ip_mode") || eq(argv[i], "ip") || eq(argv[i], "mask") ||
                    eq(argv[i], "gw") || eq(argv[i], "name")) && ((i + 1u) < argc)) {
            char key[8];
            unsigned k;
            for (k = 0u; (k + 1u < sizeof(key)) && (argv[i][k] != '\0'); k++) {
                key[k] = (char)tolower((unsigned char)argv[i][k]);
            }
            key[k] = '\0';
            jw_str(&s_rw, key, argv[i + 1u]);
            i++;
        } else {
            term_printf("unknown or incomplete setting '%s'\r\n", argv[i]);
            return;
        }
    }
    if (run()) {
        bool reboot = B("reboot_required");
        show_config();
        term_puts(reboot ? "  saved; takes effect after 'reboot' (or add 'apply')\r\n" : "  saved\r\n");
    }
}

static void cmd_i2c(unsigned argc, char *argv[])
{
    int n;
    int i;
    if ((argc != 2u) || !eq(argv[1], "scan")) {
        term_puts("usage: i2c scan   (transfers: JSON {\"cmd\":\"i2c_xfer\",...})\r\n");
        return;
    }
    req("i2c_scan");
    if (!run()) {
        return;
    }
    n = jr_count(s_rep, "found");
    term_puts("  I2C5 (on-board bus):");
    for (i = 0; i < n; i++) {
        char path[32];
        (void)snprintf(path, sizeof(path), "found.%d", i);
        term_printf(" 0x%02lx", (unsigned long)U(path));
    }
    term_printf("%s\r\n", (n <= 0) ? " no device" : "");
}

static void do_confirmed(confirm_t c)
{
    if (c == CF_REBOOT) {
        req("reboot");
        if (run()) {
            term_printf("rebooting in %s ms\r\n", V("delay_ms"));
        }
    } else if (c == CF_CONFIG_RESET) {
        req("config_reset");
        if (run()) {
            show_config();
            term_puts("  erased; takes effect after 'reboot'\r\n");
        }
    } else {
        /* nothing pending */
    }
}

/* ------------------------------------------------------------------ */
/* Entry points                                                        */
/* ------------------------------------------------------------------ */
void app_term_reset(void)
{
    s_confirm = CF_NONE;
}

term_result_t app_term_exec(char *line)
{
    char *argv[MAX_ARGS];
    unsigned argc;
    char *p = line;

    while (*p == ' ') {
        p++;
    }
    if (s_confirm != CF_NONE) {
        confirm_t c = s_confirm;
        s_confirm = CF_NONE;
        argc = split(p, argv, MAX_ARGS);
        if ((argc == 1u) && (eq(argv[0], "y") || eq(argv[0], "yes"))) {
            do_confirmed(c);
        } else {
            term_puts("cancelled\r\n");
        }
        return TERM_PROMPT;
    }
    if (*p == '{') {
        /* JSON typed after editing the line: answer as JSON */
        app_req_src_t src;
        bool bcast = false;
        uint16_t n;
        memset(&src, 0, sizeof(src));
        src.transport = APP_TRANSPORT_USB;
        n = app_proto_handle(&src, (const uint8_t *)p, (uint16_t)strlen(p), s_rep,
                             (uint16_t)(APP_RESP_MAX + 1u), &bcast);
        s_rep[n] = '\0';
        term_puts(s_rep);
        term_puts("\r\n");
        return TERM_PROMPT;
    }
    argc = split(p, argv, MAX_ARGS);
    if (argc == 0u) {
        return TERM_PROMPT;
    }
    if (eq(argv[0], "help") || eq(argv[0], "?")) {
        cmd_help();
    } else if (eq(argv[0], "status")) {
        cmd_status();
    } else if (eq(argv[0], "watch")) {
        return cmd_watch(argc, argv);
    } else if (eq(argv[0], "gpio")) {
        cmd_gpio(argc, argv);
    } else if (eq(argv[0], "adc")) {
        cmd_adc(argc, argv);
    } else if (eq(argv[0], "led")) {
        cmd_led(argc, argv);
    } else if (eq(argv[0], "identify")) {
        cmd_identify(argc, argv);
    } else if (eq(argv[0], "selftest")) {
        cmd_selftest();
    } else if (eq(argv[0], "config")) {
        cmd_config(argc, argv);
        if (s_confirm != CF_NONE) {
            return TERM_NO_PROMPT;
        }
    } else if (eq(argv[0], "i2c")) {
        cmd_i2c(argc, argv);
    } else if (eq(argv[0], "reboot")) {
        s_confirm = CF_REBOOT;
        term_puts("reboot the board? [y/N] ");
        return TERM_NO_PROMPT;
    } else if (eq(argv[0], "version")) {
        cmd_version();
    } else {
        term_printf("unknown command '%s' - type help\r\n", argv[0]);
    }
    return TERM_PROMPT;
}

void app_term_watch(bool full)
{
    jw_t w;
    char up[24];

    jw_init(&w, s_rep, (uint16_t)sizeof(s_rep));
    jw_obj_begin(&w, NULL);
    if (full) {
        app_write_status(&w);
    } else {
        app_write_snapshot(&w);
    }
    jw_obj_end(&w);
    term_begin();
    if (w.overflow) {
        term_puts("watch: sample too large\r\n");
    } else if (full) {
        s_j = s_rep;
        fmt_uptime(U("uptime_s"), up, sizeof(up));
        term_printf("--- %s ---\r\n", up);
        show_status(s_rep);
    } else {
        uint32_t io;
        uint32_t an;
        char j3[12];
        char j4[10];
        char link[8];
        unsigned i;

        s_j = s_rep;
        io = U("io");
        an = U("analog");
        for (i = 0u; i < HDR_IO_COUNT; i++) {
            char ch = ((an >> i) & 1u) ? 'a' : (((io >> i) & 1u) ? '1' : '0');
            if (i < 11u) {
                j3[i] = ch;
            } else {
                j4[i - 11u] = ch;
            }
        }
        j3[11] = '\0';
        j4[9] = '\0';
        if (B("link")) {
            (void)snprintf(link, sizeof(link), "%s%c", V("speed"), (strcmp(V("duplex"), "full") == 0) ? 'F' : 'H');
        } else {
            (void)snprintf(link, sizeof(link), "down");
        }
        /* one fixed-width line (131 columns): analog mV of the 11 J3 pins, "-" when digital */
        term_printf("%9lu.%lu %-7s %-4s %-15s %5s %5s  %-11s  %-9s",
                    (unsigned long)U("uptime_s"), (unsigned long)((U("t_ms") % 1000u) / 100u), V("power"), link,
                    V("ip"), is_null("temp_c") ? "--" : V("temp_c"), is_null("vdd_mv") ? "--" : V("vdd_mv"), j3, j4);
        for (i = 0u; i < 11u; i++) {
            if (((an >> i) & 1u) != 0u) {
                char path[32];
                (void)snprintf(path, sizeof(path), "adc.%s", hdr_io_info(i)->name);
                term_printf(" %4s", V(path));
            } else {
                term_puts("    -");
            }
        }
        term_puts("\r\n");
    }
    (void)term_end(true);
}
