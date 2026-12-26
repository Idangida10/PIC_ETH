/**
 * @file    usb_cdc.h
 * @brief   Bare-metal USBHS device driver for the PIC32MZ EF: one CDC-ACM
 *          virtual COM port (no Harmony).
 *
 * USB-C J1 -> ESD U4 -> U7 pins 37 (D+), 36 (D-); VBUS_USB -> pin 33 (VBUS
 * sense); VUSB3V3 (pin 34) on +3V3. Full speed (12 Mbit/s) by default, high
 * speed with USB_HIGH_SPEED = 1 (board_config.h, not yet tried on hardware).
 *
 * Endpoints: EP0 control (64 B), EP1 bulk IN/OUT (data, 64 B at full speed),
 * EP2 interrupt IN (CDC notifications, never sent: always NAKed).
 *
 * Threading: EP0 and the endpoint events run in the USB interrupt (IPL1).
 * The main loop calls usb_cdc_task() (VBUS sense and attach/detach) and moves
 * data through two rings:
 *   TX 8 KB: usb_cdc_write() (main loop) -> bulk IN packets (interrupt)
 *   RX 2 KB: bulk OUT packets (interrupt) -> usb_cdc_read() (main loop)
 * When the RX ring is full the OUT endpoint is NAKed until there is room
 * again, so no received byte is lost. Nothing in this driver waits for the
 * host: a host that does not read just leaves the TX ring full.
 *
 * Line coding (baud rate, format) is stored and returned but has no effect:
 * the port always runs at the USB bus speed.
 */
#ifndef DRIVERS_USB_CDC_H
#define DRIVERS_USB_CDC_H

#include <stdint.h>
#include <stdbool.h>

#define USB_CDC_TX_RING_SIZE    8192u   /* power of two */
#define USB_CDC_RX_RING_SIZE    2048u   /* power of two */

typedef struct {
    bool     enabled;       /* FW_USB_ENABLE build                                */
    bool     clock_ok;      /* USB module came out of soft reset (USB clock runs) */
    bool     vbus;          /* VBUS valid (debounced)                              */
    bool     attached;      /* D+ pull-up on (SOFTCONN)                            */
    bool     configured;    /* SET_CONFIGURATION 1 received                        */
    bool     suspended;     /* bus suspended by the host                           */
    bool     dtr;           /* host terminal / program has the port open (DTR)     */
    bool     rts;
    bool     high_speed;    /* enumerated at high speed                            */
    uint32_t baud;          /* last SET_LINE_CODING value (no effect)              */
    uint8_t  stop_bits;     /* 0 = 1, 1 = 1.5, 2 = 2                               */
    uint8_t  parity;        /* 0 none, 1 odd, 2 even, 3 mark, 4 space              */
    uint8_t  data_bits;
    uint32_t rx_bytes;      /* bytes received on bulk OUT                          */
    uint32_t tx_bytes;      /* bytes sent on bulk IN                               */
    uint32_t bus_resets;
    uint32_t dtr_rises;     /* counts DTR 0 -> 1 edges (port opened)               */
    uint32_t sessions;      /* counts SET_CONFIGURATION 1                          */
} usb_cdc_state_t;

/** Start the USB module: ID forced to device, soft reset, interrupts. The D+
 *  pull-up is switched on later by usb_cdc_task() when VBUS is present.
 *  `mac` gives the serial-number string (12 hex digits). Call once, before
 *  the watchdog is started (waits up to 20 ms for the soft reset). */
void usb_cdc_init(const uint8_t mac[6]);

/** Main-loop work: VBUS debounce, attach/detach, TX start, RX unblock. */
void usb_cdc_task(void);

/** Snapshot of the driver state. */
void usb_cdc_get_state(usb_cdc_state_t *st);

/** true once SET_CONFIGURATION 1 was received (data can flow). */
bool usb_cdc_configured(void);

/** Free bytes in the TX ring (0 when not configured). */
uint16_t usb_cdc_tx_free(void);

/** Queue `len` bytes for the host: all or nothing. Returns false (nothing
 *  queued) when not configured or when the TX ring has less room. Never waits. */
bool usb_cdc_write(const void *data, uint16_t len);

/** Discard everything not yet sent (TX ring and the loaded IN packet). */
void usb_cdc_tx_flush(void);

/** Copy up to `max` received bytes. Returns the number copied. */
uint16_t usb_cdc_read(uint8_t *buf, uint16_t max);

#endif /* DRIVERS_USB_CDC_H */
