/**
 * @file    app_usb.h
 * @brief   USB virtual COM port: JSON lines and a text terminal on one port.
 *
 * Input (host -> board), one line at a time; CR, LF or CR LF end a line:
 *   - a line whose first character is '{' is a JSON request (the same
 *     commands as UDP): one JSON reply line, no echo;
 *   - any other line is a terminal command ("help", "status", "watch", ...):
 *     echoed while typed (backspace/delete edit, Ctrl-C cancels, Ctrl-U
 *     erases, arrow keys ignored), answered as text, then the prompt.
 *   - lines longer than 512 bytes get an error at the line end.
 * Output (board -> host): every line ends with CR LF. A JSON line always
 *   starts at column 0 (CR LF is inserted after a prompt); lines that do not
 *   start with '{' are terminal text and a program can skip them.
 * Asynchronous lines ("hello"/"button" events while the port is open (DTR),
 *   "stream" events, "watch" lines) never block: when the host does not read
 *   and the 8 KB TX ring is short of room they are dropped and counted
 *   ("drops" in status.usb and in each stream event).
 * When the host opens the port (DTR 0 -> 1) the stale TX data is discarded
 *   and the banner "PIC_ETH <name> FW x.y.z - type help" plus the prompt
 *   are sent. Closing the port (DTR 1 -> 0) stops "watch" and "stream".
 */
#ifndef APP_APP_USB_H
#define APP_APP_USB_H

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

#define APP_USB_LINE_MAX        512u        /* = APP_REQ_MAX */
#define APP_STREAM_MIN_MS       100u
#define APP_STREAM_MAX_MS       3600000u
#define APP_WATCH_DEFAULT_MS    1000u
#define APP_USB_PROMPT          "pic_eth> "

void app_usb_init(void);

/** Main-loop work: port open/close, input lines (one per call), periodic output. */
void app_usb_task(void);

/** Send an event object (JSON without line end) while the port is open. */
void app_usb_event(const char *json, uint16_t len);

/** JSON "stream" events every period_ms (0 = stop); `full` adds "status". */
void app_usb_stream_set(uint32_t period_ms, bool full);

/** Terminal "watch" lines every period_ms (0 = stop); `full` = status block. */
void app_usb_watch_set(uint32_t period_ms, bool full);

/** Output lines/blocks dropped because the host did not read. */
uint32_t app_usb_drops(void);

/* ---- terminal text output, used by app_term.c ---- */

/** Collect the text of one reply (at most 3 KB), then queue it in one piece. */
void term_begin(void);
void term_puts(const char *s);
/* A macro, so each format string is a literal: XC32's smart I/O then links
 * the small integer-only printf (a vsnprintf would pull in floating point). */
#define term_printf(...)                                                    \
    do {                                                                    \
        char term_tmp_[256];                                                \
        (void)snprintf(term_tmp_, sizeof(term_tmp_), __VA_ARGS__);          \
        term_puts(term_tmp_);                                               \
    } while (0)
/** Queue the collected text; `async` output keeps room for replies. Returns
 *  false if it was dropped. */
bool term_end(bool async);

/* ---- app_term.c: terminal commands ---- */
typedef enum { TERM_PROMPT = 0, TERM_NO_PROMPT } term_result_t;

/** Execute one terminal line (not a JSON line). Output through term_*. */
term_result_t app_term_exec(char *line);

/** One "watch" period: a compact line, or the status block when `full`. */
void app_term_watch(bool full);

/** Forget a pending y/N question. */
void app_term_reset(void);

#endif /* APP_APP_USB_H */
