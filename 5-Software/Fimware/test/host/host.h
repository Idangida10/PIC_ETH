/**
 * @file    host.h
 * @brief   Control of the host-test stubs (MSVC build of the protocol code).
 */
#ifndef HOST_H
#define HOST_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

extern uint32_t host_ms;                /* systick_ms() */
extern int      host_reboot_requests;   /* app_request_reboot() calls */
extern uint32_t host_reboot_delay;
extern int      host_apply_requests;

void host_init(void);                   /* board state: MAC, IP, pins, config */
void host_worst_case(void);             /* longest values for the status size check */
void host_udp_deliver(uint16_t port, bool bcast, uint32_t src_ip, uint16_t src_port,
                      const char *data, uint16_t len);
extern int host_udp_case;               /* printed with each UDP reply */

/* USB stub (host_usb_stub.c) */
void   usb_host_set(bool configured, bool dtr);
void   usb_host_feed(const char *data, size_t len);
size_t usb_host_take(char *out, size_t cap);
void   usb_host_stall(bool stalled);    /* true: the host stops reading */
size_t usb_host_pending(void);
void   usb_host_reset_counters(void);
void   usb_host_worst(void);           /* longest counter values in status.usb */
#endif
