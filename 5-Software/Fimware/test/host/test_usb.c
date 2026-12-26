/**
 * @file    test_usb.c
 * @brief   Host tests of the USB front end (app_usb.c, app_term.c) and the
 *          shared dispatcher (app_proto.c) with the USB driver stubbed out.
 *          Prints PASS/FAIL per check and writes transcript.txt (a terminal
 *          session as a user would see it) for the manual.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "host.h"
#include "app/app.h"
#include "app/app_usb.h"
#include "app/json.h"
#include "drivers/usb_cdc.h"
#include "drivers/usb_desc.h"

static int  s_fail;
static int  s_pass;
static char s_o[1u << 18];
static FILE *s_tr;

#define CHECK(c, what)                                                          \
    do {                                                                        \
        if (c) { s_pass++; }                                                    \
        else { s_fail++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, what); } \
    } while (0)

/* Run the main loop `passes` times (1 ms each). */
static void pump(int passes)
{
    int i;
    for (i = 0; i < passes; i++) {
        usb_cdc_task();
        app_usb_task();
        host_ms += 1u;
    }
}

/* Everything the host received since the last call. */
static const char *take(void)
{
    size_t n = usb_host_take(s_o, sizeof(s_o));
    if (s_tr != NULL) {
        fwrite(s_o, 1u, n, s_tr);
    }
    return s_o;
}

static void send(const char *s)
{
    if (s_tr != NULL) {
        /* the terminal shows the echo, not the keys */
    }
    usb_host_feed(s, strlen(s));
}

static int count(const char *hay, const char *needle)
{
    int n = 0;
    size_t l = strlen(needle);
    const char *p = hay;
    while ((p = strstr(p, needle)) != NULL) {
        n++;
        p += l;
    }
    return n;
}

static bool has(const char *hay, const char *needle) { return strstr(hay, needle) != NULL; }
static bool starts(const char *s, const char *pre) { return strncmp(s, pre, strlen(pre)) == 0; }
static bool ends(const char *s, const char *suf)
{
    size_t a = strlen(s);
    size_t b = strlen(suf);
    return (a >= b) && (strcmp(s + a - b, suf) == 0);
}
#define BANNER_END " FW 1.1.0 - type help\r\npic_eth> "

static void show(const char *title, const char *o)
{
    printf("---- %s ----\n", title);
    for (; *o != '\0'; o++) {
        if (*o == '\r') { fputs("<CR>", stdout); }
        else if (*o == '\b') { fputs("<BS>", stdout); }
        else { putchar(*o); }
    }
    printf("\n");
}

/* ------------------------------------------------------------------ */
static void test_jr(void)
{
    const char *j = "{\"a\":1,\"b\":\"x\\\"y\\u0041\",\"c\":{\"d\":[10,20,{\"e\":true}],\"f\":null},\"g\":-5,\"h\":false}";
    char t[32];
    int32_t v = 0;
    bool b = false;
    uint16_t len = 0;

    CHECK(jr_int(j, "a", &v) && (v == 1), "jr_int a");
    CHECK(jr_str(j, "b", t, sizeof(t)) && (strcmp(t, "x\"yA") == 0), "jr_str escapes");
    CHECK(jr_int(j, "c.d.1", &v) && (v == 20), "jr_int array index");
    CHECK(jr_bool(j, "c.d.2.e", &b) && b, "jr_bool nested");
    CHECK(jr_count(j, "c.d") == 3, "jr_count array");
    CHECK(jr_count(j, "c") == 2, "jr_count object");
    CHECK(jr_str(j, "c.f", t, sizeof(t)) && (strcmp(t, "null") == 0), "jr_str null raw");
    CHECK(jr_int(j, "g", &v) && (v == -5), "jr_int negative");
    CHECK(jr_bool(j, "h", &b) && !b, "jr_bool false");
    CHECK(jr_find(j, "zz", &len) == NULL, "jr_find missing");
    CHECK(jr_find(j, "c.d.3", &len) == NULL, "jr_find index past end");
    CHECK(jr_str(j, "b", t, 3u) && (strcmp(t, "x\"") == 0), "jr_str truncates to cap - 1");
    CHECK(jr_str("{\"s\":\"a\\u0001\\u00e9b\"}", "s", t, sizeof(t)) && (strcmp(t, "a??b") == 0), "jr_str \\u control / non-ASCII -> ?");
    CHECK(jr_find("{\"a\":[1,", "a.0", &len) != NULL, "jr_find truncated still finds first");
    CHECK(jr_find("{\"a\":[1,", "a.1", &len) == NULL, "jr_find truncated");
}

/* ------------------------------------------------------------------ */
static void test_desc(void)
{
    static const uint8_t mac[6] = { 0x04u, 0x91u, 0x62u, 0xA1u, 0xB2u, 0xC3u };
    static const char want[] = "049162A1B2C3";
    const uint8_t *d;
    uint16_t n = 0u;
    unsigned i;
    bool ok = true;

    usb_desc_build_serial(mac);
    d = usb_desc_get(USB_DT_STRING, USB_STR_SERIAL, false, &n);
    CHECK((d != NULL) && (n == 26u) && (d[0] == 26u) && (d[1] == USB_DT_STRING), "serial descriptor header");
    for (i = 0u; (d != NULL) && (i < 12u); i++) {
        ok = ok && (d[2u + 2u * i] == (uint8_t)want[i]) && (d[3u + 2u * i] == 0u);
    }
    CHECK(ok, "serial = MAC as 12 upper-case hex digits, UTF-16LE");
    d = usb_desc_get(USB_DT_DEVICE, 0u, false, &n);
    CHECK((d == usb_desc_device) && (n == 18u), "GET_DESCRIPTOR device");
    d = usb_desc_get(USB_DT_CONFIGURATION, 0u, false, &n);
    CHECK((d == usb_desc_config_fs) && (n == 75u), "GET_DESCRIPTOR configuration 0");
    CHECK(usb_desc_get(USB_DT_CONFIGURATION, 1u, false, &n) == NULL, "configuration 1 -> stall");
    CHECK((usb_desc_get(USB_DT_STRING, 0u, false, &n) == usb_desc_lang) && (n == 4u), "string 0");
    CHECK(usb_desc_get(USB_DT_STRING, 1u, false, &n) == usb_desc_str_name, "string 1");
    CHECK(usb_desc_get(USB_DT_STRING, 2u, false, &n) == usb_desc_str_name, "string 2");
    CHECK(usb_desc_get(USB_DT_STRING, 4u, false, &n) == NULL, "string 4 -> stall");
    CHECK(usb_desc_get(USB_DT_STRING, 0xEEu, false, &n) == NULL, "string 0xEE (MS OS) -> stall");
#if !USB_HIGH_SPEED
    CHECK(usb_desc_get(USB_DT_DEVICE_QUALIFIER, 0u, false, &n) == NULL, "full-speed build: no device qualifier (stall)");
    CHECK(usb_desc_get(USB_DT_OTHER_SPEED_CONFIG, 0u, false, &n) == NULL, "full-speed build: no other-speed config");
#endif
    CHECK(usb_desc_get(0x21u, 0u, false, &n) == NULL, "HID / class descriptor -> stall");
}

/* ------------------------------------------------------------------ */
static void test_session(void)
{
    const char *o;

    usb_host_set(true, false);
    pump(3);
    o = take();
    CHECK(o[0] == '\0', "no output before DTR");
    app_usb_event("{\"v\":1,\"event\":\"button\"}", 25u);
    pump(1);
    CHECK(take()[0] == '\0', "no event before DTR");

    usb_host_set(true, true);
    pump(2);
    o = take();
    show("banner", o);
    CHECK(strcmp(o, "PIC_ETH pic-eth-a1b2c3" BANNER_END) == 0, "banner + prompt on DTR");
}

static void test_json_lines(void)
{
    const char *o;
    int32_t seq = 0;

    /* split over two USB packets */
    send("{\"cmd\":\"disc");
    pump(2);
    CHECK(take()[0] == '\0', "no output for half a JSON line (no echo)");
    send("over\",\"seq\":1}\r\n");
    pump(2);
    o = take();
    show("split json", o);
    CHECK(starts(o, "\r\n{\"v\":1,\"seq\":1,\"cmd\":\"discover\",\"ok\":true,"),
          "JSON reply starts at column 0 after the prompt");
    CHECK((count(o, "\r\n") == 2) && (o[strlen(o) - 1u] == '\n'), "one reply line, CR LF");
    CHECK(has(o, "\"serial\"") || has(o, "\"mac\""), "discover reply has identity");
    CHECK(!has(o, "pic_eth> "), "no prompt after a JSON reply");

    /* three requests in one packet: one per main-loop pass */
    send("{\"cmd\":\"led\",\"seq\":2}\n{\"cmd\":\"led\",\"seq\":3}\r\n{\"cmd\":\"led\",\"seq\":4}\r");
    usb_cdc_task();
    app_usb_task();
    o = take();
    CHECK((count(o, "\"seq\":2") == 1) && (count(o, "\"seq\":3") == 0), "one line per pass");
    pump(3);
    o = take();
    CHECK((count(o, "\"seq\":3") == 1) && (count(o, "\"seq\":4") == 1), "other two lines follow");
    CHECK(count(o, "\r\n") == 2, "CR LF, LF and CR each end one line");
    send("\n");                         /* LF after the last CR: not an empty line */
    pump(2);
    CHECK(take()[0] == '\0', "LF after CR ignored");

    /* overlong JSON, then recovery */
    {
        static char big[700];
        memset(big, 'a', sizeof(big));
        memcpy(big, "{\"cmd\":\"discover\",\"pad\":\"", 25);
        big[sizeof(big) - 3u] = '"';
        big[sizeof(big) - 2u] = '}';
        big[sizeof(big) - 1u] = '\0';
        send(big);
        send("\r\n");
        pump(3);
        o = take();
        show("too long", o);
        CHECK(has(o, "\"ok\":false,\"err\":\"too_long\""), "overlong JSON -> too_long");
        CHECK(count(o, "\r\n") == 1, "exactly one reply");
        send("{\"cmd\":\"discover\",\"seq\":5}\n");
        pump(2);
        o = take();
        CHECK(has(o, "\"seq\":5,\"cmd\":\"discover\",\"ok\":true"), "recovered after too_long");
    }

    /* exactly 512 bytes is accepted */
    {
        static char line[513];
        memset(line, ' ', sizeof(line));
        memcpy(line, "{\"cmd\":\"discover\",\"seq\":6}", 26);
        line[512] = '\0';
        send(line);
        send("\n");
        pump(2);
        o = take();
        CHECK(has(o, "\"seq\":6,\"cmd\":\"discover\",\"ok\":true"), "512-byte line accepted");
    }

    send("{bad}\n");
    pump(2);
    o = take();
    CHECK(has(o, "\"err\":\"bad_json\""), "bad_json");
    send("{\"seq\":7}\n");
    pump(2);
    o = take();
    CHECK(has(o, "\"seq\":7,\"ok\":false,\"err\":\"missing_arg\""), "missing cmd");
    send("{\"cmd\":\"status\",\"seq\":8,\"target\":\"04:91:62:a1:b2:c4\"}\n");
    pump(2);
    o = take();
    CHECK(has(o, "\"seq\":8,\"ok\":false,\"err\":\"target\""), "foreign target answered on USB");
    send("{\"cmd\":\"status\",\"seq\":9,\"target\":7}\n");
    pump(2);
    o = take();
    CHECK(has(o, "\"seq\":9,\"ok\":false,\"err\":\"bad_arg\""), "non-string target");
    send("{\"cmd\":\"discover\",\"seq\":10,\"target\":\"04:91:62:A1:B2:C3\"}\n");
    pump(2);
    o = take();
    CHECK(has(o, "\"seq\":10,\"cmd\":\"discover\",\"ok\":true"), "own target accepted");
    send("{\"cmd\":\"discover\",\"seq\":10}\n");
    pump(2);
    o = take();
    CHECK(has(o, "\"seq\":10,\"cmd\":\"discover\",\"ok\":true"), "same seq executed again (no UDP cache on USB)");

    /* status: the usb block and its size */
    send("{\"cmd\":\"status\",\"seq\":11}\n");
    pump(2);
    o = take();
    CHECK(has(o, "\"usb\":{\"enabled\":true,\"vbus\":true,\"attached\":true,\"configured\":true,"
                 "\"suspended\":false,\"dtr\":true,\"speed\":\"full\",\"baud\":921600,"), "status.usb block");
    CHECK(jr_int(strchr(o, '{'), "seq", &seq) && (seq == 11), "status parses");
}

static void test_terminal(void)
{
    const char *o;

    send("helo\b");
    pump(1);
    send("p\r");
    pump(2);
    o = take();
    show("echo + backspace", o);
    CHECK(starts(o, "helo\b \bp\r\nCommands"), "echo, backspace, help");
    CHECK(has(o, "Any baud rate works, e.g. 921600 or 3000000"), "help names the baud rule");
    CHECK(ends(o, "pic_eth> "), "prompt after help");

    send("stat\x1b[Aus\r\n");
    pump(3);
    o = take();
    CHECK(starts(o, "status\r\n"), "ESC [ A filtered, CR LF = one line");
    CHECK(has(o, "  ip         ") || has(o, "ip "), "status text");
    CHECK(count(o, "pic_eth> ") == 1, "one prompt for CR LF");

    send("reboot\x03");
    pump(2);
    o = take();
    CHECK(strcmp(o, "reboot^C\r\npic_eth> ") == 0, "Ctrl-C cancels the line");
    CHECK(host_reboot_requests == 0, "nothing executed");

    send("abc\x15xyz\r");
    pump(2);
    o = take();
    CHECK(has(o, "abc\b \b\b \b\b \bxyz\r\nunknown command 'xyz'"), "Ctrl-U erases");

    {
        static char big[600];
        memset(big, 'x', sizeof(big) - 1u);
        big[sizeof(big) - 1u] = '\0';
        send(big);
        send("\r");
        pump(3);
        o = take();
        CHECK(has(o, "error: line too long (max 512 characters)"), "text line too long");
        CHECK(count(o, "x") == 512 + 1, "echo stops at 512");   /* + 'x' in "max" */
    }

    send("reboot\r");
    pump(2);
    o = take();
    CHECK(has(o, "reboot the board? [y/N] ") && !has(o, "pic_eth> "), "reboot asks");
    send("n\r");
    pump(2);
    o = take();
    CHECK(has(o, "cancelled") && (host_reboot_requests == 0), "reboot N");
    send("reboot\r");
    pump(2);
    send("y\r");
    pump(2);
    o = take();
    CHECK(has(o, "rebooting in") && (host_reboot_requests == 1), "reboot y");

    send("config reset\r");
    pump(2);
    send("\r");
    pump(2);
    o = take();
    CHECK(has(o, "[y/N]") && has(o, "cancelled"), "config reset: Enter = No");

    /* a JSON request typed by hand after editing */
    send("x\b{\"cmd\":\"discover\",\"seq\":12}\r");
    pump(2);
    o = take();
    show("edited JSON", o);
    CHECK(has(o, "{\"v\":1,\"seq\":12,\"cmd\":\"discover\",\"ok\":true"), "edited JSON line answered as JSON");
}

static void test_commands(void)
{
    static const char *const cmds[] = {
        "version", "status", "gpio", "gpio j3.3", "gpio RG6 out 1", "gpio RG6 0", "gpio RG7 in up",
        "gpio RG8 out od 1", "gpio RB1 an", "gpio X9", "gpio RG6 sideways", "adc", "adc AN1", "adc RG6",
        "led", "led 1 on", "led 2 blink", "led 3 on", "led 1 auto", "identify 5", "identify",
        "selftest", "config", "config set name bench-2", "config set ip_mode static",
        "config set ip_mode static ip 10.0.0.9 mask 255.255.255.0 gw 10.0.0.1 apply",
        "config set name -bad-", "i2c scan", "i2c", "watch 5", "watch off", "foo",
    };
    unsigned i;
    const char *o;

    for (i = 0u; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        send(cmds[i]);
        send("\r");
        pump(2);
        o = take();
        show(cmds[i], o);
        CHECK(starts(o, cmds[i]), "command echoed");
        CHECK(ends(o, "pic_eth> "), "prompt after command");
        CHECK(strlen(o) < 3200u, "reply fits");
        if (strcmp(cmds[i], "version") == 0) {
            CHECK(has(o, "PIC_ETH firmware 1.1.0") && has(o, "USB 04d8:000a CDC-ACM, full speed"), "version text");
        } else if (strcmp(cmds[i], "gpio RG6 out 1") == 0) {
            CHECK(!has(o, "error"), "gpio mode ok");
        } else if (strcmp(cmds[i], "gpio X9") == 0) {
            CHECK(has(o, "error"), "unknown pin reported");
        } else if (strcmp(cmds[i], "i2c scan") == 0) {
            CHECK(has(o, "0x50 0x51 0x52 0x53"), "i2c scan list");
        } else if (strcmp(cmds[i], "watch 5") == 0) {
            CHECK(has(o, "usage: watch"), "watch period below 100 rejected");
        } else if (strcmp(cmds[i], "foo") == 0) {
            CHECK(has(o, "unknown command 'foo' - type help"), "unknown command");
        } else {
            /* rendering checked by eye in the log */
        }
    }
    CHECK(host_apply_requests == 1, "config set ... apply requested once");
    host_init();                        /* default name again */
}

static void test_watch(void)
{
    const char *o;
    uint32_t d0;
    size_t pend;
    int i;

    send("watch 200\r");
    pump(1);
    o = take();
    show("watch start", o);
    CHECK(has(o, "watch every 200 ms - press any key to stop"), "watch started");
    CHECK(has(o, "uptime s") && (count(o, "\r\n") == 4), "legend + first line at once");
    pump(199);
    CHECK(take()[0] == '\0', "nothing before 200 ms");
    pump(1);
    CHECK(count(take(), "\r\n") == 1, "second line after 200 ms");
    host_ms += 1000u;                   /* a 1 s stall: one line, no catch-up */
    pump(1);
    CHECK(count(take(), "\r\n") == 1, "no catch-up");
    send("\r");
    pump(2);
    o = take();
    CHECK(strcmp(o, "watch stopped\r\npic_eth> ") == 0, "Enter stops watch");
    pump(500);
    CHECK(take()[0] == '\0', "silent after stop");

    send("watch 100 full\r");
    pump(1);
    o = take();
    CHECK(has(o, "--- 0 d 00:") || has(o, "--- "), "full watch block");
    send("watch off\r");
    pump(3);
    o = take();
    show("watch off while watching", o);
    CHECK(has(o, "watch stopped\r\npic_eth> watch off\r\nwatch off\r\npic_eth> "), "typed command stops and runs");

    /* host stops reading: watch lines dropped, never blocking, reply still fits */
    send("watch 100\r");
    pump(1);
    (void)take();
    usb_host_stall(true);
    d0 = app_usb_drops();
    for (i = 0; i < 300; i++) {
        pump(100);
    }
    pend = usb_host_pending();
    printf("stalled host: %lu lines dropped, %u bytes pending\n", (unsigned long)(app_usb_drops() - d0), (unsigned)pend);
    CHECK(app_usb_drops() > d0 + 100u, "drops counted");
    CHECK(pend <= (USB_CDC_TX_RING_SIZE - 1u - 1600u), "async output leaves the reserve free");
    send("{\"cmd\":\"status\",\"seq\":20}\n");
    pump(1);
    CHECK(usb_host_pending() > pend, "reply queued while stalled (watch stopped by '{')");
    usb_host_stall(false);
    o = take();
    CHECK(has(o, "watch stopped") && has(o, "\"seq\":20,\"cmd\":\"status\",\"ok\":true"), "reply delivered");
    pump(500);
    CHECK(count(take(), "uptime") == 0, "watch stays off");
}

static void test_stream(void)
{
    const char *o;
    int32_t n;

    send("{\"cmd\":\"stream\",\"seq\":30,\"period_ms\":50}\n");
    pump(2);
    o = take();
    CHECK(has(o, "\"seq\":30,\"cmd\":\"stream\",\"ok\":false,\"err\":\"bad_arg\""), "period 50 rejected");
    send("{\"cmd\":\"stream\",\"seq\":31,\"period_ms\":100}\n");
    pump(1);
    o = take();
    show("stream start", o);
    CHECK(has(o, "{\"v\":1,\"seq\":31,\"cmd\":\"stream\",\"ok\":true,\"period_ms\":100,\"full\":false}\r\n"
                 "{\"v\":1,\"event\":\"stream\",\"n\":0,"), "reply then first event");
    pump(1000);
    o = take();
    CHECK(count(o, "\"event\":\"stream\"") == 10, "10 events in 1 s");
    CHECK(!has(o, "pic_eth> "), "no prompt between events (JSON session)");
    CHECK(jr_int(strstr(o, "{\"v\":1,\"event\""), "n", &n) && (n == 1), "event counter");
    send("{\"cmd\":\"stream\",\"seq\":32,\"period_ms\":0}\n");
    pump(1);
    (void)take();
    pump(500);
    CHECK(take()[0] == '\0', "stream stopped");

    send("{\"cmd\":\"stream\",\"seq\":33,\"period_ms\":1000,\"full\":true}\n");
    pump(1);
    o = take();
    CHECK(has(o, "\"status\":{") && has(o, "\"usb\":{"), "full stream event");
    CHECK(strlen(o) < 2200u, "full event size");

    /* port closed: stream stops; re-open: banner, still stopped */
    usb_host_set(true, false);
    pump(3000);
    CHECK(take()[0] == '\0', "DTR off: no output");
    usb_host_set(true, true);
    pump(1);
    o = take();
    CHECK(starts(o, "PIC_ETH ") && ends(o, BANNER_END) && (count(o, "\r\n") == 1), "banner again");
    pump(3000);
    CHECK(take()[0] == '\0', "stream not resumed");
}

static void test_events(void)
{
    const char *o;
    static const char ev[] = "{\"v\":1,\"event\":\"button\",\"mac\":\"04:91:62:a1:b2:c3\"}";

    send("sta");
    pump(1);
    (void)take();
    app_usb_event(ev, (uint16_t)strlen(ev));
    o = take();
    show("event during typing", o);
    CHECK(strcmp(o, "\r\n{\"v\":1,\"event\":\"button\",\"mac\":\"04:91:62:a1:b2:c3\"}\r\npic_eth> sta") == 0,
          "event on its own line, prompt + input redrawn");
    send("tus\r");
    pump(2);
    o = take();
    CHECK(starts(o, "tus\r\n") && has(o, "power"), "line completes after event");

    usb_host_set(true, false);
    pump(1);
    app_usb_event(ev, (uint16_t)strlen(ev));
    CHECK(take()[0] == '\0', "no events while DTR off");
    usb_host_set(false, false);
    pump(1);
    app_usb_event(ev, (uint16_t)strlen(ev));
    CHECK(take()[0] == '\0', "no events while not configured");
    /* new session (re-enumeration) with DTR already set: banner */
    send("junk from before\r");
    usb_host_set(true, true);
    pump(3);
    o = take();
    CHECK(starts(o, "PIC_ETH ") && ends(o, BANNER_END) && (count(o, "\r\n") == 1), "new session, stale input dropped");
}

static void test_worst_case(void)
{
    static char out[APP_RESP_MAX + 1u];
    app_req_src_t src;
    bool bc;
    uint16_t n;
    static const char req[] = "{\"cmd\":\"status\",\"seq\":2147483647}";

    host_worst_case();
    usb_host_worst();
    memset(&src, 0, sizeof(src));
    src.transport = APP_TRANSPORT_USB;
    n = app_proto_handle(&src, (const uint8_t *)req, (uint16_t)strlen(req), out, (uint16_t)sizeof(out), &bc);
    printf("worst-case status: %u bytes (limit %u)\n", (unsigned)n, (unsigned)(APP_RESP_MAX - 16u));
    CHECK(has(out, "\"ok\":true"), "worst-case status ok");
    /* + 9: "drops" here is small, at most 10 digits */
    CHECK((n + 9u) < (APP_RESP_MAX - 16u), "worst-case status fits a UDP datagram");
    if (s_tr != NULL) { /* not part of the transcript */ }
    {
        const char *o;
        send("status\r");
        pump(2);
        o = take();
        CHECK(has(o, "abcdefghijklmnopqrstuvwxyz-1234") && (strlen(o) < 3000u), "worst-case status text");
        show("worst-case status text", o);
    }
}

static void transcript(void)
{
    static const char *const lines[] = {
        "help\r", "version\r", "status\r", "gpio\r", "gpio J4.3 out 1\r", "adc AN1\r", "selftest\r",
        "i2c scan\r", "watch 500\r",
    };
    unsigned i;

    s_tr = fopen("transcript.txt", "wb");
    host_init();
    host_ms = 3723000u;                 /* 1 h 02 min 03 s */
    app_usb_init();                     /* drop counter 0 */
    usb_host_reset_counters();
    usb_host_set(true, false);
    pump(2);
    usb_host_set(true, true);
    pump(2);
    (void)take();
    for (i = 0u; i < sizeof(lines) / sizeof(lines[0]); i++) {
        send(lines[i]);
        pump(2);
        (void)take();
    }
    pump(1500);
    (void)take();
    send("\r");
    pump(2);
    (void)take();
    send("{\"cmd\":\"gpio_get\",\"pin\":\"J4.3\",\"seq\":1}\r\n");
    pump(2);
    (void)take();
    if (s_tr != NULL) {
        fclose(s_tr);
        s_tr = NULL;
    }
}

int main(void)
{
    host_init();
    app_proto_init();
    app_usb_init();

    test_jr();
    test_desc();
    test_session();
    test_json_lines();
    test_terminal();
    test_commands();
    test_watch();
    test_stream();
    test_events();
    transcript();
    test_worst_case();

    printf("\n%d checks passed, %d failed\n", s_pass, s_fail);
    return (s_fail == 0) ? 0 : 1;
}
