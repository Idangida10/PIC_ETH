/**
 * @file    usb_desc.h
 * @brief   USB descriptors of the PIC_ETH CDC-ACM virtual COM port.
 *
 * One configuration, two interfaces bound by an Interface Association
 * Descriptor (device class EF/02/01), so Windows 10/11 loads the inbox
 * usbser.sys without an INF (usbser.inf matches the compatible IDs
 * USB\Class_02&SubClass_02 and USB\Class_02; Linux cdc_acm and macOS bind too):
 *   interface 0  CDC communication, ACM, protocol none (02/02/00), interrupt IN 0x82
 *   interface 1  CDC data (0A/00/00), bulk IN 0x81, bulk OUT 0x01
 * Strings: 1 manufacturer and 2 product "PIC_ETH", 3 serial number = the board
 * MAC as 12 upper-case hex digits (built at start-up), so every board keeps
 * its own COM port number.
 *
 * test/check_usb_desc.py checks these tables as compiled (read from the ELF).
 */
#ifndef DRIVERS_USB_DESC_H
#define DRIVERS_USB_DESC_H

#include <stdint.h>
#include <stdbool.h>

/* Descriptor types (USB 2.0 Table 9-5, IAD ECN) */
#define USB_DT_DEVICE               1u
#define USB_DT_CONFIGURATION        2u
#define USB_DT_STRING               3u
#define USB_DT_INTERFACE            4u
#define USB_DT_ENDPOINT             5u
#define USB_DT_DEVICE_QUALIFIER     6u
#define USB_DT_OTHER_SPEED_CONFIG   7u
#define USB_DT_IAD                  11u
#define USB_DT_CS_INTERFACE         0x24u

/* Endpoints */
#define USB_EP0_MPS                 64u
#define USB_EP_DATA                 1u      /* bulk IN 0x81 and bulk OUT 0x01 */
#define USB_EP_NOTIFY               2u      /* interrupt IN 0x82 (never sent, NAKed) */
#define USB_BULK_MPS_FS             64u
#define USB_BULK_MPS_HS             512u
#define USB_NOTIFY_MPS              16u

#define USB_IF_COMM                 0u
#define USB_IF_DATA                 1u

#define USB_STR_LANGID              0u
#define USB_STR_MANUFACTURER        1u
#define USB_STR_PRODUCT             2u
#define USB_STR_SERIAL              3u

#define USB_DESC_DEVICE_LEN         18u
#define USB_DESC_CONFIG_LEN         75u     /* 9+8+9+5+5+4+5+7+9+7+7 */
#define USB_DESC_QUALIFIER_LEN      10u
#define USB_DESC_SERIAL_LEN         26u     /* 2 + 12 UTF-16 characters */

extern const uint8_t usb_desc_device[USB_DESC_DEVICE_LEN];
extern const uint8_t usb_desc_config_fs[USB_DESC_CONFIG_LEN];
extern const uint8_t usb_desc_config_hs[USB_DESC_CONFIG_LEN];
extern const uint8_t usb_desc_qualifier[USB_DESC_QUALIFIER_LEN];
extern const uint8_t usb_desc_lang[4];
extern const uint8_t usb_desc_str_name[16];
extern uint8_t       usb_desc_serial[USB_DESC_SERIAL_LEN];

/** Build the serial-number string descriptor from the MAC (call once at start-up). */
void usb_desc_build_serial(const uint8_t mac[6]);

/** Descriptor for GET_DESCRIPTOR(type, index). `high_speed` selects the
 *  configuration for the current bus speed. Returns NULL if the request must
 *  be stalled (unknown descriptor; device qualifier and other-speed
 *  configuration exist only in a USB_HIGH_SPEED build). */
const uint8_t *usb_desc_get(uint8_t type, uint8_t index, bool high_speed, uint16_t *len);

#endif /* DRIVERS_USB_DESC_H */
