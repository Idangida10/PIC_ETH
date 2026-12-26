/**
 * @file    app_usb.c
 * @brief   USB virtual COM port front end: line assembly, JSON requests,
 *          terminal echo and prompt, events, "stream" and "watch" output
 *          (see app_usb.h for the line rules).
 *
 * Runs in the main loop only (the USB interrupt just fills and empties the
 * rings of drivers/usb_cdc.c). At most one complete input line is executed per
 * app_usb_task() call, so the main loop and the watchdog keep running.
 *
 * Output priority: replies and echo need only their own size in the 8 KB TX
 * ring; asynchronous lines (events, stream, watch) also leave ASYNC_RESERVE
 * bytes free, so a reply always finds room even while a stream is running
 * into a host that does not read. Whatever does not fit is dropped (counted),
 * never waited for.
 */
#include <stdio.h>
#include <string.h>
#include "app/app_usb.h"
#include "app/app.h"
#include "app/json.h"
#include "drivers/usb_cdc.h"
#include "bsp/systick.h"
#include "version.h"
#include "board_config.h"

#define ASYNC_RESERVE       1600u           /* > one reply + prompt */
#define OUT_MAX             3072u
#define EVT_MAX             2048u
#define STREAM_PRECHECK     512u            /* skip building a sample without this room */

typedef enum { LM_NONE = 0, LM_JSON, LM_TEXT } line_mode_t;
typedef enum { PER_OFF = 0, PER_STREAM, PER_WATCH } per_mode_t;

/* input */
static char        s_line[APP_USB_LINE_MAX + 1u];
static uint16_t    s_line_len;
static bool        s_line_over;
static bool        s_line_cancel;
static line_mode_t s_line_mode;
static bool        s_last_cr;
static uint8_t     s_esc;                   /* 0, 1 after ESC, 2 inside ESC [ ... */
static uint8_t     s_in[64];
static uint16_t    s_in_len;
static uint16_t    s_in_pos;

/* output */
static char        s_out[OUT_MAX + 1u];
static uint16_t    s_out_len;
static bool        s_out_over;
static char        s_reply[APP_RESP_MAX + 1u];
static char        s_evt[EVT_MAX + 1u];
static bool        s_col0 = true;           /* host cursor at the start of a line  */
static bool        s_prompt_shown;          /* prompt (+ echoed input) on screen   */
static uint32_t    s_drops;

/* session */
static bool        s_was_configured;
static uint32_t    s_sessions;
static uint32_t    s_dtr_rises;
static bool        s_dtr;

/* periodic output */
static per_mode_t  s_per_mode;
static bool        s_per_full;
static uint32_t    s_per_period;
static uint32_t    s_per_t;
static uint32_t    s_per_n;

/* ------------------------------------------------------------------ */
/* Output                                                              */
/* ------------------------------------------------------------------ */
static void track_col(const char *p, uint16_t n)
{
    if (n > 0u) {
        s_col0 = (p[n - 1u] == '\n');
    }
}

/* Echo, prompt: continue the current line. */
static bool raw_write(const char *p, uint16_t n)
{
    if (!usb_cdc_write(p, n)) {
        s_drops++;
        return false;
    }
    track_col(p, n);
    return true;
}

/* Text or JSON that must start at column 0; CR LF is added when `crlf`. */
static bool line_write(const char *p, uint16_t n, bool crlf, bool async)
{
    uint32_t need = (uint32_t)n + (s_col0 ? 0u : 2u) + (crlf ? 2u : 0u) + (async ? ASYNC_RESERVE : 0u);
    if (!usb_cdc_configured() || (usb_cdc_tx_free() < need)) {
        s_drops++;
        return false;
    }
    if (!s_col0) {
        (void)usb_cdc_write("\r\n", 2u);
    }
    (void)usb_cdc_write(p, n);
    if (crlf) {
        (void)usb_cdc_write("\r\n", 2u);
        s_col0 = true;
    } else {
        track_col(p, n);
    }
    return true;
}

static void prompt(void)
{
    if (raw_write(APP_USB_PROMPT, (uint16_t)(sizeof(APP_USB_PROMPT) - 1u))) {
        s_prompt_shown = true;
    }
}

/* After an asynchronous line: show the prompt and the half-typed input again. */
static void redraw_prompt(void)
{
    if (s_prompt_shown && (s_per_mode != PER_WATCH)) {
        if (raw_write(APP_USB_PROMPT, (uint16_t)(sizeof(APP_USB_PROMPT) - 1u)) &&
            (s_line_mode == LM_TEXT) && (s_line_len > 0u)) {
            (void)raw_write(s_line, s_line_len);
        }
    }
}

void term_begin(void)
{
    s_out_len = 0u;
    s_out_over = false;
    s_out[0] = '\0';
}

void term_puts(const char *s)
{
    size_t n = strlen(s);
    if ((size_t)s_out_len + n > OUT_MAX) {
        n = OUT_MAX - s_out_len;
        s_out_over = true;
    }
    memcpy(&s_out[s_out_len], s, n);
    s_out_len = (uint16_t)(s_out_len + n);
    s_out[s_out_len] = '\0';
}

bool term_end(bool async)
{
    bool ok;
    if (s_out_over && (s_out_len >= 5u)) {
        memcpy(&s_out[s_out_len - 5u], "...\r\n", 5u);
    }
    if (s_out_len == 0u) {
        return true;
    }
    ok = line_write(s_out, s_out_len, false, async);
    s_out_len = 0u;
    return ok;
}

uint32_t app_usb_drops(void)
{
    return s_drops;
}

/* ------------------------------------------------------------------ */
/* Periodic output                                                     */
/* ------------------------------------------------------------------ */
static void per_set(per_mode_t mode, uint32_t period_ms, bool full)
{
    if (period_ms == 0u) {
        s_per_mode = PER_OFF;
        return;
    }
    s_per_mode = mode;
    s_per_full = full;
    s_per_period = period_ms;
    s_per_t = systick_ms() - period_ms;     /* first output at once */
    s_per_n = 0u;
}

void app_usb_stream_set(uint32_t period_ms, bool full)
{
    per_set(PER_STREAM, period_ms, full);
}

void app_usb_watch_set(uint32_t period_ms, bool full)
{
    per_set(PER_WATCH, period_ms, full);
}

static void stream_sample(void)
{
    jw_t w;
    jw_init(&w, s_evt, (uint16_t)sizeof(s_evt));
    jw_obj_begin(&w, NULL);
    jw_int(&w, "v", PROTO_VERSION);
    jw_str(&w, "event", "stream");
    jw_uint(&w, "n", s_per_n);
    app_write_snapshot(&w);
    if (s_per_full) {
        jw_obj_begin(&w, "status");
        app_write_status(&w);
        jw_obj_end(&w);
    }
    jw_uint(&w, "drops", s_drops);
    jw_obj_end(&w);
    if (w.overflow) {
        s_drops++;
        return;
    }
    if (line_write(s_evt, w.len, true, true)) {
        redraw_prompt();
    }
}

static void periodic_task(void)
{
    if ((s_per_mode == PER_OFF) || !systick_elapsed(s_per_t, s_per_period)) {
        return;
    }
    s_per_t = systick_ms();                 /* no catch-up after a stall */
    if (usb_cdc_tx_free() < (ASYNC_RESERVE + STREAM_PRECHECK)) {
        s_drops++;                          /* host not reading: do not even sample */
        s_per_n++;
        return;
    }
    if (s_per_mode == PER_STREAM) {
        stream_sample();
    } else {
        app_term_watch(s_per_full);
    }
    s_per_n++;
}

/* ------------------------------------------------------------------ */
/* Events                                                              */
/* ------------------------------------------------------------------ */
void app_usb_event(const char *json, uint16_t len)
{
    if (!s_was_configured || !s_dtr) {
        return;
    }
    if (line_write(json, len, true, true)) {
        redraw_prompt();
    }
}

/* ------------------------------------------------------------------ */
/* Input                                                               */
/* ------------------------------------------------------------------ */
static void line_reset(void)
{
    s_line_len = 0u;
    s_line_over = false;
    s_line_cancel = false;
    s_line_mode = LM_NONE;
    s_esc = 0u;
    s_line[0] = '\0';
}

static void echo(const char *s)
{
    (void)raw_write(s, (uint16_t)strlen(s));
}

/* Feed one received byte. Returns true when a line is complete. */
static bool line_feed(uint8_t c)
{
    if (c == 0u) {
        return false;
    }
    if ((c == '\n') && s_last_cr) {         /* CR LF counts as one line end */
        s_last_cr = false;
        return false;
    }
    s_last_cr = (c == '\r');
    if ((c == '\r') || (c == '\n')) {
        s_esc = 0u;
        return true;
    }
    if (s_line_mode == LM_JSON) {           /* stored as received, no echo */
        if (s_line_len < APP_USB_LINE_MAX) {
            s_line[s_line_len++] = (char)c;
        } else {
            s_line_over = true;
        }
        return false;
    }

    /* terminal input */
    if (s_esc == 1u) {                      /* ESC [ or ESC O: cursor keys etc. */
        s_esc = ((c == '[') || (c == 'O')) ? 2u : 0u;
        return false;
    }
    if (s_esc == 2u) {
        if ((c >= 0x40u) && (c <= 0x7Eu)) {
            s_esc = 0u;                     /* final byte */
        }
        return false;
    }
    switch (c) {
    case 0x1Bu:                             /* ESC */
        s_esc = 1u;
        return false;
    case 0x08u:                             /* backspace */
    case 0x7Fu:                             /* delete */
        if (s_line_len > 0u) {
            s_line_len--;
            if (!s_line_over) {
                echo("\b \b");
            }
        }
        return false;
    case 0x03u:                             /* Ctrl-C */
        s_line_cancel = true;
        return true;
    case 0x15u:                             /* Ctrl-U: erase the line */
        while (s_line_len > 0u) {
            s_line_len--;
            echo("\b \b");
        }
        s_line_over = false;
        return false;
    case '\t':
        c = ' ';
        break;
    default:
        if (c < 0x20u) {
            return false;                   /* other control characters */
        }
        break;
    }
    if (s_line_mode == LM_NONE) {
        if (c == '{') {
            s_line_mode = LM_JSON;          /* JSON request: no echo */
            s_line[s_line_len++] = (char)c;
            return false;
        }
        s_line_mode = LM_TEXT;
    }
    if (s_line_len < APP_USB_LINE_MAX) {
        char e[2];
        s_line[s_line_len++] = (char)c;
        e[0] = (char)c;
        e[1] = '\0';
        echo(e);
    } else {
        s_line_over = true;                 /* no echo past the limit */
    }
    return false;
}

static void json_line(void)
{
    app_req_src_t src;
    bool bcast = false;
    uint16_t n;

    memset(&src, 0, sizeof(src));
    src.transport = APP_TRANSPORT_USB;
    app_term_reset();
    s_prompt_shown = false;
    if (s_line_over) {
        n = app_proto_error(s_reply, (uint16_t)sizeof(s_reply), 0, NULL, "too_long",
                            "request longer than 512 bytes");
    } else {
        n = app_proto_handle(&src, (const uint8_t *)s_line, s_line_len, s_reply,
                             (uint16_t)sizeof(s_reply), &bcast);
    }
    if (n > 0u) {
        (void)line_write(s_reply, n, true, false);
    }
}

static void text_line(void)
{
    term_result_t r = TERM_PROMPT;

    s_prompt_shown = false;
    s_line[s_line_len] = '\0';
    if (s_line_cancel) {
        echo("^C\r\n");
        app_term_reset();
    } else if (s_line_over) {
        echo("\r\n");
        term_begin();
        term_printf("error: line too long (max %u characters)\r\n", (unsigned)APP_USB_LINE_MAX);
        (void)term_end(false);
    } else {
        echo("\r\n");
        term_begin();
        r = app_term_exec(s_line);
        (void)term_end(false);
    }
    if (r == TERM_PROMPT) {
        prompt();
    }
}

static void dispatch_line(void)
{
    if ((s_line_mode == LM_JSON) && !s_line_cancel) {
        json_line();
    } else {
        text_line();
    }
    line_reset();
}

static void rx_task(void)
{
    for (;;) {
        if (s_in_pos >= s_in_len) {
            s_in_len = usb_cdc_read(s_in, (uint16_t)sizeof(s_in));
            s_in_pos = 0u;
            if (s_in_len == 0u) {
                return;
            }
        }
        while (s_in_pos < s_in_len) {
            uint8_t c = s_in[s_in_pos++];
            if (s_per_mode == PER_WATCH) {
                /* Any key ends "watch". Enter, space, q and control keys are
                 * used up; any other character also starts the next line, so
                 * "watch off", "status" or a JSON request sent during a watch
                 * still runs complete. */
                s_per_mode = PER_OFF;
                term_begin();
                term_puts("watch stopped\r\n");
                (void)term_end(false);
                prompt();
                s_last_cr = (c == '\r');
                if ((c <= 0x20u) || (c >= 0x7Fu) || (c == 'q') || (c == 'Q')) {
                    continue;
                }
            }
            if (line_feed(c)) {
                dispatch_line();
                return;                     /* one line per main-loop pass */
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Session                                                             */
/* ------------------------------------------------------------------ */
static void session_quiet(void)
{
    line_reset();
    app_term_reset();
    s_per_mode = PER_OFF;
    s_last_cr = false;
    s_prompt_shown = false;
    s_in_len = 0u;
    s_in_pos = 0u;
}

static void port_opened(void)
{
    char tmp[96];
    int n;

    usb_cdc_tx_flush();                     /* stale output of a closed port */
    session_quiet();
    s_col0 = true;
    n = snprintf(tmp, sizeof(tmp), "PIC_ETH %s FW %s - type help", app_config()->name, FW_VERSION_STRING);
    if (n > 0) {
        (void)line_write(tmp, (uint16_t)strlen(tmp), true, false);
    }
    prompt();
}

void app_usb_init(void)
{
    session_quiet();
    s_was_configured = false;
    s_drops = 0u;
    s_col0 = true;
}

void app_usb_task(void)
{
    usb_cdc_state_t st;

    usb_cdc_get_state(&st);
    if (!st.configured) {
        if (s_was_configured) {
            s_was_configured = false;
            s_dtr = false;
            session_quiet();
        }
        return;
    }
    if (!s_was_configured || (st.sessions != s_sessions)) {
        uint8_t junk[32];
        s_was_configured = true;
        s_sessions = st.sessions;
        s_dtr_rises = st.dtr_rises;
        s_dtr = false;
        session_quiet();
        s_col0 = true;
        while (usb_cdc_read(junk, (uint16_t)sizeof(junk)) > 0u) {
            /* drop input of an earlier session */
        }
        if (st.dtr) {                       /* opened right after enumeration */
            s_dtr = true;
            port_opened();
        }
    } else if (st.dtr_rises != s_dtr_rises) {
        s_dtr_rises = st.dtr_rises;
        s_dtr = st.dtr;
        if (st.dtr) {
            port_opened();
        } else {
            session_quiet();                /* opened and closed again meanwhile */
        }
    } else if (s_dtr && !st.dtr) {
        s_dtr = false;
        session_quiet();                    /* port closed: stop watch / stream */
    } else {
        s_dtr = st.dtr;
    }

    rx_task();
    periodic_task();
}
