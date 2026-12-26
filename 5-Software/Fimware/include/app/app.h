/**
 * @file    app.h
 * @brief   Application: settings, user button, events, deferred actions,
 *          JSON protocol dispatcher for UDP and USB (app_proto.c).
 */
#ifndef APP_APP_H
#define APP_APP_H

#include <stdint.h>
#include <stdbool.h>
#include "app/config_store.h"
#include "app/json.h"

/** Settings loaded at start-up (and changed by config_set). */
board_cfg_t       *app_config(void);

/** "eeprom", "mcu" or "derived". */
void               app_set_mac_source(const char *src);
const char        *app_mac_source(void);

/** Bind the UDP ports, start button handling. Call after the stack is up. */
void app_init(void);

/** Main-loop work: button, LEDs, events, deferred reboot / re-configuration. */
void app_task(void);

/** Address-assigned callback for the IP configuration (sends "hello"). */
void app_on_address(void);

/** Deferred actions, executed from app_task() after the reply is sent. */
void app_request_reboot(uint32_t delay_ms);
void app_request_apply(void);

/** Send an event ("hello", "button"): UDP broadcast to port 30303 while the
 *  Ethernet link is up, and a line on the USB port while it is open (DTR). */
void app_send_event(const char *event);

/** Debounced button state (true = pressed). */
bool app_button_pressed(void);

/* app_proto.c */
#define APP_REQ_MAX     512u        /* longest request (UDP datagram or USB line) */
#define APP_RESP_MAX    1472u       /* longest reply (one Ethernet frame)          */

typedef enum { APP_TRANSPORT_UDP = 0, APP_TRANSPORT_USB } app_transport_t;

/** Where a request came from. */
typedef struct {
    app_transport_t transport;
    bool            disc_port;      /* UDP: received on the discovery port 30303 */
    bool            broadcast;      /* UDP: sent to a broadcast address           */
    uint32_t        src_ip;         /* UDP: source address and port (duplicate cache) */
    uint16_t        src_port;
} app_req_src_t;

/** Bind the UDP ports 30303 and 5000. */
void app_proto_init(void);

/** Execute one JSON request and write the reply into `out` (`cap` bytes,
 *  APP_RESP_MAX + 1 for the full size). Returns the reply length, 0 = no
 *  reply. *reply_bcast: send the UDP reply as a limited broadcast. */
uint16_t app_proto_handle(const app_req_src_t *src, const uint8_t *data, uint16_t len,
                          char *out, uint16_t cap, bool *reply_bcast);

/** Error reply {"v":1,"seq":..,["cmd":..,]"ok":false,"err":..,"msg":..}. */
uint16_t app_proto_error(char *out, uint16_t cap, int32_t seq, const char *cmd,
                         const char *err, const char *text);

/** "status" result fields (identity, network, health, "usb", ...). */
void app_write_status(jw_t *w);

/** Compact live values for "stream" events and the terminal "watch" line:
 *  t_ms, uptime_s, power, link, speed, duplex, ip, ip_mode, temp_c, vdd_mv,
 *  io (pin levels, bit = gpio_get index), analog (pins in analog mode),
 *  adc {"RB0": mV, ...}. */
void app_write_snapshot(jw_t *w);

/** Identity fields shared by "discover", "status" and events. */
void app_write_identity(jw_t *w);
uint32_t app_proto_command_count(void);

#endif /* APP_APP_H */
