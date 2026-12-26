/**
 * @file    usb_desc.c
 * @brief   USB descriptors of the CDC-ACM virtual COM port (see usb_desc.h).
 *
 * References: USB 2.0 chapter 9 (device, configuration, interface, endpoint,
 * string, device qualifier), Interface Association Descriptor ECN, USB CDC 1.2
 * and PSTN 1.2 (header, call management, ACM and union functional
 * descriptors). Remote wake-up is not offered (bmAttributes D5 = 0): the
 * PIC32MZ EF USB module does not support it (errata DS80000663 item 16).
 */
#include <stddef.h>
#include "drivers/usb_desc.h"
#include "board_config.h"
#include "version.h"

#define LO(x)   ((uint8_t)((x) & 0xFFu))
#define HI(x)   ((uint8_t)(((x) >> 8) & 0xFFu))
#define U16C(c) (uint8_t)(c), 0u            /* one ASCII character as UTF-16LE */

#if (USB_MAX_POWER_MA > 500u) || (USB_MAX_POWER_MA < 2u)
#error "USB_MAX_POWER_MA must be 2..500"
#endif

const uint8_t usb_desc_device[USB_DESC_DEVICE_LEN] = {
    USB_DESC_DEVICE_LEN, USB_DT_DEVICE,
    LO(0x0200u), HI(0x0200u),           /* bcdUSB 2.00 */
    0xEFu, 0x02u, 0x01u,                /* Miscellaneous / Common / Interface Association */
    USB_EP0_MPS,
    LO(USB_VID), HI(USB_VID),
    LO(USB_PID), HI(USB_PID),
    LO(FW_VERSION_BCD), HI(FW_VERSION_BCD),   /* bcdDevice = firmware version */
    USB_STR_MANUFACTURER, USB_STR_PRODUCT, USB_STR_SERIAL,
    1u                                  /* bNumConfigurations */
};

/* Configuration descriptor; `type` 2 (configuration) or 7 (other speed) */
#define USB_CONFIG_BODY(type, bulk_mps, notify_interval)                                   \
    /* configuration */                                                                    \
    9u, (type), LO(USB_DESC_CONFIG_LEN), HI(USB_DESC_CONFIG_LEN),                          \
    2u,                     /* bNumInterfaces */                                           \
    1u,                     /* bConfigurationValue */                                      \
    0u,                     /* iConfiguration */                                           \
    0xC0u,                  /* bus powered + self powered (PoE), no remote wake-up */      \
    (uint8_t)(USB_MAX_POWER_MA / 2u),                                                      \
    /* interface association: interfaces 0..1, CDC ACM */                                  \
    8u, USB_DT_IAD, USB_IF_COMM, 2u, 0x02u, 0x02u, 0x00u, 0u,                              \
    /* interface 0: communication class, abstract control model, protocol 0 (none: not  */ \
    /* an AT-command modem, so Linux ModemManager does not probe the port)              */ \
    9u, USB_DT_INTERFACE, USB_IF_COMM, 0u, 1u, 0x02u, 0x02u, 0x00u, 0u,                    \
    /* CDC header functional descriptor, bcdCDC 1.10 */                                    \
    5u, USB_DT_CS_INTERFACE, 0x00u, LO(0x0110u), HI(0x0110u),                              \
    /* call management: no call management, data interface 1 */                           \
    5u, USB_DT_CS_INTERFACE, 0x01u, 0x00u, USB_IF_DATA,                                    \
    /* ACM: Set/Get_Line_Coding, Set_Control_Line_State, Serial_State */                   \
    4u, USB_DT_CS_INTERFACE, 0x02u, 0x02u,                                                 \
    /* union: control interface 0, subordinate interface 1 */                              \
    5u, USB_DT_CS_INTERFACE, 0x06u, USB_IF_COMM, USB_IF_DATA,                              \
    /* notification endpoint 0x82, interrupt */                                            \
    7u, USB_DT_ENDPOINT, (uint8_t)(0x80u | USB_EP_NOTIFY), 0x03u,                          \
    LO(USB_NOTIFY_MPS), HI(USB_NOTIFY_MPS), (notify_interval),                             \
    /* interface 1: CDC data */                                                            \
    9u, USB_DT_INTERFACE, USB_IF_DATA, 0u, 2u, 0x0Au, 0x00u, 0x00u, 0u,                    \
    /* bulk IN 0x81 */                                                                     \
    7u, USB_DT_ENDPOINT, (uint8_t)(0x80u | USB_EP_DATA), 0x02u,                            \
    LO(bulk_mps), HI(bulk_mps), 0u,                                                        \
    /* bulk OUT 0x01 */                                                                    \
    7u, USB_DT_ENDPOINT, USB_EP_DATA, 0x02u,                                               \
    LO(bulk_mps), HI(bulk_mps), 0u

/* Interrupt interval: full speed in ms (16), high speed 2^(n-1) micro-frames (n = 8: 16 ms) */
const uint8_t usb_desc_config_fs[USB_DESC_CONFIG_LEN] = {
    USB_CONFIG_BODY(USB_DT_CONFIGURATION, USB_BULK_MPS_FS, 16u)
};

const uint8_t usb_desc_config_hs[USB_DESC_CONFIG_LEN] = {
    USB_CONFIG_BODY(USB_DT_CONFIGURATION, USB_BULK_MPS_HS, 8u)
};

const uint8_t usb_desc_qualifier[USB_DESC_QUALIFIER_LEN] = {
    USB_DESC_QUALIFIER_LEN, USB_DT_DEVICE_QUALIFIER,
    LO(0x0200u), HI(0x0200u),
    0xEFu, 0x02u, 0x01u,
    USB_EP0_MPS,
    1u,                                 /* bNumConfigurations */
    0u                                  /* reserved */
};

const uint8_t usb_desc_lang[4] = { 4u, USB_DT_STRING, LO(0x0409u), HI(0x0409u) };   /* English (US) */

/* "PIC_ETH": manufacturer and product */
const uint8_t usb_desc_str_name[16] = {
    16u, USB_DT_STRING,
    U16C('P'), U16C('I'), U16C('C'), U16C('_'), U16C('E'), U16C('T'), U16C('H')
};

uint8_t usb_desc_serial[USB_DESC_SERIAL_LEN];

void usb_desc_build_serial(const uint8_t mac[6])
{
    static const char hex[] = "0123456789ABCDEF";
    unsigned i;
    usb_desc_serial[0] = USB_DESC_SERIAL_LEN;
    usb_desc_serial[1] = USB_DT_STRING;
    for (i = 0u; i < 6u; i++) {
        usb_desc_serial[2u + 4u * i]      = (uint8_t)hex[mac[i] >> 4];
        usb_desc_serial[2u + 4u * i + 1u] = 0u;
        usb_desc_serial[2u + 4u * i + 2u] = (uint8_t)hex[mac[i] & 0x0Fu];
        usb_desc_serial[2u + 4u * i + 3u] = 0u;
    }
}

#if USB_HIGH_SPEED
static uint8_t s_other_speed[USB_DESC_CONFIG_LEN];
#endif

const uint8_t *usb_desc_get(uint8_t type, uint8_t index, bool high_speed, uint16_t *len)
{
    const uint8_t *d = NULL;
    uint16_t n = 0u;

    (void)high_speed;
    switch (type) {
    case USB_DT_DEVICE:
        d = usb_desc_device;
        n = USB_DESC_DEVICE_LEN;
        break;
    case USB_DT_CONFIGURATION:
        if (index == 0u) {
#if USB_HIGH_SPEED
            d = high_speed ? usb_desc_config_hs : usb_desc_config_fs;
#else
            d = usb_desc_config_fs;
#endif
            n = USB_DESC_CONFIG_LEN;
        }
        break;
    case USB_DT_STRING:
        switch (index) {
        case USB_STR_LANGID:       d = usb_desc_lang;     n = sizeof(usb_desc_lang);     break;
        case USB_STR_MANUFACTURER:
        case USB_STR_PRODUCT:      d = usb_desc_str_name; n = sizeof(usb_desc_str_name); break;
        case USB_STR_SERIAL:       d = usb_desc_serial;   n = USB_DESC_SERIAL_LEN;       break;
        default:                   break;
        }
        break;
#if USB_HIGH_SPEED
    case USB_DT_DEVICE_QUALIFIER:
        d = usb_desc_qualifier;
        n = USB_DESC_QUALIFIER_LEN;
        break;
    case USB_DT_OTHER_SPEED_CONFIG:
        if (index == 0u) {
            const uint8_t *o = high_speed ? usb_desc_config_fs : usb_desc_config_hs;
            unsigned i;
            for (i = 0u; i < USB_DESC_CONFIG_LEN; i++) {
                s_other_speed[i] = o[i];
            }
            s_other_speed[1] = USB_DT_OTHER_SPEED_CONFIG;
            d = s_other_speed;
            n = USB_DESC_CONFIG_LEN;
        }
        break;
#endif
    default:
        break;
    }
    *len = n;
    return d;
}
